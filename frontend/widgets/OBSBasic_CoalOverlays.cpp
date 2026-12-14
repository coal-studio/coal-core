/******************************************************************************
    Coal: overlay pages in your scenes (the engine side)

    What a theme is, how it becomes scenes, the Overlays page, widgets' settings and
    Generated Themes all live in Coal Hub (server/hub/services/overlays.mjs), outside this
    open-source app. What stays here is plumbing the Hub and the rest of Coal use:

      - Coal's overlay folders: the pages shipped in data/overlays are copied to
        %APPDATA%\coal\overlays, and browser sources show them as file:// URLs.
      - Sending an event to Coal pages (alerts, widgets, AI pieces) through their URL hash,
        and reloading them (coal.pages).
      - Theme stingers during scene switches, App Store widgets in Sources > +, and the
        Dashboard's widget buttons.

    Licensed GPL-2.0-or-later, like the rest of Coal.
******************************************************************************/

#include "OBSBasic.hpp"

#include <OBSApp.hpp>
#include <utility/platform.hpp>
#include <utility/CoalApps.hpp>
#include <graphics/matrix4.h>

#include <obs-frontend-api.h>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QUrl>
#include <QVBoxLayout>

void CoalHubEmit(const QString &event, const QJsonObject &data);

namespace {

QString DataOverlaysDir()
{
	std::string path;
	if (!GetDataFilePath("overlays", path))
		return QString();
	// On Windows the data path is relative to the exe ("../../data/..."); make it absolute so
	// copying keeps file paths relative to this folder.
	return QDir::cleanPath(QFileInfo(QString::fromStdString(path)).absoluteFilePath());
}

QString UserOverlaysDir()
{
	char path[512];
	if (GetAppConfigPath(path, sizeof(path), "coal/overlays") <= 0)
		return QString();
	return QDir::cleanPath(QString::fromUtf8(path));
}

bool CopyDir(const QString &srcIn, const QString &dst)
{
	// Absolute paths only: with a relative source, relativeFilePath() returned the whole "../../data/..."
	// path and the files landed outside dst.
	const QString src = QFileInfo(srcIn).absoluteFilePath();
	QDir srcDir(src);
	if (srcIn.isEmpty() || !srcDir.exists())
		return false;
	QDir().mkpath(dst);
	bool ok = true;
	QDirIterator it(src, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
	while (it.hasNext()) {
		const QString file = QFileInfo(it.next()).absoluteFilePath();
		const QString rel = srcDir.relativeFilePath(file);
		if (rel.startsWith("..") || QDir::isAbsolutePath(rel))
			return false;
		const QString target = dst + "/" + rel;
		QDir().mkpath(QFileInfo(target).absolutePath());
		QFile::remove(target);
		if (!QFile::copy(file, target)) {
			blog(LOG_WARNING, "[Coal] Couldn't copy overlay file %s", rel.toUtf8().constData());
			ok = false; // keep going: one locked file shouldn't leave the rest missing
		}
	}
	return ok;
}

QString FileUrl(const QString &userRoot, const QString &fileWithQuery, const QString &extraQuery = QString())
{
	const int q = fileWithQuery.indexOf('?');
	const QString path = q < 0 ? fileWithQuery : fileWithQuery.left(q);
	QString query = q < 0 ? QString() : fileWithQuery.mid(q + 1);
	if (!extraQuery.isEmpty())
		query = query.isEmpty() ? extraQuery : query + "&" + extraQuery;
	QString url = QUrl::fromLocalFile(userRoot + "/" + path).toString();
	if (!query.isEmpty())
		url += "?" + query;
	return url;
}

/* The page a Coal browser source shows. Alert overlays set to "theme alerts" get own=0, so they ignore
   the custom GIFs/sounds from CoalStudio.gg and use the theme's own look and sound. */
QString SourceFile(obs_data_t *s)
{
	QString file = QString::fromUtf8(obs_data_get_string(s, "coal_file"));
	if (strcmp(obs_data_get_string(s, "coal_role"), "alerts") == 0 &&
	    strcmp(obs_data_get_string(s, "coal_alert_mode"), "theme") == 0)
		file += file.contains('?') ? "&own=0" : "?own=0";
	return file;
}

bool HasSourceType(const char *id)
{
	return obs_source_get_display_name(id) != nullptr;
}

QString UniqueSourceName(const QString &base)
{
	QString name = base;
	for (int i = 2;; i++) {
		OBSSourceAutoRelease existing = obs_get_source_by_name(name.toUtf8().constData());
		if (!existing)
			return name;
		name = QString("%1 %2").arg(base).arg(i);
	}
}

OBSSourceAutoRelease CreateSource(const char *id, const QString &name, obs_data_t *settings)
{
	return obs_source_create(id, UniqueSourceName(name).toUtf8().constData(), settings, nullptr);
}

} // namespace
QString CoalPickCamera(obs_property_t *p);
void CoalWebcamDefaults(obs_data_t *s);
namespace {

OBSSourceAutoRelease GetOrCreateWebcam()
{
	if (OBSSourceAutoRelease existing = obs_get_source_by_name("Webcam"))
		return existing;

	struct Kind {
		const char *id;
		const char *deviceKey;
	};
	for (const Kind &k : {Kind{"dshow_input", "video_device_id"}, Kind{"av_capture_input_v2", "device"},
			      Kind{"v4l2_input", "device_id"}}) {
		if (!HasSourceType(k.id))
			continue;
		// Create the source first: capture plugins list devices from a live source
		OBSSourceAutoRelease src = CreateSource(k.id, QStringLiteral("Webcam"), nullptr);
		if (!src)
			continue;
		obs_properties_t *props = obs_source_properties(src);
		obs_property_t *p = props ? obs_properties_get(props, k.deviceKey) : nullptr;
		// Best real webcam, never a capture card (Elgato HD60...) or a virtual camera.
		const QString device = CoalPickCamera(p);
		obs_properties_destroy(props);
		if (device.isEmpty() && strcmp(k.id, "dshow_input") != 0) {
			obs_source_remove(src); // nothing plugged in; Windows keeps the source to set up later
			continue;
		}
		if (!device.isEmpty()) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, k.deviceKey, device.toUtf8().constData());
			if (strcmp(k.id, "dshow_input") == 0)
				CoalWebcamDefaults(s);
			obs_source_update(src, s);
		}
		return src;
	}
	return nullptr; // no camera support here: the Hub puts a picture in its place
}

} // namespace

