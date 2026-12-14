/******************************************************************************
    Coal extras on the main window:
    - Updates: when Coal opens and a newer version is out, it asks "Update now / Later". Update now
      downloads the installer, checks it was signed with Coal's release key (and is the exact file
      that was signed), installs it quietly and opens Coal again. Never while live or recording.
    - Crash report offer after a crash (sent as a support ticket, only if the user agrees)
    - First-run setup: import from OBS/Streamlabs, where you stream, quality, theme
    - Stream health bar in the status bar, in plain English
    - Multistream from your PC: extra platforms reuse the main stream's encoders
******************************************************************************/
#include "OBSBasic.hpp"

#include <utility/CoalAccount.hpp>

#include <algorithm>

#include <obs-frontend-api.h>
#include <util/config-file.h>

#include <QButtonGroup>
#include <QRegularExpression>
#include <QCryptographicHash>
#include <QFile>
#include <QProcess>
#include <QProgressDialog>
#include <QStandardPaths>
#include <QTimer>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPushButton>
#include <QRadioButton>
#include <QStackedWidget>
#include <QStatusBar>
#include <QVBoxLayout>

static const char *kSetup = "CoalSetup";

#if defined(_WIN32) && __has_include(<utility/CoalUpdateKey.h>)
#include <utility/CoalUpdateKey.h>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#define COAL_CAN_SELF_UPDATE 1
/* True if sig (64 bytes, r||s) is a P-256 ECDSA signature of SHA-256(text) by Coal's release key. */
static bool CoalReleaseSigned(const QByteArray &text, const QByteArray &sig)
{
	if (sig.size() != 64)
		return false;
	BCRYPT_ALG_HANDLE alg = nullptr;
	BCRYPT_KEY_HANDLE key = nullptr;
	bool ok = false;
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) != 0)
		return false;
	QByteArray blob(int(sizeof(BCRYPT_ECCKEY_BLOB)) + 64, 0);
	auto *h = reinterpret_cast<BCRYPT_ECCKEY_BLOB *>(blob.data());
	h->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
	h->cbKey = 32;
	memcpy(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB), kCoalUpdateKeyX, 32);
	memcpy(blob.data() + sizeof(BCRYPT_ECCKEY_BLOB) + 32, kCoalUpdateKeyY, 32);
	if (BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, reinterpret_cast<PUCHAR>(blob.data()),
				ULONG(blob.size()), 0) == 0) {
		QByteArray hash = QCryptographicHash::hash(text, QCryptographicHash::Sha256);
		ok = BCryptVerifySignature(key, nullptr, reinterpret_cast<PUCHAR>(hash.data()), ULONG(hash.size()),
					   reinterpret_cast<PUCHAR>(const_cast<char *>(sig.constData())), 64, 0) == 0;
		BCryptDestroyKey(key);
	}
	BCryptCloseAlgorithmProvider(alg, 0);
	return ok;
}
#else
#define COAL_CAN_SELF_UPDATE 0
#endif

/* Coal installed by its installer (as opposed to a build run from the source folder)? Only then can it
   update itself; the installer puts it in %LOCALAPPDATA%\Programs\Coal. */
static bool CoalInstalledCopy()
{
	const QString app = QDir::cleanPath(QCoreApplication::applicationDirPath()).toLower();
	const QString programs = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
						 "/Programs/Coal")
					 .toLower();
	return app.startsWith(programs + "/");
}

int CoalRemoveThemeSources(const QString &themeId); // OBSBasic_CoalOverlays.cpp

/* When a paid plan ends, premium themes that came with it are taken off the user's scenes (themes they bought
   or uploaded stay). Never mid-stream: it waits until the stream ends. */
static void CoalEnforceLibrary(OBSBasic *main)
{
	if (main->StreamingActive())
		return; // checked again when the stream stops
	QStringList removed;
	for (const CoalLibraryItem &it : CoalAccount::Get()->library()) {
		if (it.entitled || it.isPrivate)
			continue;
		if (CoalRemoveThemeSources(it.localId) > 0)
			removed << it.name;
		QDir(CoalAccount::LibraryDirFor(it.slug)).removeRecursively();
	}
	if (removed.isEmpty())
		return;
	main->SaveProject();
	QMessageBox::information(main, QStringLiteral("Premium theme removed"),
				 QString("Your plan no longer includes %1, so it was taken off your scenes.\n\n"
					 "Upgrade to Ember or Inferno, or buy it on CoalStudio.gg, to get it back.")
					 .arg(removed.join(", ")));
}

/* ---- after login ---------------------------------------------------------- */
void OBSBasic::CoalAfterLogin()
{
	CoalSetupHealthBar();
	static bool hooked = false;
	if (!hooked) {
		hooked = true;
		connect(CoalAccount::Get(), &CoalAccount::libraryChanged, this, [this]() { CoalEnforceLibrary(this); });
		connect(this, &OBSBasic::StreamingStopped, this, [this]() { CoalEnforceLibrary(this); });
	}
	QTimer::singleShot(1500, this, [this]() {
		// One pop-up at a time: setup first (new users), then crash report, then the update notice.
		if (!config_get_bool(App()->GetUserConfig(), kSetup, "Done"))
			CoalFirstRunSetup();
		CoalOfferCrashReport();
		CoalCheckForUpdate(false);
	});
}

