/* Coal: My Clips (the Clips tab in Coal's left navigation).
 *
 * Clips stay on this PC. AI Clips saves its batches in Videos\Coal AI Clips (one folder per stream,
 * with picks.json describing every clip), and Clip It saves "Coal Clip ..." files in the recording
 * folder. This page lists both. Right-click a clip > Export to CoalStudio.gg uploads that one clip,
 * with the 30 s buffer AI Clips kept around it, so it can be trimmed and made into a short on the
 * website (My Exports). Only exported clips use space on the website.
 */

#include "OBSBasic.hpp"
#include <utility/CoalAccount.hpp>

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

namespace {

enum Role { DirRole = Qt::UserRole + 1, IndexRole, FileRole, KindRole, MetaRole };

QString AiClipsRoot()
{
	return QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + QStringLiteral("/Coal AI Clips");
}

QString Mmss(double s)
{
	const int t = qMax(0, int(s + 0.5));
	return QStringLiteral("%1:%2").arg(t / 60).arg(t % 60, 2, 10, QLatin1Char('0'));
}

QIcon Placeholder(const QString &label)
{
	QPixmap pm(480, 270);
	pm.fill(QColor("#221D19"));
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor("#FF6A1A"));
	QPolygonF tri;
	tri << QPointF(220, 105) << QPointF(220, 165) << QPointF(270, 135);
	p.drawPolygon(tri);
	p.setPen(QColor("#9A918A"));
	QFont f = p.font();
	f.setPixelSize(22);
	p.setFont(f);
	p.drawText(QRect(0, 190, 480, 40), Qt::AlignCenter, label);
	return QIcon(pm);
}

QJsonObject ReadJson(const QString &file)
{
	QFile f(file);
	if (!f.open(QIODevice::ReadOnly))
		return {};
	return QJsonDocument::fromJson(f.readAll()).object();
}

// Which clips of a batch were exported already (kept next to the batch, never sent anywhere).
QJsonObject ReadExported(const QString &dir)
{
	return ReadJson(dir + "/.coal/exported.json");
}

void MarkExported(const QString &dir, int index, const QString &id)
{
	QDir().mkpath(dir + "/.coal");
	QJsonObject o = ReadExported(dir);
	o[QString::number(index)] = QJsonObject{{"id", id}, {"at", QDateTime::currentMSecsSinceEpoch()}};
	QFile f(dir + "/.coal/exported.json");
	if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
		f.write(QJsonDocument(o).toJson());
}