QString CoalOverlaysUserDir()
{
	return UserOverlaysDir();
}

QString CoalOverlaysDataDir()
{
	return DataOverlaysDir();
}

/* The "Webcam" source: the existing one, or a new one with the best real camera. Empty name if this
   build has no camera source. */
QString CoalEnsureWebcam()
{
	OBSSourceAutoRelease src = GetOrCreateWebcam();
	return src ? QString::fromUtf8(obs_source_get_name(src)) : QString();
}

/* file:// URL of a page in Coal's overlay folder (copied there from the app's data on first use).
   Used by the chat panel for the combined chat page. */
QString CoalOverlayPageUrl(const QString &fileWithQuery)
{
	static bool copied = false;
	const QString userRoot = UserOverlaysDir();
	const QString plain = fileWithQuery.section('?', 0, 0);
	if (!copied || !QFile::exists(userRoot + "/" + plain)) {
		CopyDir(DataOverlaysDir(), userRoot);
		copied = true;
	}
	return FileUrl(userRoot, fileWithQuery);
}

/* Sends an event to every Coal browser source with one of the given roles ("alerts", "widget"). */
int CoalSendToRoles(const QStringList &roles, const QString &eventQuery)
{
	struct Ctx {
		QString root, hash;
		QStringList roles;
		int sent = 0;
	} ctx{UserOverlaysDir(), QString("%1&ts=%2").arg(eventQuery).arg(QDateTime::currentMSecsSinceEpoch()), roles};
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			auto *c = static_cast<Ctx *>(param);
			if (strcmp(obs_source_get_unversioned_id(src), "browser_source") != 0)
				return true;
			OBSDataAutoRelease s = obs_source_get_settings(src);
			if (!c->roles.contains(QString::fromUtf8(obs_data_get_string(s, "coal_role"))))
				return true;
			OBSDataAutoRelease upd = obs_data_create();
			const QString url = FileUrl(c->root, SourceFile(s)) + "#" +
					    c->hash;
			obs_data_set_string(upd, "url", url.toUtf8().constData());
			obs_source_update(src, upd);
			c->sent++;
			return true;
		},
		&ctx);
	return ctx.sent;
}