/* ---- update notice -------------------------------------------------------- */
static QList<int> VersionParts(const QString &v)
{
	QList<int> out;
	for (const QString &p : v.split('.'))
		out << p.toInt();
	while (out.size() < 3)
		out << 0;
	return out;
}

void OBSBasic::CoalCheckForUpdate(bool manual)
{
	// Never interrupt a stream or recording: ask again once it's over.
	if (!manual && (StreamingActive() || RecordingActive())) {
		QTimer::singleShot(10 * 60 * 1000, this, [this]() { CoalCheckForUpdate(false); });
		return;
	}
	auto *net = new QNetworkAccessManager(this);
	QNetworkRequest req(QUrl(CoalAccount::Get()->apiBase() + "/api/update"));
	req.setTransferTimeout(15000);
	QNetworkReply *r = net->get(req);
	connect(r, &QNetworkReply::finished, this, [this, r, net, manual]() {
		r->deleteLater();
		net->deleteLater();
		const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
		const QString latest = o["version"].toString();
		if (r->error() != QNetworkReply::NoError) {
			if (manual)
				QMessageBox::information(this, "Coal", QStringLiteral("Couldn't check for updates right now."));
			return;
		}
		if (latest.isEmpty() || VersionParts(latest) <= VersionParts(COAL_VERSION)) {
			if (manual)
				QMessageBox::information(this, "Coal", QString("You're on the latest version (%1).").arg(COAL_VERSION));
			return;
		}
		// The release must be signed with Coal's release key. Anything else is ignored.
		const QString file = o["file"].toString();
		const qint64 size = o["size"].toInteger();
		const QString sha = o["sha256"].toString();
		bool signedOk = false;
#if COAL_CAN_SELF_UPDATE
		const QByteArray text =
			QStringList{"coal-update", latest, file, QString::number(size), sha}.join('\n').toUtf8();
		signedOk = CoalReleaseSigned(text, QByteArray::fromBase64(o["sig"].toString().toLatin1()));
#endif
		const bool canInstall = signedOk && CoalInstalledCopy();
		if (!signedOk)
			blog(LOG_WARNING, "[Coal] Update %s: signature missing or not valid", latest.toUtf8().constData());

		QStringList notes;
		for (const QJsonValue &n : o["notes"].toArray())
			notes << "• " + n.toString().toHtmlEscaped();
		QMessageBox box(this);
		box.setWindowTitle(QStringLiteral("Update available"));
		box.setTextFormat(Qt::RichText);
		box.setText(QString("<b>Coal %1 is out.</b> You have %2. Would you like to update?")
				    .arg(latest.toHtmlEscaped(), COAL_VERSION));
		QString info = notes.isEmpty() ? QString() : QStringLiteral("<b>What's new</b><br>") + notes.join("<br>");
		if (canInstall)
			info += QStringLiteral("<br><br>Coal closes, updates and opens again by itself. Your scenes and settings stay.");
		box.setInformativeText(info);
		QPushButton *update = box.addButton(canInstall ? QStringLiteral("Update now") : QStringLiteral("Download"),
						    QMessageBox::AcceptRole);
		box.addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
		box.setDefaultButton(update);
		box.exec();
		if (box.clickedButton() != update)
			return; // asks again next time Coal opens
		if (!canInstall) {
			// A build run from the source folder, or an unsigned release: open the download instead.
			const QUrl url(o["url"].toString());
			if (url.scheme() == "https" || url.host() == QUrl(CoalAccount::Get()->apiBase()).host())
				QDesktopServices::openUrl(url);
			return;
		}
		CoalDownloadAndInstall(QUrl(o["url"].toString()), file, size, sha, latest);
	});
}

/* Downloads the installer next to Windows' temp files, checks it's exactly the signed one, runs it quietly
   (it closes Coal, updates, and opens Coal again), and closes Coal. */