class MyClipsPage : public QWidget {
public:
	MyClipsPage(QWidget *parent, OBSBasic *main, std::function<void()> findClips)
		: QWidget(parent),
		  main(main),
		  findClips(std::move(findClips))
	{
		setObjectName(QStringLiteral("coalMyClips"));
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(QStringLiteral(
			"#coalMyClips { background: #16120F; }"
			"#coalMyClips QLabel#title { color: #EDE6DE; font-size: 30px; font-weight: 800; }"
			"#coalMyClips QLabel#sub { color: #9A918A; font-size: 14px; }"
			"#coalMyClips QLabel#status { color: #FFB27A; font-size: 14px; }"
			"#coalMyClips QLabel#sec { color: #EDE6DE; font-size: 18px; font-weight: 700; margin-top: 6px; }"
			"#coalMyClips QLabel#empty { color: #9A918A; font-size: 15px; }"
			"#coalMyClips QListWidget { background: transparent; border: none; color: #EDE6DE; font-size: 13px; outline: 0; }"
			"#coalMyClips QListWidget::item { background: #1F1A16; border: 1px solid #2E2925; border-radius: 10px; padding: 6px; margin: 4px; }"
			"#coalMyClips QListWidget::item:hover { border-color: #FF6A1A; }"
			"#coalMyClips QListWidget::item:selected { background: #2A1708; border-color: #FF6A1A; color: #EDE6DE; }"
			"#coalMyClips QPushButton { background: #2A2420; color: #EDE6DE; border: 1px solid #3A332D; border-radius: 8px; padding: 8px 14px; font-weight: 700; }"
			"#coalMyClips QPushButton:hover { border-color: #FF6A1A; }"
			"#coalMyClips QPushButton#primary { background: #FF6A1A; color: #160B04; border: none; }"));

		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(28, 22, 28, 16);
		root->setSpacing(8);

		auto *top = new QHBoxLayout();
		auto *titles = new QVBoxLayout();
		auto *title = new QLabel(QStringLiteral("My Clips"), this);
		title->setObjectName(QStringLiteral("title"));
		auto *sub = new QLabel(QStringLiteral("Your clips are saved on this PC. Right-click one and pick <b>Export to CoalStudio.gg</b> "
						      "to trim it and make it into a short on the website."),
				       this);
		sub->setObjectName(QStringLiteral("sub"));
		sub->setWordWrap(true);
		titles->addWidget(title);
		titles->addWidget(sub);
		top->addLayout(titles, 1);
		auto *find = new QPushButton(QStringLiteral("Find clips with AI"), this);
		find->setObjectName(QStringLiteral("primary"));
		find->setCursor(Qt::PointingHandCursor);
		connect(find, &QPushButton::clicked, this, [this]() {
			if (this->findClips)
				this->findClips();
		});
		auto *exports = new QPushButton(QStringLiteral("My Exports"), this);
		exports->setToolTip(QStringLiteral("Open the clips you exported on CoalStudio.gg"));
		exports->setCursor(Qt::PointingHandCursor);
		connect(exports, &QPushButton::clicked, this, []() { OpenSite("/dashboard/exports"); });
		auto *folder = new QPushButton(QStringLiteral("Open folder"), this);
		folder->setCursor(Qt::PointingHandCursor);
		connect(folder, &QPushButton::clicked, this, []() {
			QDir().mkpath(AiClipsRoot());
			QDesktopServices::openUrl(QUrl::fromLocalFile(AiClipsRoot()));
		});
		auto *refresh = new QPushButton(QStringLiteral("Refresh"), this);
		refresh->setCursor(Qt::PointingHandCursor);
		connect(refresh, &QPushButton::clicked, this, [this]() { Reload(); });
		for (auto *b : {find, exports, folder, refresh})
			top->addWidget(b, 0, Qt::AlignTop);
		root->addLayout(top);

		status = new QLabel(this);
		status->setObjectName(QStringLiteral("status"));
		status->setWordWrap(true);
		status->hide();
		root->addWidget(status);

		list = new QListWidget(this);
		list->setViewMode(QListView::IconMode);
		list->setResizeMode(QListView::Adjust);
		list->setMovement(QListView::Static);
		list->setIconSize(QSize(256, 144));
		list->setGridSize(QSize(284, 228));
		list->setWordWrap(true);
		list->setSpacing(4);
		list->setUniformItemSizes(true);
		list->setContextMenuPolicy(Qt::CustomContextMenu);
		root->addWidget(list, 1);

		empty = new QLabel(QStringLiteral("No clips yet.\nPress <b>Find clips with AI</b> to let Coal pick the best moments from a stream, "
						  "or press <b>Clip It</b> while you're live."),
				   this);
		empty->setTextFormat(Qt::RichText);
		empty->setText(QStringLiteral("No clips yet.<br>Press <b>Find clips with AI</b> to let Coal pick the best moments from a stream, "
					      "or press <b>Clip It</b> while you're live."));
		empty->setObjectName(QStringLiteral("empty"));
		empty->setAlignment(Qt::AlignCenter);
		empty->setWordWrap(true);
		root->addWidget(empty, 1);

		connect(list, &QListWidget::itemDoubleClicked, this,
			[](QListWidgetItem *it) { QDesktopServices::openUrl(QUrl::fromLocalFile(it->data(FileRole).toString())); });
		connect(list, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
			QListWidgetItem *it = list->itemAt(pos);
			if (it)
				Menu(it, list->viewport()->mapToGlobal(pos));
		});
		net = new QNetworkAccessManager(this);
		Reload();
	}

	void Reload()
	{
		if (busy)
			return;
		list->clear();
		// AI Clips batches, newest first.
		QDir root(AiClipsRoot());
		QFileInfoList dirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
		for (const QFileInfo &d : dirs) {
			const QString dir = d.absoluteFilePath();
			const QJsonObject picks = ReadJson(dir + "/picks.json");
			const QJsonArray chosen = picks["chosen"].toArray();
			if (chosen.isEmpty())
				continue;
			const QJsonObject exported = ReadExported(dir);
			for (int i = 0; i < chosen.size(); i++) {
				const QJsonObject c = chosen[i].toObject();
				// Finished shorts from older versions are clips too; prefer the plain clip if there is one.
				const QString file = dir + "/" + c["previewFile"].toString(c["file"].toString());
				if (!QFileInfo::exists(file))
					continue;
				const double len = c["end"].toDouble() - c["start"].toDouble();
				const bool done = exported.contains(QString::number(i + 1));
				auto *it = new QListWidgetItem(list);
				it->setText(QStringLiteral("%1%2\n%3 · %4")
						    .arg(done ? QStringLiteral("✓ ") : QString(), c["title"].toString(QStringLiteral("Clip")),
							 Mmss(len), d.fileName()));
				it->setToolTip(done ? QStringLiteral("Exported to CoalStudio.gg. Double-click to play, right-click for more.")
						    : QStringLiteral("Double-click to play. Right-click to export it to CoalStudio.gg."));
				const QString thumb = dir + "/" + c["thumb"].toString();
				QPixmap pm;
				if (!c["thumb"].toString().isEmpty() && pm.load(thumb))
					it->setIcon(QIcon(pm.scaled(256, 144, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)));
				else
					it->setIcon(Placeholder(Mmss(len)));
				it->setData(DirRole, dir);
				it->setData(IndexRole, i + 1);
				it->setData(FileRole, file);
				it->setData(KindRole, QStringLiteral("ai"));
			}
		}
		// Clip It saves (replay buffer), newest first.
		const char *out = main->GetCurrentOutputPath();
		if (out && *out) {
			QDir rec(QString::fromUtf8(out));
			const QFileInfoList files = rec.entryInfoList({"Coal Clip*.mp4", "Coal Clip*.mkv", "Coal Clip*.mov", "Coal Clip*.flv"},
								      QDir::Files, QDir::Time);
			for (const QFileInfo &f : files) {
				auto *it = new QListWidgetItem(list);
				it->setText(QStringLiteral("Clip It\n%1").arg(f.lastModified().toString(QStringLiteral("MMM d, h:mm AP"))));
				it->setToolTip(QStringLiteral("Saved with Clip It. Double-click to play, right-click to export it."));
				it->setIcon(Placeholder(QStringLiteral("Clip It")));
				it->setData(FileRole, f.absoluteFilePath());
				it->setData(KindRole, QStringLiteral("clipit"));
			}
		}
		list->setVisible(list->count() > 0);
		empty->setVisible(list->count() == 0);
	}