// Used by CoalAccount (real tip alerts) and the Hub (test alerts). Alerts also reach widgets and AI pieces,
// so the subathon timer and goals react to the same events.
int CoalSendAlert(const QString &eventQuery)
{
	return CoalSendToRoles({"alerts", "widget", "ai"}, eventQuery);
}

int CoalSendToAiOverlays(const QString &eventQuery)
{
	return CoalSendToRoles({"ai"}, eventQuery);
}

/* coal.pages: reload or message Coal's pages. Any of:
     roles  ["alerts", ...]   only pages with one of these roles (default: every Coal page)
     prefix "_widgets/x/"     only pages whose file starts with this
     setFile "..."            point them at this file instead (a widget's new settings)
     query  "v=123"           add to the URL query (reload with new settings.js)
     hash   "type=cmd&..."    send an event through the URL hash
   Returns how many pages it reached. */
int CoalUpdatePages(const QJsonObject &d)
{
	CopyDir(DataOverlaysDir(), UserOverlaysDir()); // older installs get the newest pages
	struct Ctx {
		QStringList roles;
		QString prefix, setFile, query, hash, root;
		int n = 0;
	} ctx;
	for (const QJsonValue &r : d["roles"].toArray())
		ctx.roles << r.toString();
	ctx.prefix = d["prefix"].toString();
	ctx.setFile = d["setFile"].toString();
	ctx.query = d["query"].toString();
	ctx.hash = d["hash"].toString();
	ctx.root = UserOverlaysDir();
	if (!ctx.hash.isEmpty())
		ctx.hash += QString("&ts=%1").arg(QDateTime::currentMSecsSinceEpoch());
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			auto *c = static_cast<Ctx *>(param);
			if (strcmp(obs_source_get_unversioned_id(src), "browser_source") != 0)
				return true;
			OBSDataAutoRelease s = obs_source_get_settings(src);
			const QString file = QString::fromUtf8(obs_data_get_string(s, "coal_file"));
			if (file.isEmpty() || (!c->prefix.isEmpty() && !file.startsWith(c->prefix)))
				return true;
			if (!c->roles.isEmpty() && !c->roles.contains(QString::fromUtf8(obs_data_get_string(s, "coal_role"))))
				return true;
			OBSDataAutoRelease upd = obs_data_create();
			if (!c->setFile.isEmpty()) {
				obs_data_set_string(upd, "coal_file", c->setFile.toUtf8().constData());
				obs_data_set_string(s, "coal_file", c->setFile.toUtf8().constData());
			}
			QString url = FileUrl(c->root, SourceFile(s), c->query);
			if (!c->hash.isEmpty())
				url += "#" + c->hash;
			obs_data_set_string(upd, "url", url.toUtf8().constData());
			obs_source_update(src, upd);
			c->n++;
			return true;
		},
		&ctx);
	return ctx.n;
}

/* Removes every scene, group and overlay page a theme created (shared webcam/game capture stay).
   Used when a premium theme is no longer included in the user's plan. Returns how many were removed. */
int CoalRemoveThemeSources(const QString &themeId)
{
	struct Ctx {
		QByteArray id;
		std::vector<OBSSource> found;
	} ctx{themeId.toUtf8(), {}};
	auto collect = [](void *param, obs_source_t *src) {
		auto *c = static_cast<Ctx *>(param);
		OBSDataAutoRelease ps = obs_source_get_private_settings(src);
		if (c->id == obs_data_get_string(ps, "coal_theme"))
			c->found.emplace_back(src);
		return true;
	};
	obs_enum_scenes(collect, &ctx);
	obs_enum_sources(collect, &ctx);
	if (ctx.found.empty())
		return 0;

	// Don't leave the program on a scene that's about to disappear.
	OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
	bool currentGoing = false;
	for (auto &s : ctx.found)
		currentGoing |= s.Get() == cur.Get();
	if (currentGoing) {
		struct Pick {
			std::vector<OBSSource> *going;
			OBSSource keep;
		} pick{&ctx.found, nullptr};
		obs_enum_scenes(
			[](void *param, obs_source_t *src) {
				auto *p = static_cast<Pick *>(param);
				if (obs_source_is_group(src))
					return true;
				for (auto &g : *p->going)
					if (g.Get() == src)
						return true;
				p->keep = src;
				return false;
			},
			&pick);
		if (pick.keep)
			obs_frontend_set_current_scene(pick.keep);
	}
	for (auto &s : ctx.found)
		obs_source_remove(s);
	return int(ctx.found.size());
}