void OBSBasic::CoalDownloadAndInstall(const QUrl &url, const QString &file, qint64 size, const QString &sha256,
				      const QString &version)
{
	static const QRegularExpression okName(R"(^Coal-Setup-\d+\.\d+\.\d+\.exe$)");
	if (!okName.match(file).hasMatch() || size <= 0 || url.scheme() != "https")
		return;
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::TempLocation) + "/Coal Update";
	QDir().mkpath(dir);
	const QString path = dir + "/" + file;
	auto *out = new QFile(path + ".part", this);
	if (!out->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		QMessageBox::warning(this, "Coal", QStringLiteral("Couldn't save the update. Is the disk full?"));
		out->deleteLater();
		return;
	}
	auto *hash = new QCryptographicHash(QCryptographicHash::Sha256);
	auto *net = new QNetworkAccessManager(this);
	QNetworkReply *r = net->get(QNetworkRequest(url));
	auto *progress = new QProgressDialog(QString("Downloading Coal %1…").arg(version), QStringLiteral("Cancel"), 0, 1000, this);
	progress->setWindowTitle(QStringLiteral("Updating Coal"));
	progress->setWindowModality(Qt::WindowModal);
	progress->setMinimumDuration(0);
	progress->setAutoClose(false);
	progress->setAutoReset(false);
	progress->setValue(0);
	connect(progress, &QProgressDialog::canceled, r, &QNetworkReply::abort);
	connect(r, &QNetworkReply::readyRead, this, [r, out, hash]() {
		const QByteArray chunk = r->readAll();
		hash->addData(chunk);
		out->write(chunk);
	});
	connect(r, &QNetworkReply::downloadProgress, progress, [progress, size](qint64 got, qint64) {
		progress->setValue(int(std::min<qint64>(1000, got * 1000 / size)));
		progress->setLabelText(QString("Downloading the update… %1 of %2 MB").arg(got / 1048576).arg(size / 1048576));
	});
	connect(r, &QNetworkReply::finished, this, [=]() {
		const QByteArray rest = r->readAll();
		hash->addData(rest);
		out->write(rest);
		out->close();
		const bool canceled = r->error() == QNetworkReply::OperationCanceledError;
		const bool okNet = r->error() == QNetworkReply::NoError;
		const QString got = QString::fromLatin1(hash->result().toHex());
		const qint64 gotSize = out->size();
		r->deleteLater();
		net->deleteLater();
		progress->deleteLater();
		delete hash;
		if (!okNet || gotSize != size || got != sha256) {
			out->remove();
			out->deleteLater();
			if (!canceled)
				QMessageBox::warning(this, "Coal",
						     okNet ? QStringLiteral("The update didn't download correctly, so it wasn't installed. Try again later.")
							   : QStringLiteral("Couldn't download the update. Check your internet and try again."));
			return;
		}
		QFile::remove(path);
		out->rename(path);
		out->deleteLater();
		blog(LOG_INFO, "[Coal] Update %s downloaded and checked; installing", version.toUtf8().constData());
		if (!QProcess::startDetached(path, {"/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/LAUNCH"})) {
			QMessageBox::warning(this, "Coal", QStringLiteral("Couldn't start the update. It's saved in:\n") + QDir::toNativeSeparators(path));
			return;
		}
		// The installer waits for Coal to close (and closes it if needed), then opens the new version.
		QTimer::singleShot(300, this, [this]() { close(); });
	});
}