private:
	OBSBasic *main;
	std::function<void()> findClips;
	QListWidget *list;
	QLabel *status;
	QLabel *empty;
	QNetworkAccessManager *net;
	bool busy = false;

	static void OpenSite(const QString &path)
	{
		CoalAccount *acct = CoalAccount::Get();
		if (!acct->signedIn()) {
			QDesktopServices::openUrl(QUrl(acct->apiBase() + path));
			return;
		}
		// Open the site already signed in as this Coal account (one-time link).
		acct->PostJson("/api/web-session", QJsonObject{{"next", path}}, [path](int code, const QJsonObject &o) {
			QDesktopServices::openUrl(QUrl(code == 200 && o.contains("url") ? o["url"].toString()
										    : CoalAccount::Get()->apiBase() + path));
		});
	}

	void Say(const QString &text)
	{
		status->setText(text);
		status->setVisible(!text.isEmpty());
	}

	void Menu(QListWidgetItem *it, const QPoint &at)
	{
		QMenu m(this);
		const bool ai = it->data(KindRole).toString() == "ai";
		const bool done = ai && ReadExported(it->data(DirRole).toString()).contains(QString::number(it->data(IndexRole).toInt()));
		QAction *exp = m.addAction(done ? QStringLiteral("Export to CoalStudio.gg again") : QStringLiteral("Export to CoalStudio.gg"));
		exp->setEnabled(!busy);
		QAction *play = m.addAction(QStringLiteral("Play"));
		QAction *show = m.addAction(QStringLiteral("Show in folder"));
		m.addSeparator();
		QAction *del = m.addAction(QStringLiteral("Delete from this PC"));
		QAction *picked = m.exec(at);
		const QString file = it->data(FileRole).toString();
		if (picked == exp)
			Export(it);
		else if (picked == play)
			QDesktopServices::openUrl(QUrl::fromLocalFile(file));
		else if (picked == show) {
#ifdef _WIN32
			QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(file)});
#else
			QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(file).absolutePath()));