/* Reloads every alerts overlay so it picks up a new _common/alert-config.js (custom GIFs/sounds from CoalStudio.gg). */
void CoalReloadAlertOverlays()
{
	CoalUpdatePages(QJsonObject{{"roles", QJsonArray{"alerts"}}, {"query", QString("v=%1").arg(QDateTime::currentMSecsSinceEpoch())}});
}

/* The Overlays page is a Coal Hub page; as its own window it opens the Overlays tab. */
void OBSBasic::CoalShowOverlayLibrary(QWidget *embedIn)
{
	if (embedIn)
		CoalEmbedHubPage(embedIn, QStringLiteral("overlays"));
	else
		CoalShowPage(QStringLiteral("overlays"));
}

/* Starter scenes from the Molten theme, built by Coal Hub. done() gets a short line for the UI. */
void CoalHubAsk(const QString &svc, const QString &method, const QJsonObject &data, std::function<void(bool, const QJsonObject &, const QString &)> done);
void OBSBasic::CoalQuickSetup(std::function<void(const QString &)> done)
{
	QPointer<OBSBasic> self = this;
	CoalHubAsk(QStringLiteral("overlays"), QStringLiteral("quickSetup"), {}, [self, done](bool ok, const QJsonObject &d, const QString &err) {
		if (!self)
			return;
		if (ok)
			return done(d["result"].toString());
		done(err == "not_signed_in" ? QStringLiteral("Log in to Coal first, then press it again: Coal builds your scenes from your account.")
					    : QStringLiteral("Coal couldn't build your scenes right now (%1). Try again in a moment.").arg(err));
	});
}

/* Theme stingers: a scene switch between two scenes that both show the same "ai-stinger" source plays it,
   then cuts at the covered moment (500 ms). */
static bool SceneHasSource(obs_source_t *sceneSrc, obs_source_t *needle)
{
	obs_scene_t *scene = obs_scene_from_source(sceneSrc);
	return scene && obs_scene_find_source_recursive(scene, obs_source_get_name(needle)) != nullptr;
}

OBSSource CoalFindStinger(obs_source_t *fromScene, obs_source_t *toScene)
{
	if (!fromScene || !toScene || fromScene == toScene)
		return nullptr;
	struct Ctx {
		obs_source_t *from, *to;
		OBSSource found;
	} ctx{fromScene, toScene, nullptr};
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			auto *c = static_cast<Ctx *>(param);
			if (strcmp(obs_source_get_unversioned_id(src), "browser_source") != 0)
				return true;
			OBSDataAutoRelease s = obs_source_get_settings(src);
			if (strcmp(obs_data_get_string(s, "coal_role"), "ai-stinger") != 0)
				return true;
			if (SceneHasSource(c->from, src) && SceneHasSource(c->to, src)) {
				c->found = src;
				return false;
			}
			return true;
		},
		&ctx);
	return ctx.found;
}

void CoalPlayStinger(obs_source_t *stinger)
{
	OBSDataAutoRelease s = obs_source_get_settings(stinger);
	OBSDataAutoRelease upd = obs_data_create();
	const QString url = FileUrl(UserOverlaysDir(), SourceFile(s)) + QString("#type=stinger&ts=%1").arg(QDateTime::currentMSecsSinceEpoch());
	obs_data_set_string(upd, "url", url.toUtf8().constData());
	obs_source_update(stinger, upd);
}

void OBSBasic::CoalRefreshGeneratedThemes()
{
	CoalHubEmit(QStringLiteral("CoalOverlaysChanged"), QJsonObject{{"what", "generated"}});
}

/* Widget settings live in the user config as JSON, one section per widget. */
static QJsonObject LoadWidgetConfig(const QString &id)
{
	const char *v = config_get_string(App()->GetUserConfig(), "CoalWidgets", id.toUtf8().constData());
	return v ? QJsonDocument::fromJson(QByteArray(v)).object() : QJsonObject();
}