/* ---- crash report --------------------------------------------------------- */
void OBSBasic::CoalOfferCrashReport()
{
	char path[512];
	QFileInfoList crashes;
	for (const char *sub : {"obs-studio/crashes", "coal/crashes"}) {
		if (GetAppConfigPath(path, sizeof(path), sub) > 0)
			crashes += QDir(QString::fromUtf8(path)).entryInfoList({"*.txt"}, QDir::Files, QDir::Time);
	}
	if (crashes.isEmpty() || !CoalAccount::Get()->signedIn())
		return;
	std::sort(crashes.begin(), crashes.end(),
		  [](const QFileInfo &a, const QFileInfo &b) { return a.lastModified() > b.lastModified(); });
	const QFileInfo newest = crashes.first();
	const qint64 seen = config_get_int(App()->GetUserConfig(), kSetup, "LastCrashSeen");
	const qint64 when = newest.lastModified().toSecsSinceEpoch();
	if (when <= seen || QDateTime::currentSecsSinceEpoch() - when > 7 * 86400)
		return;
	config_set_int(App()->GetUserConfig(), kSetup, "LastCrashSeen", when);
	config_save_safe(App()->GetUserConfig(), "tmp", nullptr);

	const auto answer = QMessageBox::question(
		this, QStringLiteral("Coal closed unexpectedly"),
		QStringLiteral("Coal crashed last time. Send the crash report to Coal support so it can be fixed?\n\n"
			       "It has technical details about Coal and your PC (graphics card, Windows version). "
			       "It doesn't include your stream keys or passwords. You'll see it under Support on CoalStudio.gg."),
		QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
	if (answer != QMessageBox::Yes)
		return;
	QFile f(newest.absoluteFilePath());
	if (!f.open(QIODevice::ReadOnly))
		return;
	QByteArray log = f.read(200000);
	// Belt and braces: strip anything that looks like a stream key or token before sending.
	static const QRegularExpression secret(R"((live_[A-Za-z0-9_]{10,}|sk_[A-Za-z0-9_-]{10,}|key=[^&\s]+|Bearer\s+\S+))");
	log = QString::fromUtf8(log).replace(secret, "[removed]").toUtf8();

	auto *net = new QNetworkAccessManager(this);
	QNetworkRequest req(QUrl(CoalAccount::Get()->apiBase() + "/api/crash"));
	req.setHeader(QNetworkRequest::ContentTypeHeader, "text/plain");
	req.setRawHeader("X-Coal-Version", COAL_VERSION);
	req.setRawHeader("Authorization", "Bearer " + CoalAccount::Get()->bearerToken().toUtf8());
	QNetworkReply *r = net->post(req, log);
	connect(r, &QNetworkReply::finished, this, [this, r, net]() {
		r->deleteLater();
		net->deleteLater();
		statusBar()->showMessage(r->error() == QNetworkReply::NoError ? QStringLiteral("Crash report sent. Thank you!")
									    : QStringLiteral("Couldn't send the crash report."),
					 8000);
	});
}

/* ---- first-run setup ------------------------------------------------------ */
void OBSBasic::CoalFirstRunSetup()
{
	CoalAccount *acct = CoalAccount::Get();
	QDialog dlg(this);
	dlg.setObjectName(QStringLiteral("coalLoginDialog"));
	dlg.setWindowTitle(QStringLiteral("Set up Coal"));
	dlg.setMinimumWidth(620);
	auto *root = new QVBoxLayout(&dlg);
	root->setContentsMargins(36, 30, 36, 26);
	root->setSpacing(14);
	auto *step = new QLabel(&dlg);
	step->setObjectName(QStringLiteral("coalFieldLabel"));
	root->addWidget(step);
	auto *pages = new QStackedWidget(&dlg);
	root->addWidget(pages, 1);

	auto makePage = [&](const QString &title, const QString &body) {
		auto *w = new QWidget(pages);
		auto *l = new QVBoxLayout(w);
		l->setContentsMargins(0, 0, 0, 0);
		l->setSpacing(12);
		auto *t = new QLabel(title, w);
		t->setObjectName(QStringLiteral("coalLoginTitle"));
		t->setWordWrap(true);
		l->addWidget(t);
		auto *b = new QLabel(body, w);
		b->setObjectName(QStringLiteral("coalCardBody"));
		b->setWordWrap(true);
		l->addWidget(b);
		pages->addWidget(w);
		return l;
	};

	// 1. Bring your setup over
	QVBoxLayout *p1 = makePage(QString("WELCOME, %1").arg(acct->displayName().toUpper().toHtmlEscaped()),
				   QStringLiteral("Coming from OBS or Streamlabs? Bring your scenes and sources over in one click. "
						  "Or start fresh and pick a theme in a minute."));
	auto *importBtn = new QPushButton(QStringLiteral("Import from OBS or Streamlabs"), &dlg);
	importBtn->setObjectName(QStringLiteral("coalInstallButton"));
	importBtn->setMinimumHeight(44);
	connect(importBtn, &QPushButton::clicked, &dlg, [this]() {
		// Coal's importer finds Streamlabs and OBS scene collections (and their settings) on this PC.
		CoalImportSetups();
	});
	p1->addWidget(importBtn);
	p1->addStretch(1);

	// 2. Where you stream + quality
	QVBoxLayout *p2 = makePage(QStringLiteral("WHERE DO YOU STREAM?"),
				   QStringLiteral("These come from the platforms connected to your CoalStudio.gg account."));
	auto *group = new QButtonGroup(&dlg);
	int withKey = 0;
	for (const CoalStreamTarget &t : acct->streamTargets()) {
		if (t.key.isEmpty())
			continue;
		auto *rb = new QRadioButton(QString("%1 · %2").arg(t.platform.left(1).toUpper() + t.platform.mid(1), t.label), &dlg);
		rb->setProperty("platform", t.platform);
		rb->setChecked(withKey == 0);
		group->addButton(rb);
		p2->addWidget(rb);
		withKey++;
	}
	if (!withKey) {
		auto *none = new QLabel(QStringLiteral("No stream keys yet. Connect Twitch or YouTube on CoalStudio.gg, or add a key by hand."), &dlg);
		none->setWordWrap(true);
		p2->addWidget(none);
		auto *open = new QPushButton(QStringLiteral("Open My Account on CoalStudio.gg"), &dlg);
		connect(open, &QPushButton::clicked, &dlg, [] { QDesktopServices::openUrl(QUrl(CoalAccount::Get()->apiBase() + "/account")); });
		p2->addWidget(open);
	}
	auto *quality = new QPushButton(QStringLiteral("Choose stream quality (Smooth, Balanced, High, Max)"), &dlg);
	quality->setMinimumHeight(40);
	connect(quality, &QPushButton::clicked, &dlg, [this]() { CoalShowQualityPresets(); });
	p2->addSpacing(8);
	p2->addWidget(quality);
	p2->addStretch(1);

	// 3. Scenes: one click for the starter set, or browse themes
	QVBoxLayout *p3 = makePage(QStringLiteral("SET UP YOUR SCENES"),
				   QStringLiteral("Coal builds the four scenes every stream needs: Starting Soon, Live (your game, "
						  "webcam and alerts), Be Right Back and Ending. Edit or swap them any time."));
	auto *quick = new QPushButton(QStringLiteral("Create my scenes (recommended)"), &dlg);
	quick->setObjectName(QStringLiteral("coalInstallButton"));
	quick->setMinimumHeight(48);
	p3->addWidget(quick);
	auto *quickStatus = new QLabel(&dlg);
	quickStatus->setObjectName(QStringLiteral("coalCardCredit"));
	quickStatus->setWordWrap(true);
	p3->addWidget(quickStatus);
	auto *themes = new QPushButton(QStringLiteral("Browse other looks"), &dlg);
	themes->setMinimumHeight(40);
	p3->addWidget(themes);
	connect(quick, &QPushButton::clicked, &dlg, [this, quick, quickStatus]() {
		quick->setEnabled(false);
		quick->setText(QStringLiteral("Building…"));
		QPointer<QPushButton> q(quick);
		QPointer<QLabel> st(quickStatus);
		CoalQuickSetup([q, st](const QString &result) {
			if (st)
				st->setText(result);
			if (q)
				q->setText(QStringLiteral("Scenes created"));
		});
	});
	p3->addStretch(1);

	auto *row = new QHBoxLayout();
	auto *skip = new QPushButton(QStringLiteral("Skip setup"), &dlg);
	auto *back = new QPushButton(QStringLiteral("Back"), &dlg);
	auto *next = new QPushButton(QStringLiteral("Next"), &dlg);
	next->setObjectName(QStringLiteral("coalInstallButton"));
	next->setDefault(true);
	row->addWidget(skip);
	row->addStretch(1);
	row->addWidget(back);
	row->addWidget(next);
	root->addLayout(row);

	auto refresh = [=]() {
		const int i = pages->currentIndex();
		step->setText(QString("STEP %1 OF 3").arg(i + 1));
		back->setVisible(i > 0);
		next->setText(i == 2 ? QStringLiteral("Finish") : QStringLiteral("Next"));
	};
	refresh();
	connect(back, &QPushButton::clicked, &dlg, [=]() {
		pages->setCurrentIndex(pages->currentIndex() - 1);
		refresh();
	});
	connect(next, &QPushButton::clicked, &dlg, [=, &dlg]() {
		if (pages->currentIndex() == 1 && group->checkedButton())
			CoalAccount::Get()->setChosenPlatform(group->checkedButton()->property("platform").toString());
		if (pages->currentIndex() == 2) {
			dlg.accept();
			return;
		}
		pages->setCurrentIndex(pages->currentIndex() + 1);
		refresh();
	});
	connect(skip, &QPushButton::clicked, &dlg, &QDialog::reject);
	bool openThemes = false;
	connect(themes, &QPushButton::clicked, &dlg, [&]() {
		openThemes = true;
		dlg.accept();
	});

	dlg.exec();
	config_set_bool(App()->GetUserConfig(), kSetup, "Done", true);
	config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
	if (openThemes)
		CoalShowOverlayLibrary();
}

/* ---- stream health bar ---------------------------------------------------- */
void OBSBasic::CoalSetupHealthBar()
{
	if (coalHealthLabel)
		return;
	coalHealthLabel = new QLabel(statusBar());
	coalHealthLabel->setObjectName(QStringLiteral("coalHealth"));
	coalHealthLabel->setTextFormat(Qt::RichText);
	statusBar()->addWidget(coalHealthLabel, 1);
	coalHealthLabel->hide();
	coalHealthTimer.setInterval(2000);
	connect(&coalHealthTimer, &QTimer::timeout, this, &OBSBasic::CoalUpdateHealth);
	connect(this, &OBSBasic::StreamingStarted, this, [this]() {
		coalHealthLastDropped = coalHealthLastTotal = 0;
		coalHealthLastLagged = obs_get_lagged_frames();
		coalHealthLastRendered = obs_get_total_frames();
		coalHealthLastSkipped = video_output_get_skipped_frames(obs_get_video());
		coalHealthTimer.start();
		coalHealthLabel->setText(QStringLiteral("<span style='color:#9C9188'>● Checking stream…</span>"));
		coalHealthLabel->show();
	});
	connect(this, &OBSBasic::StreamingStopped, this, [this]() {
		coalHealthTimer.stop();
		coalHealthLabel->hide();
	});
}

void OBSBasic::CoalUpdateHealth()
{
	OBSOutputAutoRelease out = obs_frontend_get_streaming_output();
	if (!out || !coalHealthLabel)
		return;
	static uint64_t lastBytes = 0;
	static qint64 lastMs = 0;
	const uint32_t dropped = obs_output_get_frames_dropped(out);
	const uint32_t total = obs_output_get_total_frames(out);
	const uint32_t lagged = obs_get_lagged_frames();
	const uint32_t rendered = obs_get_total_frames();
	const uint32_t skipped = video_output_get_skipped_frames(obs_get_video());
	const uint64_t bytes = obs_output_get_total_bytes(out);
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

	const double dTotal = total > coalHealthLastTotal ? total - coalHealthLastTotal : 0;
	const double dropPct = dTotal > 0 ? 100.0 * (dropped - qMin(dropped, coalHealthLastDropped)) / dTotal : 0;
	const double dRendered = rendered > coalHealthLastRendered ? rendered - coalHealthLastRendered : 0;
	const double lagPct = dRendered > 0 ? 100.0 * (lagged - qMin(lagged, coalHealthLastLagged)) / dRendered : 0;
	const double skipPct = dRendered > 0 ? 100.0 * (skipped - qMin(skipped, coalHealthLastSkipped)) / dRendered : 0;
	const int kbps = (lastMs && nowMs > lastMs && bytes >= lastBytes) ? int((bytes - lastBytes) * 8 / (nowMs - lastMs)) : 0;
	const float congestion = obs_output_get_congestion(out);
	coalHealthLastDropped = dropped;
	coalHealthLastTotal = total;
	coalHealthLastLagged = lagged;
	coalHealthLastRendered = rendered;
	coalHealthLastSkipped = skipped;
	lastBytes = bytes;
	lastMs = nowMs;

	QString color = "#3FD07A", text;
	if (dropPct >= 5.0) {
		color = "#FF4D4D";
		text = QString("Your internet can't keep up: %1% of frames dropped. Lower the bitrate in Settings › Output.")
			       .arg(dropPct, 0, 'f', 1);
	} else if (skipPct >= 2.0) {
		color = "#FF4D4D";
		text = QStringLiteral("Your PC can't keep up encoding. Lower the output resolution or use a faster encoder preset.");
	} else if (lagPct >= 2.0) {
		color = "#F5C542";
		text = QStringLiteral("Your game is using too much GPU, so the stream stutters. Cap your game's FPS.");
	} else if (dropPct >= 0.5 || congestion > 0.5f) {
		color = "#F5C542";
		text = QString("Connection is a bit unstable (%1% dropped). Keep an eye on it.").arg(dropPct, 0, 'f', 1);
	} else {
		text = kbps > 0 ? QString("Stream healthy · %1 kbps").arg(kbps) : QStringLiteral("Stream healthy");
	}
	if (!coalExtraOutputs.empty())
		text += QString(" · also live on %1 more").arg(coalExtraOutputs.size());
	else if (CoalAccount::Get()->useCloud())
		text += QStringLiteral(" · via Coal Cloud");
	coalHealthLabel->setText(QString("<span style='color:%1'>●</span> <span style='color:#EDE6DE'>%2</span>")
					 .arg(color, text.toHtmlEscaped()));
}

/* ---- multistream from this PC --------------------------------------------- */
static QString RtmpServerFor(const CoalStreamTarget &t)
{
	if (t.platform == "twitch")
		return QStringLiteral("rtmp://live.twitch.tv/app"); // "auto" only works through OBS's Twitch service
	return t.server;
}

void OBSBasic::CoalStartMultistream()
{
	CoalStopMultistream();
	CoalStartVerticalStreams(); // the 9:16 canvas has its own encoder and destinations
	if (CoalAccount::Get()->useCloud())
		return; // Coal Cloud copies to the other platforms; nothing extra to upload from this PC
	OBSOutputAutoRelease main = obs_frontend_get_streaming_output();
	if (!main)
		return;
	obs_encoder_t *venc = obs_output_get_video_encoder(main);
	obs_encoder_t *aenc = obs_output_get_audio_encoder(main, 0);
	if (!venc || !aenc)
		return;

	CoalAccount *acct = CoalAccount::Get();
	const QStringList also = acct->alsoStreamTo();
	const QString mainPlatform = acct->effectivePlatform();
	for (const CoalStreamTarget &t : acct->streamTargets()) {
		if (t.key.isEmpty() || t.platform == mainPlatform || !also.contains(t.platform))
			continue;
		if (CoalVerticalCanvas() && QString::fromUtf8(config_get_string(App()->GetUserConfig(), "CoalVertical", "Platforms")).split(',').contains(t.platform))
			continue; // goes out vertical instead (CoalStartVerticalStreams)
		const QString server = RtmpServerFor(t);
		if (server.isEmpty())
			continue;
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "server", server.toUtf8().constData());
		obs_data_set_string(s, "key", t.key.toUtf8().constData());
		const QString name = "coal_multistream_" + t.platform;
		OBSServiceAutoRelease svc = obs_service_create_private("rtmp_custom", name.toUtf8().constData(), s);
		OBSOutputAutoRelease out = obs_output_create("rtmp_output", name.toUtf8().constData(), nullptr, nullptr);
		if (!svc || !out)
			continue;
		// Same encoded video/audio as the main stream: no extra encoding load, only extra upload.
		obs_output_set_video_encoder(out, venc);
		obs_output_set_audio_encoder(out, aenc, 0);
		obs_output_set_service(out, svc);
		obs_output_set_reconnect_settings(out, 25, 2);
		if (obs_output_start(out)) {
			coalExtraOutputs.push_back(OBSOutput(out.Get()));
			coalExtraServices.push_back(OBSService(svc.Get()));
			blog(LOG_INFO, "[Coal] Multistream: also live on %s", t.platform.toUtf8().constData());
		} else {
			const char *err = obs_output_get_last_error(out);
			blog(LOG_WARNING, "[Coal] Multistream to %s failed to start: %s", t.platform.toUtf8().constData(),
			     err ? err : "unknown");
			statusBar()->showMessage(QString("Couldn't also go live on %1.").arg(t.platform), 10000);
		}
	}
}