#endif
		} else if (picked == del) {
			if (QMessageBox::question(this, QStringLiteral("Delete clip"),
						  QStringLiteral("Move \"%1\" to the Recycle Bin?\nAnything you already exported stays on CoalStudio.gg.")
							  .arg(QFileInfo(file).fileName())) != QMessageBox::Yes)
				return;
			if (QFile::moveToTrash(file))
				delete it;
			else
				Say(QStringLiteral("Couldn't delete that clip. Is it open in another program?"));
		}
	}

	void Export(QListWidgetItem *it)
	{
		CoalAccount *acct = CoalAccount::Get();
		if (!acct->EnsureSignedIn(this))
			return;
		const bool ai = it->data(KindRole).toString() == "ai";
		const QString dir = it->data(DirRole).toString();
		const int index = it->data(IndexRole).toInt();
		QString upload = it->data(FileRole).toString();
		QJsonObject meta;
		if (ai) {
			const QJsonObject picks = ReadJson(dir + "/picks.json");
			const QJsonObject c = picks["chosen"].toArray().at(index - 1).toObject();
			const double start = c["start"].toDouble(), end = c["end"].toDouble();
			// The copy with 30 s either side, so the clip can still be stretched on the website.
			const QString buffer = c["bufferFile"].toString();
			if (!buffer.isEmpty() && QFileInfo::exists(dir + "/" + buffer)) {
				upload = dir + "/" + buffer;
				const double from = c["bufStart"].toDouble();
				meta["start"] = start - from;
				meta["end"] = end - from;
			} else {
				meta["start"] = 0;
				meta["end"] = end - start;
			}
			for (const char *k : {"title", "tags", "layout", "webcam", "focus", "hud", "hook", "hashtags"})
				if (c.contains(k))
					meta[k] = c[k];
			meta["score"] = c["final"];
			meta["captions"] = picks["captions"];
			meta["game"] = picks["game"];
			const QJsonObject probe = picks["layoutProbe"].toObject();
			if (QJsonDocument(probe).toJson(QJsonDocument::Compact).size() < 4000)
				meta["layoutProbe"] = probe;
			meta["from"] = QFileInfo(dir).fileName();
		} else {
			meta["title"] = QStringLiteral("Clip It ") + QFileInfo(upload).lastModified().toString(QStringLiteral("MMM d h:mm AP"));
			meta["start"] = 0;
			meta["end"] = 180; // the website trims this to the clip's real length
			meta["from"] = QStringLiteral("Clip It");
		}

		auto *f = new QFile(upload);
		if (!f->open(QIODevice::ReadOnly)) {
			delete f;
			Say(QStringLiteral("Couldn't open that clip file."));
			return;
		}
		QNetworkRequest req(QUrl(acct->apiBase() + "/api/clips/export"));
		req.setHeader(QNetworkRequest::ContentTypeHeader, "video/mp4");
		req.setHeader(QNetworkRequest::ContentLengthHeader, f->size());
		req.setRawHeader("Authorization", "Bearer " + acct->bearerToken().toUtf8());
		req.setRawHeader("X-Coal-Clip", QJsonDocument(meta).toJson(QJsonDocument::Compact).toBase64());
		req.setTransferTimeout(0);
		busy = true;
		const QString name = meta["title"].toString();
		Say(QStringLiteral("Uploading \"%1\"…").arg(name));
		QNetworkReply *r = net->post(req, f);
		f->setParent(r);
		QPointer<QListWidget> listRef(list);
		connect(r, &QNetworkReply::uploadProgress, this, [this, name](qint64 sent, qint64 total) {
			if (total > 0)
				Say(QStringLiteral("Uploading \"%1\"… %2%").arg(name).arg(int(sent * 100 / total)));
		});
		connect(r, &QNetworkReply::finished, this, [this, r, ai, dir, index, name]() {
			r->deleteLater();
			busy = false;
			const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
			if (code == 200 && o["ok"].toBool()) {
				if (ai)
					MarkExported(dir, index, o["id"].toString());
				Reload();
				Say(QStringLiteral("Exported \"%1\". It's in <b>My Exports</b> on CoalStudio.gg: right-click it there and pick "
						   "<b>Make short</b>.")
					    .arg(name.toHtmlEscaped()));
				QMessageBox box(this);
				box.setWindowTitle(QStringLiteral("Exported"));
				box.setText(QStringLiteral("\"%1\" is on CoalStudio.gg now.\nOpen My Exports to trim it and make it into a short?").arg(name));
				QPushButton *open = box.addButton(QStringLiteral("Open My Exports"), QMessageBox::AcceptRole);
				box.addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
				box.exec();
				if (box.clickedButton() == open)
					OpenSite("/dashboard/exports");
			} else if (code == 401) {
				Say(QStringLiteral("Sign in to Coal again, then export the clip."));
			} else {
				Say(o["message"].toString(QStringLiteral("The upload didn't finish. Check your internet and try again.")));
			}
		});
	}
};

} // namespace

QWidget *OBSBasic::CoalCreateMyClipsPage(QWidget *parent, std::function<void()> findClips)
{
	return new MyClipsPage(parent, this, std::move(findClips));
}

void OBSBasic::CoalReloadMyClips(QWidget *page)
{
	if (auto *p = dynamic_cast<MyClipsPage *>(page))
		p->Reload();
}

/* Coal Engine (the Clips tab's local server) is started by Coal Hub: OBSBasic_CoalHub.cpp. */