static QString WidgetFile(const QString &folder, const QJsonObject &manifest, const QJsonObject &cfg)
{
	const QByteArray b64 = QJsonDocument(cfg).toJson(QJsonDocument::Compact)
				       .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
	return QString("_widgets/%1/%2?cfg=%3").arg(folder, manifest["entry"].toString("widget.html"), QString::fromLatin1(b64));
}

/* ---- Sources > + : App Store apps that put something on screen ----------------------------------
   An app whose overlays live in _widgets/<folder>/widget.json ("app": "<slug>") shows up in the Add
   Source list while it's installed and switched on. Picking it asks which of its overlays to add. */

static QList<QJsonObject> AppWidgets(const QString &slug)
{
	QList<QJsonObject> out;
	const QString root = DataOverlaysDir() + "/_widgets";
	for (const QString &folder : QDir(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
		QFile f(root + "/" + folder + "/widget.json");
		if (!f.open(QIODevice::ReadOnly))
			continue;
		QJsonObject m = QJsonDocument::fromJson(f.readAll()).object();
		if (m["app"].toString() != slug)
			continue;
		m["_folder"] = folder;
		out << m;
	}
	return out;
}

QList<QPair<QString, QString>> CoalSourceApps()
{
	QList<QPair<QString, QString>> out;
	for (const CoalAppInfo &a : CoalApps::Get()->apps()) {
		if (a.installed && a.enabled && !AppWidgets(a.slug).isEmpty())
			out << qMakePair(a.slug, a.name);
	}
	return out;
}

static bool AddWidgetToScene(const QJsonObject &manifest)
{
	const QString folder = manifest["_folder"].toString();
	const QString id = manifest["id"].toString(folder);
	// Saved settings win; anything not saved yet uses the widget's defaults.
	QJsonObject cfg;
	const QJsonArray fields = manifest["fields"].toArray();
	for (const QJsonValue &fv : fields) {
		const QJsonObject f = fv.toObject();
		if (f.contains("default"))
			cfg[f["key"].toString()] = f["default"];
	}
	const QJsonObject saved = LoadWidgetConfig(id);
	for (auto it = saved.begin(); it != saved.end(); ++it)
		cfg[it.key()] = it.value();

	CopyDir(DataOverlaysDir(), UserOverlaysDir());
	const QString file = WidgetFile(folder, manifest, cfg);
	const QJsonArray size = manifest["size"].toArray();
	const int w = size.size() == 2 ? size[0].toInt() : 800, h = size.size() == 2 ? size[1].toInt() : 300;
	OBSDataAutoRelease bs = obs_data_create();
	obs_data_set_string(bs, "url", FileUrl(UserOverlaysDir(), file).toUtf8().constData());
	obs_data_set_int(bs, "width", w);
	obs_data_set_int(bs, "height", h);
	obs_data_set_int(bs, "fps", 30);
	obs_data_set_string(bs, "coal_file", file.toUtf8().constData());
	obs_data_set_string(bs, "coal_role", "widget");
	OBSSourceAutoRelease src = CreateSource("browser_source", UniqueSourceName(manifest["name"].toString(folder)), bs);
	OBSSourceAutoRelease sceneSrc = obs_frontend_get_current_scene();
	obs_scene_t *scene = obs_scene_from_source(sceneSrc);
	if (!scene || !src)
		return false;
	obs_sceneitem_t *item = obs_scene_add(scene, src);
	obs_video_info ovi;
	if (item && obs_get_video_info(&ovi)) {
		vec2 pos{float(int(ovi.base_width) - w) / 2.f, float(int(ovi.base_height) - h) / 2.f};
		obs_sceneitem_set_pos(item, &pos);
		obs_scene_enum_items(
			scene,
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				obs_sceneitem_select(it, it == static_cast<obs_sceneitem_t *>(p));
				return true;
			},
			item);
	}
	return true;
}

