#include "CoalAccount.hpp"

#include <OBSApp.hpp>
#include <widgets/OBSBasic.hpp>

#include <obs.hpp>
#include <util/config-file.h>

#include <QApplication>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QPushButton>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrlQuery>
#include <QUuid>
#include <QVBoxLayout>

#include <memory>

#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#pragma comment(lib, "crypt32.lib")
#endif

// Live in OBSBasic_CoalOverlays.cpp.
int CoalSendAlert(const QString &eventQuery);
void CoalHubEmit(const QString &event, const QJsonObject &data); // OBSBasic_CoalHub.cpp
void CoalReloadAlertOverlays();

static const char *kSection = "CoalAccount";
static constexpr qint64 kOfflineGraceSecs = 7 * 24 * 3600; // keep working on cached plan if CoalStudio.gg is unreachable

static config_t *Cfg()
{
	return App()->GetUserConfig();
}

/* ---- token at rest: DPAPI on Windows (tied to this Windows user) ---------- */
static QByteArray Protect(const QByteArray &plain)
{
#ifdef _WIN32
	DATA_BLOB in{(DWORD)plain.size(), (BYTE *)plain.data()}, out{};
	if (CryptProtectData(&in, L"Coal", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
		QByteArray r((const char *)out.pbData, (int)out.cbData);
		LocalFree(out.pbData);
		return "dpapi:" + r.toBase64();
	}
#endif
	return "plain:" + plain.toBase64();
}

static QByteArray Unprotect(const QByteArray &stored)
{
	if (stored.startsWith("plain:"))
		return QByteArray::fromBase64(stored.mid(6));
#ifdef _WIN32
	if (stored.startsWith("dpapi:")) {
		QByteArray blob = QByteArray::fromBase64(stored.mid(6));
		DATA_BLOB in{(DWORD)blob.size(), (BYTE *)blob.data()}, out{};
		if (CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
			QByteArray r((const char *)out.pbData, (int)out.cbData);
			LocalFree(out.pbData);
			return r;
		}
	}
#endif
	return {};
}

CoalAccount *CoalAccount::Get()
{
	static CoalAccount *instance = new CoalAccount(qApp);
	return instance;
}

CoalAccount::CoalAccount(QObject *parent) : QObject(parent), net(new QNetworkAccessManager(this))
{
	devicePoll.setSingleShot(true);
	connect(&devicePoll, &QTimer::timeout, this, &CoalAccount::PollDeviceToken);
	libraryTimer.setInterval(60 * 1000);
	connect(&libraryTimer, &QTimer::timeout, this, [this]() {
		SyncLibrary();
		SyncAlerts();
	});
	meTimer.setInterval(30 * 60 * 1000); // plan / keys can change on the website
	connect(&meTimer, &QTimer::timeout, this, &CoalAccount::Refresh);
	tipsTimer.setInterval(8000);
	connect(&tipsTimer, &QTimer::timeout, this, &CoalAccount::PollTips);
	LoadState();
}

QString CoalAccount::apiBase() const
{
	const QByteArray env = qgetenv("COAL_API_BASE"); // for local testing against a dev server
	if (!env.isEmpty())
		return QString::fromUtf8(env).remove(QRegularExpression("/$"));
	const char *v = config_get_string(Cfg(), kSection, "ApiBase");
	return (v && *v) ? QString::fromUtf8(v) : QStringLiteral(COAL_DEFAULT_API_BASE);
}

void CoalAccount::LoadState()
{
	const char *t = config_get_string(Cfg(), kSection, "Token");
	token = t ? QString::fromUtf8(Unprotect(QByteArray(t))) : QString();
	const char *cached = config_get_string(Cfg(), kSection, "CachedMe");
	const qint64 cachedAt = config_get_int(Cfg(), kSection, "CachedAt");
	if (signedIn() && cached && *cached && QDateTime::currentSecsSinceEpoch() - cachedAt < kOfflineGraceSecs)
		ApplyMe(QJsonDocument::fromJson(QByteArray(cached)).object(), true);
}

void CoalAccount::SaveToken(const QString &t)
{
	token = t;
	if (t.isEmpty()) {
		config_remove_value(Cfg(), kSection, "Token");
		config_remove_value(Cfg(), kSection, "CachedMe");
	} else {
		config_set_string(Cfg(), kSection, "Token", Protect(t.toUtf8()).constData());
	}
	config_save_safe(Cfg(), "tmp", nullptr);
}

QNetworkReply *CoalAccount::Request(const QString &method, const QString &path, const QByteArray &body, bool auth)
{
	QNetworkRequest req(QUrl(path.startsWith("http") ? path : apiBase() + path));
	req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	req.setHeader(QNetworkRequest::UserAgentHeader, QString("Coal/%1 (%2)").arg(App()->GetVersionString(false).c_str(),
										      QSysInfo::prettyProductName()));
	req.setTransferTimeout(20000);
	// Only ever send the token to our own server.
	if (auth && signedIn() && req.url().host() == QUrl(apiBase()).host())
		req.setRawHeader("Authorization", "Bearer " + token.toUtf8());
	if (method == "POST")
		return net->post(req, body);
	return net->get(req);
}

/* ---- Log in with browser (device code flow) ------------------------------ */
void CoalAccount::StartDeviceLogin(const QString &via)
{
	QJsonObject b{{"device_name", QSysInfo::machineHostName().left(60)}};
	QNetworkReply *r = Request("POST", "/api/device/start", QJsonDocument(b).toJson(), false);
	connect(r, &QNetworkReply::finished, this, [this, r, via]() {
		r->deleteLater();
		const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
		if (r->error() != QNetworkReply::NoError || o["device_code"].toString().isEmpty()) {
			emit loginFinished(false, QStringLiteral("Couldn't reach the Coal server (%1). Check your internet, or that the local site is running.").arg(apiBase()));
			return;
		}
		deviceCode = o["device_code"].toString();
		pollIntervalMs = qMax(2, o["interval"].toInt(3)) * 1000;
		deviceExpires = QDateTime::currentDateTimeUtc().addSecs(o["expires_in"].toInt(600));
		QString url = o["verification_uri_complete"].toString();
		if (via == "twitch" || via == "youtube" || via == "kick") // Coal: Kick too
			url += (url.contains('?') ? "&via=" : "?via=") + via;
		// Only open our own site, whatever the server says.
		if (QUrl(url).host() == QUrl(apiBase()).host())
			QDesktopServices::openUrl(QUrl(url));
		emit deviceCodeReady(o["user_code"].toString(), url);
		devicePoll.start(pollIntervalMs);
	});
}

void CoalAccount::CancelDeviceLogin()
{
	devicePoll.stop();
	deviceCode.clear();
}

void CoalAccount::PollDeviceToken()
{
	if (deviceCode.isEmpty())
		return;
	if (QDateTime::currentDateTimeUtc() > deviceExpires) {
		deviceCode.clear();
		emit loginFinished(false, QStringLiteral("The code expired. Click Log in again."));
		return;
	}
	QNetworkReply *r = Request("POST", "/api/device/token", QJsonDocument(QJsonObject{{"device_code", deviceCode}}).toJson(), false);
	connect(r, &QNetworkReply::finished, this, [this, r]() {
		r->deleteLater();
		if (deviceCode.isEmpty())
			return; // cancelled meanwhile
		const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
		const QString err = o["error"].toString();
		if (!o["access_token"].toString().isEmpty()) {
			deviceCode.clear();
			SaveToken(o["access_token"].toString());
			Refresh();
			SyncLibrary(true);
			SyncAlerts();
			emit loginFinished(true, QString());
		} else if (err == "authorization_pending" || err == "slow_down" || (r->error() != QNetworkReply::NoError && err.isEmpty())) {
			if (err == "slow_down")
				pollIntervalMs += 2000;
			devicePoll.start(pollIntervalMs);
		} else {
			deviceCode.clear();
			emit loginFinished(false, err == "access_denied" ? QStringLiteral("Login was cancelled in the browser.")
									 : QStringLiteral("The code expired. Click Log in again."));
		}
	});
}

void CoalAccount::Logout()
{
	if (signedIn()) {
		QNetworkReply *r = Request("POST", "/api/logout");
		connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
	}
	SaveToken(QString());
	me = {};
	currentPlan = "spark";
	targets.clear();
	libraryTimer.stop();
	meTimer.stop();
	emit signedOut();
	emit accountChanged();
}

/* ---- Account, plan and stream keys --------------------------------------- */
void CoalAccount::Refresh()
{
	if (!signedIn())
		return;
	QNetworkReply *r = Request("GET", "/api/me");
	connect(r, &QNetworkReply::finished, this, [this, r]() {
		r->deleteLater();
		const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (status == 401) { // token revoked ("Sign out all apps") or expired
			Logout();
			return;
		}
		if (r->error() != QNetworkReply::NoError)
			return; // offline: keep the cached account
		const QByteArray raw = r->readAll();
		const QJsonObject o = QJsonDocument::fromJson(raw).object();
		if (o.isEmpty())
			return;
		// Cache without stream keys: keys are fetched fresh each launch.
		QJsonObject cache = o;
		QJsonArray conns;
		for (const QJsonValue &v : o["connections"].toArray()) {
			QJsonObject c = v.toObject();
			c.remove("key");
			conns.append(c);
		}
		cache["connections"] = conns;
		config_set_string(Cfg(), kSection, "CachedMe", QJsonDocument(cache).toJson(QJsonDocument::Compact).constData());
		config_set_int(Cfg(), kSection, "CachedAt", QDateTime::currentSecsSinceEpoch());
		config_save_safe(Cfg(), "tmp", nullptr);
		ApplyMe(o, false);
	});
	if (!meTimer.isActive())
		meTimer.start();
	if (!libraryTimer.isActive())
		libraryTimer.start();
}

void CoalAccount::ApplyMe(const QJsonObject &o, bool fromCache)
{
	me = o;
	const QString p = o["plan"].toString("spark");
	currentPlan = (p == "ember" || p == "inferno") ? p : (p == "pro" ? QStringLiteral("ember") : QStringLiteral("spark"));
	targets.clear();
	for (const QJsonValue &v : o["connections"].toArray()) {
		const QJsonObject c = v.toObject();
		CoalStreamTarget t;
		t.id = c["id"].toInt();
		t.platform = c["platform"].toString();
		t.label = c["display_name"].toString(c["login"].toString());
		t.service = c["service"].toString();
		t.server = c["server"].toString();
		t.key = c["key"].toString();
		t.error = c["error"].toString(c["note"].toString());
		t.isMain = c["is_main"].toBool();
		targets.append(t);
	}
	const QJsonObject relay = o["relay"].toObject();
	relayServer = relay["server"].toString();
	relayKey = relay["key"].toString();
	if (!fromCache) {
		ApplyStreamTarget();
		if (useCloud())
			PushRelayTargets();
	}
	emit accountChanged();
}

int CoalAccount::featureInt(const char *name, int fallback) const
{
	const QJsonValue v = me["features"].toObject()[name];
	return v.isDouble() ? v.toInt() : fallback;
}

bool CoalAccount::featureBool(const char *name) const
{
	return me["features"].toObject()[name].toBool(false);
}

QString CoalAccount::chosenPlatform() const
{
	const char *p = config_get_string(Cfg(), kSection, "StreamPlatform");
	return p ? QString::fromUtf8(p) : QString();
}

void CoalAccount::setChosenPlatform(const QString &platform)
{
	config_set_string(Cfg(), kSection, "StreamPlatform", platform.toUtf8().constData());
	config_save_safe(Cfg(), "tmp", nullptr);
	ApplyStreamTarget();
	emit accountChanged(); // the chat panel, viewer pills and menus follow the platform Go Live now uses
}

QString CoalAccount::effectivePlatform() const
{
	const QString want = chosenPlatform();
	for (const auto &t : targets)
		if (!t.key.isEmpty() && t.platform == want)
			return t.platform;
	for (const auto &t : targets)
		if (!t.key.isEmpty() && t.isMain)
			return t.platform;
	for (const auto &t : targets)
		if (!t.key.isEmpty())
			return t.platform;
	return QString();
}

QStringList CoalAccount::alsoStreamTo() const
{
	// Streaming to more than one place at once from this PC is free on every plan (Coal Cloud is Inferno).
	const char *v = config_get_string(Cfg(), kSection, "AlsoStreamTo");
	return v ? QString::fromUtf8(v).split(',', Qt::SkipEmptyParts) : QStringList();
}

void CoalAccount::setAlsoStreamTo(const QStringList &platforms)
{
	config_set_string(Cfg(), kSection, "AlsoStreamTo", platforms.join(',').toUtf8().constData());
	config_save_safe(Cfg(), "tmp", nullptr);
	if (useCloud())
		PushRelayTargets();
	emit accountChanged();
}

bool CoalAccount::useCloud() const
{
	return cloudAvailable() && config_get_bool(Cfg(), kSection, "UseCloud");
}

void CoalAccount::setUseCloud(bool on)
{
	config_set_bool(Cfg(), kSection, "UseCloud", on);
	config_save_safe(Cfg(), "tmp", nullptr);
	if (on)
		PushRelayTargets();
	ApplyStreamTarget();
	emit accountChanged();
}

// Tell CoalStudio.gg which platforms the relay copies to: the main one plus every "Also stream to" pick.
void CoalAccount::PushRelayTargets()
{
	const QString main = effectivePlatform();
	const QStringList also = alsoStreamTo();
	QJsonArray ids;
	for (const auto &t : targets)
		if (t.id && !t.key.isEmpty() && (t.platform == main || also.contains(t.platform)))
			ids.append(t.id);
	QNetworkReply *r = Request("POST", "/api/relay/targets", QJsonDocument(QJsonObject{{"connection_ids", ids}}).toJson());
	connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
}

// Points the stream output at the chosen platform's key. Never while live.
void CoalAccount::ApplyStreamTarget()
{
	OBSBasic *main = OBSBasic::Get();
	if (!main || targets.isEmpty() || main->StreamingActive())
		return;
	if (!config_get_bool(Cfg(), kSection, "AutoStreamKey") && config_has_user_value(Cfg(), kSection, "AutoStreamKey"))
		return; // user turned it off and manages keys in Settings > Stream

	CoalStreamTarget cloud;
	if (useCloud()) {
		cloud.platform = "coal-cloud";
		cloud.service = "Custom";
		cloud.server = relayServer;
		cloud.key = relayKey;
	}
	const QString want = chosenPlatform();
	const CoalStreamTarget *pick = useCloud() ? &cloud : nullptr;
	for (const auto &t : targets)
		if (!t.key.isEmpty() && t.platform == want)
			pick = &t;
	for (const auto &t : targets)
		if (!pick && !t.key.isEmpty() && t.isMain)
			pick = &t;
	for (const auto &t : targets)
		if (!pick && !t.key.isEmpty())
			pick = &t;
	if (!pick)
		return;

	const bool common = pick->service == "Twitch" || pick->service.startsWith("YouTube");
	const char *type = common ? "rtmp_common" : "rtmp_custom";

	// Test stream (Twitch only): Twitch takes the stream but keeps it private.
	const QString key = testMode && pick->service == "Twitch" ? pick->key + "?bandwidthtest=true" : pick->key;

	// Skip if nothing changed (avoids rewriting service.json on every refresh).
	obs_service_t *cur = main->GetService();
	if (cur && strcmp(obs_service_get_id(cur), type) == 0) {
		OBSDataAutoRelease s = obs_service_get_settings(cur);
		if (key == obs_data_get_string(s, "key") &&
		    (!common || pick->service == obs_data_get_string(s, "service")))
			return;
	}

	OBSDataAutoRelease settings = obs_data_create();
	if (common) {
		obs_data_set_string(settings, "service", pick->service.toUtf8().constData());
		obs_data_set_string(settings, "server",
				    pick->server.isEmpty() ? "auto" : pick->server.toUtf8().constData());
	} else {
		obs_data_set_string(settings, "server", pick->server.toUtf8().constData());
	}
	obs_data_set_string(settings, "key", key.toUtf8().constData());
	OBSServiceAutoRelease svc = obs_service_create(type, "default_service", settings, nullptr);
	if (!svc)
		return;
	main->SetService(svc);
	main->SaveService();
	blog(LOG_INFO, "[Coal] Stream output set to %s from CoalStudio.gg account", pick->platform.toUtf8().constData());
}

void CoalAccount::setTestStream(bool on)
{
	if (testMode == on)
		return;
	testMode = on;
	blog(LOG_INFO, "[Coal] Twitch test stream %s", on ? "on (private, no notifications)" : "off");
	ApplyStreamTarget();
}

/* ---- Library sync: Marketplace -> this PC -------------------------------- */
QString CoalAccount::LibraryDirFor(const QString &slug)
{
	char path[512];
	if (GetAppConfigPath(path, sizeof(path), "coal/overlays") <= 0)
		return QString();
	return QDir::cleanPath(QString::fromUtf8(path)) + "/lib-" + slug;
}

void CoalAccount::SyncLibrary(bool force)
{
	if (!signedIn())
		return;
	QNetworkReply *r = Request("GET", "/api/library/stamp");
	connect(r, &QNetworkReply::finished, this, [this, r, force]() {
		r->deleteLater();
		const QString stamp = QJsonDocument::fromJson(r->readAll()).object()["stamp"].toString();
		if (stamp.isEmpty() || (!force && stamp == libraryStamp))
			return;
		// The stamp ends with the plan, so a plan change on CoalStudio.gg shows up here within a minute.
		if (!libraryStamp.isEmpty() && stamp.section('.', -1) != libraryStamp.section('.', -1))
			Refresh();
		QNetworkReply *lr = Request("GET", "/api/library");
		connect(lr, &QNetworkReply::finished, this, [this, lr]() {
			lr->deleteLater();
			const QJsonObject o = QJsonDocument::fromJson(lr->readAll()).object();
			if (lr->error() != QNetworkReply::NoError || !o.contains("items"))
				return;
			libraryStamp = o["stamp"].toString();
			QVector<CoalLibraryItem> items;
			QStringList keep;
			static const QRegularExpression safeSlug("^[a-z0-9-]{2,40}$");
			for (const QJsonValue &v : o["items"].toArray()) {
				const QJsonObject it = v.toObject();
				CoalLibraryItem li;
				li.slug = it["slug"].toString();
				if (!safeSlug.match(li.slug).hasMatch())
					continue;
				li.name = it["name"].toString();
				li.creator = it["creator"].toString();
				li.tier = it["tier"].toString();
				li.source = it["source"].toString();
				li.version = it["version"].toInt();
				li.entitled = it["entitled"].toBool();
				li.isPrivate = it["private"].toBool();
				li.localId = "lib-" + li.slug;
				const QString dir = LibraryDirFor(li.slug);
				QFile vf(dir + "/.coal-version");
				li.downloaded = vf.open(QIODevice::ReadOnly) && vf.readAll().trimmed().toInt() == li.version &&
						QFile::exists(dir + "/theme.json");
				keep << li.localId;
				if (li.entitled && !li.downloaded && !it["download_url"].toString().isEmpty())
					DownloadItem(it);
				items.append(li);
			}
			// Items removed from the account on CoalStudio.gg are removed here too.
			const QDir root(QFileInfo(LibraryDirFor("x")).absolutePath());
			for (const QString &d : root.entryList({"lib-*"}, QDir::Dirs | QDir::NoDotAndDotDot))
				if (!keep.contains(d))
					QDir(root.filePath(d)).removeRecursively();
			libraryItems = items;
			emit libraryChanged();
		});
	});
	if (!libraryTimer.isActive())
		libraryTimer.start();
}

static bool ExtractZip(const QString &zip, const QString &dest)
{
	QDir().mkpath(dest);
	// Windows 10+ ships bsdtar as tar.exe, which reads .zip and refuses "../" paths.
	for (const auto &cmd : QList<QPair<QString, QStringList>>{
		     {"tar", {"-xf", zip, "-C", dest}},
		     {"bsdtar", {"-xf", zip, "-C", dest}},
		     {"unzip", {"-q", "-o", zip, "-d", dest}}}) {
		QProcess p;
		p.start(cmd.first, cmd.second);
		if (p.waitForFinished(120000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0)
			return true;
	}
	return false;
}

// Make sure nothing in the package escaped the folder or is a link.
static bool PackageIsSafe(const QString &dir)
{
	const QString root = QFileInfo(dir).canonicalFilePath();
	QDirIterator it(dir, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
			QDirIterator::Subdirectories);
	while (it.hasNext()) {
		it.next();
		const QFileInfo fi = it.fileInfo();
		if (fi.isSymLink() || !fi.canonicalFilePath().startsWith(root + "/"))
			return false;
		const QString ext = fi.suffix().toLower();
		if (fi.isFile() && (ext == "exe" || ext == "dll" || ext == "bat" || ext == "cmd" || ext == "ps1" ||
				    ext == "vbs" || ext == "scr" || ext == "msi" || ext == "lnk"))
			return false; // themes are pictures, sounds and web pages only
	}
	return true;
}

void CoalAccount::DownloadItem(const QJsonObject &item)
{
	const QString slug = item["slug"].toString();
	const QString url = item["download_url"].toString();
	if (downloading.contains(slug) || QUrl(url).host() != QUrl(apiBase()).host())
		return;
	downloading << slug;
	QNetworkReply *r = Request("GET", url);
	connect(r, &QNetworkReply::finished, this, [this, r, item, slug]() {
		r->deleteLater();
		downloading.removeAll(slug);
		if (r->error() != QNetworkReply::NoError)
			return;
		const QByteArray zip = r->readAll();
		const QString want = item["package_sha256"].toString();
		const QString got = QCryptographicHash::hash(zip, QCryptographicHash::Sha256).toHex();
		if (!want.isEmpty() && want != got) {
			blog(LOG_WARNING, "[Coal] Library item %s failed its checksum, not installed", slug.toUtf8().constData());
			return;
		}
		const QString finalDir = LibraryDirFor(slug);
		const QString tmpDir = finalDir + ".tmp";
		const QString zipPath = finalDir + ".zip";
		QDir(tmpDir).removeRecursively();
		QFile f(zipPath);
		if (!f.open(QIODevice::WriteOnly) || f.write(zip) != zip.size())
			return;
		f.close();
		const bool ok = ExtractZip(zipPath, tmpDir);
		QFile::remove(zipPath);
		// Packages may have theme.json at the top or inside one folder.
		QString themeRoot = tmpDir;
		if (ok && !QFile::exists(tmpDir + "/theme.json")) {
			const QStringList sub = QDir(tmpDir).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
			if (sub.size() == 1 && QFile::exists(tmpDir + "/" + sub[0] + "/theme.json"))
				themeRoot = tmpDir + "/" + sub[0];
		}
		if (!ok || !QFile::exists(themeRoot + "/theme.json") || !PackageIsSafe(tmpDir)) {
			QDir(tmpDir).removeRecursively();
			blog(LOG_WARNING, "[Coal] Library item %s is not a valid theme package", slug.toUtf8().constData());
			return;
		}
		QDir(finalDir).removeRecursively();
		QDir().rename(themeRoot, finalDir);
		QDir(tmpDir).removeRecursively();
		QFile vf(finalDir + "/.coal-version");
		if (vf.open(QIODevice::WriteOnly))
			vf.write(QByteArray::number(item["version"].toInt()));
		for (auto &li : libraryItems)
			if (li.slug == slug)
				li.downloaded = true;
		blog(LOG_INFO, "[Coal] Downloaded theme '%s' from your CoalStudio.gg library", item["name"].toString().toUtf8().constData());
		emit libraryChanged();
	});
}

/* ---- Alert Settings from CoalStudio.gg: custom GIFs, sounds, text per alert ---- */
static QString OverlaysRoot()
{
	char path[512];
	if (GetAppConfigPath(path, sizeof(path), "coal/overlays") <= 0)
		return QString();
	return QDir::cleanPath(QString::fromUtf8(path));
}

void CoalAccount::SyncAlerts()
{
	if (!signedIn())
		return;
	QNetworkReply *r = Request("GET", "/api/alerts");
	connect(r, &QNetworkReply::finished, this, [this, r]() {
		r->deleteLater();
		const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
		if (r->error() != QNetworkReply::NoError || !o.contains("settings"))
			return;
		const QString stamp = o["stamp"].toString();
		if (stamp == alertsStamp)
			return;
		const QString root = OverlaysRoot();
		if (root.isEmpty())
			return;
		QDir().mkpath(root + "/_media");
		QDir().mkpath(root + "/_common");

		// Download any media the alerts use that we don't have yet (checked against its sha256),
		// then write _common/alert-config.js once every download has finished.
		static const QRegularExpression safeExt("^(gif|png|jpg|webp|mp3|ogg|wav)$");
		const QJsonArray media = o["media"].toArray();
		auto remaining = std::make_shared<int>(0);
		auto filesPtr = std::make_shared<QHash<int, QString>>();
		QVector<QJsonObject> need;
		for (const QJsonValue &mv : media) {
			const QJsonObject m = mv.toObject();
			const QString ext = m["ext"].toString();
			const int id = m["id"].toInt();
			if (!id || !safeExt.match(ext).hasMatch())
				continue;
			const QString name = QString("%1-%2.%3").arg(id).arg(m["sha256"].toString().left(12), ext);
			(*filesPtr)[id] = "../_media/" + name;
			if (!QFile::exists(root + "/_media/" + name))
				need.append(m);
		}
		*remaining = need.size();
		auto done = [this, o, root, stamp, filesPtr]() {
			QJsonObject out;
			const QJsonObject settings = o["settings"].toObject();
			for (auto it = settings.begin(); it != settings.end(); ++it) {
				const QJsonObject s = it.value().toObject();
				QJsonObject c;
				c["enabled"] = s["enabled"].toBool(true);
				c["themeBox"] = s["themeBox"].toBool(true);
				c["mute"] = s["mute"].toBool(false);
				c["volume"] = s["volume"].toInt(80);
				c["duration"] = s["duration"].toInt(5);
				if (s.contains("message"))
					c["message"] = s["message"].toString();
				// The look from CoalStudio.gg > Alerts (layout, sizes, animation, colors, minimum amount).
				for (const char *k : {"layout", "imageSize", "textDelay", "animIn", "animOut", "fontSize", "textColor", "hlColor", "minAmount"})
					if (s.contains(QLatin1String(k)))
						c[QLatin1String(k)] = s[QLatin1String(k)];
				const int img = s["image_id"].toInt(), snd = s["sound_id"].toInt();
				if (img && QFile::exists(root + "/_common/" + filesPtr->value(img)))
					c["image"] = filesPtr->value(img);
				if (snd && QFile::exists(root + "/_common/" + filesPtr->value(snd)))
					c["sound"] = filesPtr->value(snd);
				out[it.key()] = c;
			}
			QFile f(root + "/_common/alert-config.js");
			if (f.open(QIODevice::WriteOnly)) {
				f.write("window.COAL_ALERTS = ");
				f.write(QJsonDocument(out).toJson(QJsonDocument::Compact));
				f.write(";\n");
			}
			alertsStamp = stamp;
			CoalReloadAlertOverlays();
			blog(LOG_INFO, "[Coal] Alert settings updated from CoalStudio.gg");
		};
		if (need.isEmpty()) {
			done();
			return;
		}
		for (const QJsonObject &m : need) {
			const QString url = m["download_url"].toString();
			if (QUrl(url).host() != QUrl(apiBase()).host()) { // only our server, with our token
				if (--*remaining == 0)
					done();
				continue;
			}
			QNetworkReply *dr = Request("GET", url);
			connect(dr, &QNetworkReply::finished, this, [dr, m, root, remaining, done]() {
				dr->deleteLater();
				const QByteArray data = dr->readAll();
				if (dr->error() == QNetworkReply::NoError &&
				    QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() == m["sha256"].toString()) {
					QFile f(root + "/_media/" +
						QString("%1-%2.%3").arg(m["id"].toInt()).arg(m["sha256"].toString().left(12), m["ext"].toString()));
					if (f.open(QIODevice::WriteOnly))
						f.write(data);
				}
				if (--*remaining == 0)
					done();
			});
		}
	});
}

/* ---- Live: tip alerts + stream report ------------------------------------ */
void CoalAccount::OnStreamStarted()
{
	streamStartedAt = QDateTime::currentSecsSinceEpoch();
	clipsThisStream = 0;
	streamClientId = QUuid::createUuid().toString(QUuid::WithoutBraces);
	if (signedIn())
		tipsTimer.start();
}

void CoalAccount::OnStreamStopped()
{
	tipsTimer.stop();
	if (!signedIn() || !streamStartedAt)
		return;
	const qint64 end = QDateTime::currentSecsSinceEpoch();
	if (end - streamStartedAt < 60) {
		streamStartedAt = 0;
		return; // ignore test starts
	}
	QJsonObject b{{"client_id", streamClientId},
		      {"platforms", chosenPlatform().isEmpty() ? QStringLiteral("unknown") : chosenPlatform()},
		      {"started_at", (double)streamStartedAt},
		      {"ended_at", (double)end},
		      {"clips_saved", clipsThisStream}};
	// Viewers, chat and the recap come separately from Coal Hub; CoalStudio.gg joins them by start time.
	streamStartedAt = 0;
	QNetworkReply *r = Request("POST", "/api/streams", QJsonDocument(b).toJson());
	connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
}

void CoalAccount::PollTips()
{
	QNetworkReply *r = Request("GET", "/api/tips/new");
	connect(r, &QNetworkReply::finished, this, [r]() {
		r->deleteLater();
		for (const QJsonValue &v : QJsonDocument::fromJson(r->readAll()).object()["tips"].toArray()) {
			const QJsonObject t = v.toObject();
			QUrlQuery q;
			q.addQueryItem("type", "tip");
			q.addQueryItem("user", t["from_name"].toString().left(25));
			const double amount = t["amount_cents"].toDouble() / 100.0;
			const QString cur = t["currency"].toString().toUpper();
			q.addQueryItem("amount", cur == "USD" ? QString("$%1").arg(amount, 0, 'f', 2)
							      : QString("%1 %2").arg(amount, 0, 'f', 2).arg(cur));
			if (!t["message"].toString().isEmpty())
				q.addQueryItem("message", t["message"].toString().left(255));
			CoalSendAlert(q.toString(QUrl::FullyEncoded));
			// Coal: the tip also goes in Heat, the activity feed
			CoalHubEmit(QStringLiteral("CoalTip"), QJsonObject{{"user", q.queryItemValue("user", QUrl::FullyDecoded)},
									    {"amount", q.queryItemValue("amount", QUrl::FullyDecoded)},
									    {"message", t["message"].toString().left(200)}});
		}
	});
}

/* ---- Login screen --------------------------------------------------------- */
void CoalAccount::FetchJson(const QString &path, std::function<void(const QJsonObject &)> cb)
{
	if (closing || token.isEmpty()) {
		cb(QJsonObject());
		return;
	}
	QNetworkReply *r = Request("GET", path);
	connect(r, &QNetworkReply::finished, this, [this, r, cb]() {
		r->deleteLater();
		if (closing)
			return;
		const QJsonObject o = r->error() == QNetworkReply::NoError ? QJsonDocument::fromJson(r->readAll()).object()
									     : QJsonObject();
		cb(o);
	});
}

void CoalAccount::FetchBytes(const QString &path, std::function<void(int, const QByteArray &)> cb,
			     std::function<void(qint64, qint64)> progress)
{
	if (closing || token.isEmpty()) {
		cb(401, QByteArray());
		return;
	}
	QNetworkReply *r = Request("GET", path);
	if (progress)
		connect(r, &QNetworkReply::downloadProgress, this, [progress](qint64 got, qint64 total) { progress(got, total); });
	connect(r, &QNetworkReply::finished, this, [this, r, cb]() {
		r->deleteLater();
		if (closing)
			return;
		const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		cb(status, r->error() == QNetworkReply::NoError ? r->readAll() : QByteArray());
	});
}

void CoalAccount::PostBytes(const QString &path, const QByteArray &body, const QString &contentType,
			    std::function<void(int, const QJsonObject &)> cb)
{
	if (closing || token.isEmpty()) {
		cb(401, QJsonObject());
		return;
	}
	QNetworkRequest req(QUrl(apiBase() + path));
	req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
	req.setTransferTimeout(60000);
	req.setRawHeader("Authorization", "Bearer " + token.toUtf8()); // our own server only (apiBase)
	QNetworkReply *r = net->post(req, body);
	connect(r, &QNetworkReply::finished, this, [this, r, cb]() {
		r->deleteLater();
		if (closing)
			return;
		cb(r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), QJsonDocument::fromJson(r->readAll()).object());
	});
}

void CoalAccount::PostJson(const QString &path, const QJsonObject &body, std::function<void(int, const QJsonObject &)> cb)
{
	if (closing || token.isEmpty()) {
		cb(401, QJsonObject());
		return;
	}
	QNetworkReply *r = Request("POST", path, QJsonDocument(body).toJson(QJsonDocument::Compact));
	connect(r, &QNetworkReply::finished, this, [this, r, cb]() {
		r->deleteLater();
		if (closing)
			return;
		const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		cb(status, QJsonDocument::fromJson(r->readAll()).object());
	});
}

void CoalAccount::Shutdown()
{
	closing = true;
	devicePoll.stop();
	libraryTimer.stop();
	meTimer.stop();
	tipsTimer.stop();
	// Abort anything still in flight so no reply handler runs against a closing OBS.
	for (QNetworkReply *r : net->findChildren<QNetworkReply *>()) {
		r->disconnect(); // drop the reply handlers first, so aborting doesn't run them
		r->abort();
		r->deleteLater();
	}
	disconnect(this, nullptr, nullptr, nullptr);
}

bool CoalAccount::EnsureSignedIn(QWidget *parent)
{
	if (signedIn()) {
		Refresh();
		SyncLibrary(true);
		SyncAlerts();
		return true;
	}

	QDialog dlg(parent);
	dlg.setObjectName(QStringLiteral("coalLoginDialog"));
	dlg.setWindowTitle(QStringLiteral("Log in to Coal"));
	dlg.setModal(true);
	dlg.setMinimumWidth(520);
	auto *root = new QVBoxLayout(&dlg);
	root->setContentsMargins(40, 36, 40, 32);
	root->setSpacing(14);

	auto *logo = new QLabel(&dlg);
	QPixmap pm(QStringLiteral(":/res/images/coal/brand.png"));
	logo->setPixmap(pm.scaledToHeight(72, Qt::SmoothTransformation));
	logo->setAlignment(Qt::AlignCenter);
	root->addWidget(logo);

	auto *title = new QLabel(QStringLiteral("LOG IN TO COAL"), &dlg);
	title->setObjectName(QStringLiteral("coalLoginTitle"));
	title->setAlignment(Qt::AlignCenter);
	root->addWidget(title);

	auto *body = new QLabel(QStringLiteral("Sign in with the same Twitch or YouTube account you use on CoalStudio.gg. Your browser "
					       "opens; if you're already signed in there it's one click. Coal remembers you after this."),
				&dlg);
	body->setWordWrap(true);
	body->setAlignment(Qt::AlignCenter);
	body->setObjectName(QStringLiteral("coalCardBody"));
	root->addWidget(body);

	auto *code = new QLabel(&dlg);
	code->setObjectName(QStringLiteral("coalLoginCode"));
	code->setAlignment(Qt::AlignCenter);
	code->setTextInteractionFlags(Qt::TextSelectableByMouse);
	code->hide();
	root->addWidget(code);

	auto *status = new QLabel(&dlg);
	status->setObjectName(QStringLiteral("coalCardCredit"));
	status->setAlignment(Qt::AlignCenter);
	status->setWordWrap(true);
	root->addWidget(status);

	// Two sign-in buttons in one row. setLogin() shows/hides/enables both.
	auto *loginRow = new QHBoxLayout();
	loginRow->setSpacing(12);
	auto *twitchBtn = new QPushButton(QStringLiteral("Log in with Twitch"), &dlg);
	twitchBtn->setObjectName(QStringLiteral("coalLoginTwitch"));
	auto *youtubeBtn = new QPushButton(QStringLiteral("Log in with YouTube"), &dlg);
	youtubeBtn->setObjectName(QStringLiteral("coalLoginYouTube"));
	for (QPushButton *b : {twitchBtn, youtubeBtn}) {
		b->setMinimumHeight(48);
		b->setCursor(Qt::PointingHandCursor);
		loginRow->addWidget(b, 1);
	}
	twitchBtn->setDefault(true);
	auto setLogin = [twitchBtn, youtubeBtn](bool visible, bool enabled) {
		for (QPushButton *b : {twitchBtn, youtubeBtn}) {
			b->setVisible(visible);
			b->setEnabled(enabled);
		}
	};
	root->addLayout(loginRow);
	root->addSpacing(6);

	auto *row = new QHBoxLayout();
	auto *reopen = new QPushButton(QStringLiteral("Open browser again"), &dlg);
	reopen->hide();
	auto *signup = new QPushButton(QStringLiteral("New? Sign up free"), &dlg);
	auto *quit = new QPushButton(QStringLiteral("Quit"), &dlg);
	row->addWidget(reopen);
	row->addWidget(signup);
	row->addStretch(1);
	row->addWidget(quit);
	root->addLayout(row);

	QString lastUrl;
	auto startVia = [&](const QString &via) {
		setLogin(true, false);
		status->setText(QStringLiteral("Opening your browser…"));
		StartDeviceLogin(via);
	};
	connect(twitchBtn, &QPushButton::clicked, &dlg, [&]() { startVia(QStringLiteral("twitch")); });
	connect(youtubeBtn, &QPushButton::clicked, &dlg, [&]() { startVia(QStringLiteral("youtube")); });
	connect(signup, &QPushButton::clicked, &dlg, [&]() { QDesktopServices::openUrl(QUrl(apiBase() + "/login")); });
	connect(reopen, &QPushButton::clicked, &dlg, [&]() {
		if (!lastUrl.isEmpty())
			QDesktopServices::openUrl(QUrl(lastUrl));
	});
	connect(quit, &QPushButton::clicked, &dlg, &QDialog::reject);
	QMetaObject::Connection c1 = connect(this, &CoalAccount::deviceCodeReady, &dlg, [&](const QString &uc, const QString &url) {
		lastUrl = url;
		code->setText(uc);
		code->show();
		setLogin(false, false);
		reopen->show();
		status->setText(QStringLiteral("Approve in your browser. Check the code there matches this one.\nWaiting…"));
	});
	QMetaObject::Connection c2 = connect(this, &CoalAccount::loginFinished, &dlg, [&](bool ok, const QString &err) {
		if (ok) {
			dlg.accept();
			return;
		}
		code->hide();
		setLogin(true, true);
		status->setText(err);
	});

	dlg.adjustSize();
	const bool accepted = dlg.exec() == QDialog::Accepted;
	disconnect(c1);
	disconnect(c2);
	if (!accepted)
		CancelDeviceLogin();
	return accepted;
}