void OBSBasic::CoalStopMultistream()
{
	for (OBSOutput &o : coalExtraOutputs)
		obs_output_stop(o);
	coalExtraOutputs.clear();
	coalExtraServices.clear();
}

/* ---- Stream quality presets ------------------------------------------------
 * Four one-click setups for new streamers. Numbers follow the platforms' published guidelines
 * (Twitch: H.264, constant bitrate, 2 s keyframes; 3000 kbps 720p30, 4500 kbps 720p60,
 * 6000 kbps 1080p60, its cap). "Max" goes past Twitch's cap for YouTube and Kick; on Twitch,
 * Coal's built-in service limits still cap it at 6000. The canvas stays as it is; only the
 * stream's output size changes, so layouts never move. Prefers the GPU encoder.
 * ------------------------------------------------------------------------- */
extern bool EncoderAvailable(const char *encoder);

namespace {
struct CoalQualityPreset {
	const char *id, *name, *blurb;
	int cx, cy, fps, kbps;
	const char *nvenc, *amd, *qsv, *x264; // encoder presets, fastest -> best
	double uploadMbps;
};

const CoalQualityPreset kCoalPresets[] = {
	{"smooth", "Smooth", "For older PCs, laptops or slow internet. Lightest on your computer.", 1280, 720, 30, 3000,
	 "p2", "speed", "speed", "superfast", 4.0},
	{"balanced", "Balanced (recommended)", "Smooth 60 fps at 720p. Looks great on phones and most viewers' screens.",
	 1280, 720, 60, 4500, "p4", "balanced", "balanced", "veryfast", 6.0},
	{"high", "High quality", "Full HD 1080p at 60 fps. Twitch's top setting. Needs a decent PC and connection.", 1920,
	 1080, 60, 6000, "p5", "quality", "quality", "veryfast", 8.0},
	{"max", "Max (YouTube and Kick)", "1080p60 at a higher bitrate for the sharpest picture. Twitch caps it at 6000 automatically.",
	 1920, 1080, 60, 8000, "p6", "quality", "quality", "veryfast", 12.0},
};

QString CoalBestEncoder(QString *label)
{
	if (EncoderAvailable("obs_nvenc_h264_tex") || EncoderAvailable("ffmpeg_nvenc")) {
		*label = QStringLiteral("your NVIDIA graphics card (NVENC), so your game keeps the CPU");
		return SIMPLE_ENCODER_NVENC;
	}
	if (EncoderAvailable("h264_texture_amf")) {
		*label = QStringLiteral("your AMD graphics card, so your game keeps the CPU");
		return SIMPLE_ENCODER_AMD;
	}
	if (EncoderAvailable("obs_qsv11_v2") || EncoderAvailable("obs_qsv11")) {
		*label = QStringLiteral("your Intel graphics (Quick Sync), so your game keeps the CPU");
		return SIMPLE_ENCODER_QSV;
	}
	*label = QStringLiteral("your processor (x264). A graphics card encoder would be lighter, but none was found");
	return SIMPLE_ENCODER_X264;
}
} // namespace