/* Shows "What do you want to add?" for one app. Returns true once something was added. */
bool CoalAddAppSource(QWidget *parent, const QString &slug)
{
	const CoalAppInfo *app = CoalApps::Get()->find(slug);
	const QList<QJsonObject> widgets = AppWidgets(slug);
	if (!app || widgets.isEmpty())
		return false;
	if (!HasSourceType("browser_source")) {
		QMessageBox::information(parent, app->name, QStringLiteral("This needs Coal's built-in browser (included in the Windows build)."));
		return false;
	}

	QDialog dlg(parent);
	dlg.setWindowTitle(QString("Add %1").arg(app->name));
	dlg.setMinimumWidth(460);
	auto *v = new QVBoxLayout(&dlg);
	v->setSpacing(10);
	auto *title = new QLabel(QStringLiteral("WHAT DO YOU WANT TO ADD?"), &dlg);
	title->setObjectName(QStringLiteral("coalFieldLabel"));
	v->addWidget(title);

	QJsonObject picked;
	for (const QJsonObject &m : widgets) {
		auto *b = new QPushButton(&dlg);
		b->setObjectName(QStringLiteral("coalCard"));
		b->setCursor(Qt::PointingHandCursor);
		b->setMinimumHeight(64);
		auto *bl = new QVBoxLayout(b);
		bl->setContentsMargins(14, 8, 14, 8);
		bl->setSpacing(2);
		auto *nm = new QLabel(QString("<b>%1</b>").arg(m["name"].toString().toHtmlEscaped()), b);
		auto *ds = new QLabel(m["description"].toString(), b);
		ds->setWordWrap(true);
		ds->setStyleSheet(QStringLiteral("color:#9A948E;"));
		for (QLabel *l : {nm, ds}) {
			l->setAttribute(Qt::WA_TransparentForMouseEvents);
			bl->addWidget(l);
		}
		b->setMinimumHeight(bl->sizeHint().height());
		QObject::connect(b, &QPushButton::clicked, &dlg, [&dlg, &picked, m]() {
			picked = m;
			dlg.accept();
		});
		v->addWidget(b);
	}
	auto *note = new QLabel(QStringLiteral("Change its text, time and colors any time in Overlays > Widgets."), &dlg);
	note->setStyleSheet(QStringLiteral("color:#8A847E;"));
	v->addWidget(note);
	auto *cancel = new QPushButton(QStringLiteral("Cancel"), &dlg);
	QObject::connect(cancel, &QPushButton::clicked, &dlg, &QDialog::reject);
	auto *row = new QHBoxLayout();
	row->addStretch(1);
	row->addWidget(cancel);
	v->addLayout(row);

	if (dlg.exec() != QDialog::Accepted || picked.isEmpty())
		return false;
	if (!AddWidgetToScene(picked)) {
		QMessageBox::information(parent, app->name, QStringLiteral("Pick a scene first, then add it again."));
		return false;
	}
	return true;
}

/* ---- Helpers for the Dashboard page ------------------------------------------------------------- */

/* The widget.json of a placed Coal widget (empty if the source isn't one). */
QJsonObject CoalWidgetManifestFor(obs_source_t *src)
{
	if (!src || strcmp(obs_source_get_unversioned_id(src), "browser_source") != 0)
		return {};
	OBSDataAutoRelease s = obs_source_get_settings(src);
	const QString file = QString::fromUtf8(obs_data_get_string(s, "coal_file"));
	if (!file.startsWith("_widgets/"))
		return {};
	const QString folder = file.section('/', 1, 1);
	QFile f(DataOverlaysDir() + "/_widgets/" + folder + "/widget.json");
	if (!f.open(QIODevice::ReadOnly))
		return {};
	return QJsonDocument::fromJson(f.readAll()).object();
}

/* Sends a command (e.g. "type=cmd&cmd=add&value=1") to one placed Coal page. */
bool CoalSendToSource(obs_source_t *src, const QString &eventQuery)
{
	if (!src || strcmp(obs_source_get_unversioned_id(src), "browser_source") != 0)
		return false;
	OBSDataAutoRelease s = obs_source_get_settings(src);
	if (!*obs_data_get_string(s, "coal_role"))
		return false;
	OBSDataAutoRelease upd = obs_data_create();
	const QString url = FileUrl(UserOverlaysDir(), SourceFile(s)) + "#" +
			    QString("%1&ts=%2").arg(eventQuery).arg(QDateTime::currentMSecsSinceEpoch());
	obs_data_set_string(upd, "url", url.toUtf8().constData());
	obs_source_update(src, upd);
	return true;
}