QString CoalBestEncoderId(QString *label)
{
	return CoalBestEncoder(label);
}

QString OBSBasic::CoalCurrentQualityPreset()
{
	return QString::fromUtf8(config_get_string(Config(), "CoalQuality", "Preset"));
}

bool OBSBasic::CoalApplyQualityPreset(const QString &id, QString *error)
{
	const CoalQualityPreset *p = nullptr;
	for (const CoalQualityPreset &q : kCoalPresets)
		if (id == q.id)
			p = &q;
	if (!p)
		return false;
	if (Active()) {
		if (error)
			*error = QStringLiteral("Stop streaming and recording first, then change quality.");
		return false;
	}
	QString encLabel;
	const QString enc = CoalBestEncoder(&encLabel);
	config_t *c = Config();
	config_set_string(c, "Output", "Mode", "Simple");
	config_set_string(c, "SimpleOutput", "StreamEncoder", enc.toUtf8().constData());
	config_set_uint(c, "SimpleOutput", "VBitrate", p->kbps);
	config_set_uint(c, "SimpleOutput", "ABitrate", 160);
	config_set_bool(c, "SimpleOutput", "UseAdvanced", false);
	config_set_string(c, "SimpleOutput", "NVENCPreset2", p->nvenc);
	config_set_string(c, "SimpleOutput", "AMDPreset", p->amd);
	config_set_string(c, "SimpleOutput", "QSVPreset", p->qsv);
	config_set_string(c, "SimpleOutput", "Preset", p->x264);
	// Output size: scale the canvas down to the preset (never up), keeping its shape.
	const uint32_t baseCX = config_get_uint(c, "Video", "BaseCX"), baseCY = config_get_uint(c, "Video", "BaseCY");
	uint32_t outCX = p->cx, outCY = p->cy;
	if (baseCX && baseCY) {
		if (baseCY < outCY) {
			outCX = baseCX;
			outCY = baseCY;
		} else {
			outCX = uint32_t(double(baseCX) * outCY / baseCY + 0.5) & ~1u; // even widths for H.264
		}
	}
	config_set_uint(c, "Video", "OutputCX", outCX);
	config_set_uint(c, "Video", "OutputCY", outCY);
	config_set_uint(c, "Video", "FPSType", 0);
	config_set_string(c, "Video", "FPSCommon", std::to_string(p->fps).c_str());
	config_set_string(c, "CoalQuality", "Preset", p->id);
	config_save_safe(c, "tmp", nullptr);
	ResetVideo();
	ResetOutputs();
	blog(LOG_INFO, "[Coal] Quality preset '%s': %ux%u %dfps %d kbps, encoder %s", p->id, outCX, outCY, p->fps,
	     p->kbps, enc.toUtf8().constData());
	return true;
}

void OBSBasic::CoalShowQualityPresets()
{
	QDialog dlg(this);
	dlg.setObjectName(QStringLiteral("coalLoginDialog"));
	dlg.setWindowTitle(QStringLiteral("Stream quality"));
	dlg.setMinimumWidth(620);
	auto *root = new QVBoxLayout(&dlg);
	root->setContentsMargins(32, 26, 32, 22);
	root->setSpacing(10);
	auto *title = new QLabel(QStringLiteral("STREAM QUALITY"), &dlg);
	title->setObjectName(QStringLiteral("coalLoginTitle"));
	root->addWidget(title);
	QString encLabel;
	CoalBestEncoder(&encLabel);
	auto *intro = new QLabel(QStringLiteral("Pick one and Coal sets resolution, frame rate, bitrate and encoder for you. "
						"Coal will use %1. Your scenes don't change.")
					 .arg(encLabel),
				 &dlg);
	intro->setObjectName(QStringLiteral("coalCardBody"));
	intro->setWordWrap(true);
	root->addWidget(intro);

	auto *group = new QButtonGroup(&dlg);
	const QString current = CoalCurrentQualityPreset();
	for (const CoalQualityPreset &p : kCoalPresets) {
		auto *rb = new QRadioButton(
			QStringLiteral("%1   ·   %2p%3, %4 kbps, needs about %5 Mbps upload")
				.arg(QString::fromUtf8(p.name))
				.arg(p.cy)
				.arg(p.fps)
				.arg(p.kbps)
				.arg(p.uploadMbps, 0, 'f', 0),
			&dlg);
		rb->setProperty("preset", p.id);
		rb->setChecked(current.isEmpty() ? QString(p.id) == "balanced" : current == p.id);
		group->addButton(rb);
		root->addWidget(rb);
		auto *blurb = new QLabel(QString::fromUtf8(p.blurb), &dlg);
		blurb->setObjectName(QStringLiteral("coalCardCredit"));
		blurb->setWordWrap(true);
		blurb->setContentsMargins(26, 0, 0, 6);
		root->addWidget(blurb);
	}
	auto *status = new QLabel(&dlg);
	status->setObjectName(QStringLiteral("coalCardCredit"));
	status->setWordWrap(true);
	root->addWidget(status);

	auto *row = new QHBoxLayout();
	auto *test = new QPushButton(QStringLiteral("Not sure? Test my internet"), &dlg);
	test->setToolTip(QStringLiteral("Runs a short speed test and picks settings for your connection"));
	auto *cancel = new QPushButton(QStringLiteral("Cancel"), &dlg);
	auto *apply = new QPushButton(QStringLiteral("Use this"), &dlg);
	apply->setObjectName(QStringLiteral("coalInstallButton"));
	apply->setDefault(true);
	row->addWidget(test);
	row->addStretch(1);
	row->addWidget(cancel);
	row->addWidget(apply);
	root->addLayout(row);

	connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
	connect(test, &QPushButton::clicked, &dlg, [this, &dlg]() {
		dlg.reject();
		QMetaObject::invokeMethod(this, "on_autoConfigure_triggered");
		CoalAccount::Get()->ApplyStreamTarget();
	});
	connect(apply, &QPushButton::clicked, &dlg, [this, &dlg, group, status]() {
		if (!group->checkedButton())
			return;
		QString err;
		if (CoalApplyQualityPreset(group->checkedButton()->property("preset").toString(), &err)) {
			ShowStatusBarMessage(QStringLiteral("Stream quality set: %1").arg(group->checkedButton()->text().section("   ·", 0, 0)));
			dlg.accept();
		} else {
			status->setText(err);
		}
	});
	dlg.exec();
}
