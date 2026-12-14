/* Coal Hub kit: generic pieces of the app that Coal Hub's features build on.
 *
 * Coal's own features (Overlays, Captions, HUD, the importer, Coaly...) live in Coal Hub, outside this
 * open-source app. Most of what they do goes through obs-websocket's requests. These coal.* requests
 * cover what obs-websocket can't do; none of them know what a theme, a caption or a HUD is:
 *
 *   coal.paths          Coal's overlay folders (user and shipped), the canvas size, which sources exist
 *   coal.config         read or write one value in Coal's settings (user config)
 *   coal.tag            a private tag on a scene or source (kept in its private settings)
 *   coal.place          put a scene item in a box on the canvas (bounds, crop, alignment)
 *   coal.group          group scene items, optionally with an image mask
 *   coal.webcam         the "Webcam" source, made with the best real camera if there isn't one
 *   coal.copyCollection a copy of the current scene collection
 *   coal.snapPage       load a web page off-screen for a moment and save a picture of it
 *   coal.library        themes on the account and where they are on this PC (synced by the app)
 *   coal.pages          reload or message Coal's own pages in browser sources
 *   coal.overlayUrl     file:// URL of a page in Coal's overlay folder
 *   coal.hotkeyRegister a hotkey in Settings > Hotkeys; pressing it sends "CoalHotkey" to the Hub
 *   coal.closePage      close a Hub page shown in its own window
 */

#include "OBSBasic.hpp"
#include <OBSApp.hpp>
#include <utility/CoalAccount.hpp>
#include <models/SceneCollection.hpp>
#include <obs-frontend-api.h>
#include <graphics/matrix4.h>
#include <util/config-file.h>

#include <algorithm>
#include <cstring>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTimer>
#include <QVBoxLayout>

void CoalHubEmit(const QString &event, const QJsonObject &data);
QString CoalOverlaysUserDir();
QString CoalOverlaysDataDir();
QString CoalEnsureWebcam();
QString CoalOverlayPageUrl(const QString &fileWithQuery);
int CoalUpdatePages(const QJsonObject &d);

namespace {

using Reply = std::function<void(bool, const QJsonObject &)>;

QString U(const char *s)
{
	return QString::fromUtf8(s ? s : "");
}

OBSSourceAutoRelease ByName(const QJsonValue &v)
{
	return obs_get_source_by_name(v.toString().toUtf8().constData());
}

obs_sceneitem_t *ItemIn(const QJsonObject &d, OBSSourceAutoRelease &keep)
{
	keep = ByName(d["scene"]);
	obs_scene_t *scene = keep ? obs_scene_from_source(keep) : nullptr;
	if (!scene)
		scene = keep ? obs_group_from_source(keep) : nullptr;
	return scene ? obs_scene_find_sceneitem_by_id(scene, (int64_t)d["id"].toDouble()) : nullptr;
}

uint32_t Align(const QString &a)
{
	if (a == "topleft")
		return OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	return OBS_ALIGN_CENTER;
}

QImage RenderThumb(obs_source_t *src, uint32_t outW)
{
	const uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	if (!w || !h)
		return {};
	const uint32_t sw = outW, sh = std::max<uint32_t>(2, uint32_t(double(h) * outW / w));
	QImage img;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *ss = gs_stagesurface_create(sw, sh, GS_RGBA);
	if (tr && ss && gs_texrender_begin(tr, sw, sh)) {
		vec4 clear;
		vec4_set(&clear, 0.06f, 0.05f, 0.05f, 1.0f);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, float(w), 0.0f, float(h), -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(src);
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(ss, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t line = 0;
		if (gs_stagesurface_map(ss, &data, &line)) {
			img = QImage(int(sw), int(sh), QImage::Format_RGBA8888);
			for (uint32_t y = 0; y < sh; y++)
				memcpy(img.scanLine(int(y)), data + y * line, sw * 4);
			gs_stagesurface_unmap(ss);
		}
	}
	if (ss)
		gs_stagesurface_destroy(ss);
	if (tr)
		gs_texrender_destroy(tr);
	obs_leave_graphics();
	return img.convertToFormat(QImage::Format_RGB32);
}



/* Hotkeys registered for the Hub: name -> id, bindings kept in the user config (section CoalHubHotkeys). */
QHash<QString, obs_hotkey_id> &HubHotkeys()
{
	static QHash<QString, obs_hotkey_id> h;
	return h;
}

void OnHubHotkey(void *, obs_hotkey_id id, obs_hotkey_t *, bool pressed)
{
	if (!pressed)
		return;
	QMetaObject::invokeMethod(
		qApp,
		[id]() {
			const QString name = HubHotkeys().key(id);
			if (!name.isEmpty())
				CoalHubEmit(QStringLiteral("CoalHotkey"), QJsonObject{{"name", name}});
		},
		Qt::QueuedConnection);
}

void SaveHubHotkey(const QString &name, obs_hotkey_id id)
{
	OBSDataArrayAutoRelease arr = obs_hotkey_save(id);
	OBSDataAutoRelease d = obs_data_create();
	obs_data_set_array(d, "bindings", arr);
	config_set_string(App()->GetUserConfig(), "CoalHubHotkeys", name.toUtf8().constData(), obs_data_get_json(d));
	config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
}

QHash<QString, QPointer<QDialog>> &HubWindows()
{
	static QHash<QString, QPointer<QDialog>> w;
	return w;
}

} // namespace

/* Keeps a copy of the current scenes as a new scene collection (switch back any time from the
   Scene Collection menu), named "<baseName> (<date>)". Returns its name, or empty if it couldn't be made. */
QString OBSBasic::CoalBackupScenes(const QString &baseName)
{
	std::string copyName;
	try {
		SceneCollection &current = GetCurrentSceneCollection();
		Save(current);
		const QString base = QStringLiteral("%1 (%2)").arg(baseName.left(80), QDateTime::currentDateTime().toString(QStringLiteral("MMM d h.mm AP")));
		QString name = base;
		for (int n = 2; GetSceneCollectionByName(name.toStdString()); n++)
			name = QStringLiteral("%1 %2").arg(base).arg(n);
		OBSDataAutoRelease data = obs_data_create_from_json_file_safe(current.getFilePathString().c_str(), "bak");
		if (!data)
			return QString();
		copyName = name.toStdString();
		SceneCollection &copy = CreateSceneCollection(copyName);
		obs_data_set_string(data, "name", copyName.c_str());
		if (!obs_data_save_json_pretty_safe(data, copy.getFilePathString().c_str(), "tmp", "bak")) {
			collections.erase(copyName);
			return QString();
		}
		RefreshSceneCollections();
		blog(LOG_INFO, "[Coal] Saved the current scenes as scene collection '%s'", copyName.c_str());
		return name;
	} catch (const std::exception &e) {
		blog(LOG_WARNING, "[Coal] Couldn't save a copy of the scenes: %s", e.what());
		if (!copyName.empty())
			collections.erase(copyName);
		return QString();
	}
}


/* A Coal Hub page in its own window (the importer). */
void OBSBasic::CoalOpenHubWindow(const QString &name, const QString &title, const QSize &size)
{
	if (QDialog *open = HubWindows().value(name)) {
		open->raise();
		open->activateWindow();
		return;
	}
	auto *dlg = new QDialog(this);
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	dlg->setWindowTitle(title);
	dlg->resize(size);
	dlg->setStyleSheet(QStringLiteral("QDialog { background: #16120F; }"));
	auto *l = new QVBoxLayout(dlg);
	l->setContentsMargins(0, 0, 0, 0);
	HubWindows().insert(name, dlg);
	CoalEmbedHubPage(dlg, name);
	dlg->show();
}

bool OBSBasic::CoalHubKit(const QString &req, const QJsonObject &d, Reply reply)
{
	auto fail = [&](const QString &why) {
		reply(false, QJsonObject{{"error", why}});
		return true;
	};
	auto done = [&](const QJsonObject &o = {}) {
		reply(true, o);
		return true;
	};

	if (req == "coal.paths") {
		obs_video_info ovi = {};
		obs_get_video_info(&ovi);
		return done(QJsonObject{{"overlays", CoalOverlaysUserDir()},
					{"overlaysData", CoalOverlaysDataDir()},
					{"canvas", QJsonObject{{"w", int(ovi.base_width)}, {"h", int(ovi.base_height)}}},
					{"browser", obs_source_get_display_name("browser_source") != nullptr},
					{"gameCapture", obs_source_get_display_name("game_capture") != nullptr}});
	}
	if (req == "coal.config") {
		// Only Coal's own sections: the Hub never reads OBS's settings this way.
		const QByteArray section = d["section"].toString().toUtf8(), key = d["key"].toString().toUtf8();
		if (!section.startsWith("Coal") || key.isEmpty())
			return fail("not a Coal setting");
		config_t *c = App()->GetUserConfig();
		if (d.contains("value")) {
			config_set_string(c, section.constData(), key.constData(), d["value"].toString().toUtf8().constData());
			config_save_safe(c, "tmp", nullptr);
		}
		return done(QJsonObject{{"value", U(config_get_string(c, section.constData(), key.constData()))}});
	}
	if (req == "coal.tag") {
		OBSSourceAutoRelease src = ByName(d["name"]);
		const QByteArray key = d["key"].toString().toUtf8();
		if (!src || !key.startsWith("coal_"))
			return fail("no such source");
		OBSDataAutoRelease ps = obs_source_get_private_settings(src);
		obs_data_set_string(ps, key.constData(), d["value"].toString().toUtf8().constData());
		return done();
	}
	if (req == "coal.place") {
		OBSSourceAutoRelease keep;
		obs_sceneitem_t *item = ItemIn(d, keep);
		const QJsonArray r = d["rect"].toArray();
		if (!item || r.size() != 4)
			return fail("no such item");
		const QString mode = d["mode"].toString("stretch");
		vec2 pos{float(r[0].toDouble()), float(r[1].toDouble())};
		vec2 bounds{float(r[2].toDouble()), float(r[3].toDouble())};
		obs_sceneitem_defer_update_begin(item);
		if (d.contains("align"))
			obs_sceneitem_set_alignment(item, Align(d["align"].toString()));
		obs_sceneitem_set_pos(item, &pos);
		obs_sceneitem_set_bounds_type(item, mode == "outer" ? OBS_BOUNDS_SCALE_OUTER : mode == "inner" ? OBS_BOUNDS_SCALE_INNER : OBS_BOUNDS_STRETCH);
		obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
		obs_sceneitem_set_bounds(item, &bounds);
		if (d["crop"].toBool())
			obs_sceneitem_set_bounds_crop(item, true);
		obs_sceneitem_defer_update_end(item);
		return done();
	}
	if (req == "coal.group") {
		OBSSourceAutoRelease sceneSrc = ByName(d["scene"]);
		obs_scene_t *scene = sceneSrc ? obs_scene_from_source(sceneSrc) : nullptr;
		const QString name = d["name"].toString();
		if (!scene || name.isEmpty())
			return fail("no such scene");
		if (OBSSourceAutoRelease taken = obs_get_source_by_name(name.toUtf8().constData()))
			return fail("that name is taken");
		obs_sceneitem_t *group = obs_scene_add_group2(scene, name.toUtf8().constData(), true);
		if (!group)
			return fail("couldn't make the group");
		for (const QJsonValue &v : d["ids"].toArray())
			if (obs_sceneitem_t *it = obs_scene_find_sceneitem_by_id(scene, (int64_t)v.toDouble()))
				obs_sceneitem_group_add_item(group, it);
		const QString mask = d["mask"].toString();
		if (!mask.isEmpty()) {
			OBSDataAutoRelease ms = obs_data_create();
			obs_data_set_string(ms, "type", "mask_alpha_filter.effect");
			obs_data_set_string(ms, "image_path", mask.toUtf8().constData());
			OBSSourceAutoRelease f = obs_source_create_private("mask_filter_v2", "Round mask", ms);
			obs_source_filter_add(obs_sceneitem_get_source(group), f);
		}
		return done(QJsonObject{{"name", name}, {"sceneItemId", (double)obs_sceneitem_get_id(group)}});
	}
	if (req == "coal.webcam")
		return done(QJsonObject{{"name", CoalEnsureWebcam()}});
	if (req == "coal.copyCollection") {
		const QString name = CoalBackupScenes(d["name"].toString(QStringLiteral("My scenes")));
		return name.isEmpty() ? fail("couldn't copy the scenes") : done(QJsonObject{{"name", name}});
	}
	if (req == "coal.snapPage") {
		// Off-screen, private: never in a scene. Answers once the picture is saved.
		const QString file = d["file"].toString();
		if (!obs_source_get_display_name("browser_source") || file.isEmpty() || !file.endsWith(".png", Qt::CaseInsensitive))
			return fail("can't take pictures of pages here");
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "url", d["url"].toString().toUtf8().constData());
		obs_data_set_int(s, "width", d["width"].toInt(1920));
		obs_data_set_int(s, "height", d["height"].toInt(1080));
		obs_data_set_int(s, "fps", 30);
		obs_data_set_string(s, "css", "");
		OBSSourceAutoRelease src = obs_source_create_private("browser_source", "Coal page picture", s);
		if (!src)
			return fail("couldn't load the page");
		obs_source_inc_showing(src);
		OBSSource keep = src.Get();
		const int outW = std::clamp(d["outWidth"].toInt(960), 64, 1920);
		QTimer::singleShot(std::clamp(d["waitMs"].toInt(4500), 200, 15000), this, [keep, file, outW, reply]() {
			const QImage img = RenderThumb(keep, uint32_t(outW));
			obs_source_dec_showing(keep);
			const bool ok = !img.isNull() && QDir().mkpath(QFileInfo(file).absolutePath()) && img.save(file);
			reply(ok, ok ? QJsonObject{{"file", file}} : QJsonObject{{"error", "couldn't save the picture"}});
		});
		return true;
	}
	if (req == "coal.library") {
		CoalAccount *a = CoalAccount::Get();
		if (d["sync"].toBool())
			a->SyncLibrary(true);
		QJsonArray items;
		for (const CoalLibraryItem &it : a->library())
			items.append(QJsonObject{{"slug", it.slug},       {"name", it.name},         {"creator", it.creator},       {"tier", it.tier},
						 {"source", it.source},   {"version", it.version},   {"entitled", it.entitled},     {"private", it.isPrivate},
						 {"downloaded", it.downloaded}, {"localId", it.localId}, {"dir", CoalAccount::LibraryDirFor(it.slug)}});
		return done(QJsonObject{{"items", items}, {"signedIn", a->signedIn()}});
	}
	if (req == "coal.pages")
		return done(QJsonObject{{"count", CoalUpdatePages(d)}});
	if (req == "coal.overlayUrl")
		return done(QJsonObject{{"url", CoalOverlayPageUrl(d["file"].toString())}});
	if (req == "coal.hotkeyRegister") {
		const QString name = d["name"].toString();
		if (!name.startsWith("Coal"))
			return fail("hotkey names start with Coal");
		if (d["remove"].toBool()) {
			if (HubHotkeys().contains(name)) {
				const obs_hotkey_id id = HubHotkeys().take(name);
				SaveHubHotkey(name, id);
				obs_hotkey_unregister(id);
			}
			return done();
		}
		if (HubHotkeys().contains(name))
			return done();
		const obs_hotkey_id id = obs_hotkey_register_frontend(name.toUtf8().constData(), d["label"].toString(name).toUtf8().constData(), OnHubHotkey, nullptr);
		HubHotkeys().insert(name, id);
		const char *json = config_get_string(App()->GetUserConfig(), "CoalHubHotkeys", name.toUtf8().constData());
		OBSDataAutoRelease saved = json && *json ? obs_data_create_from_json(json) : nullptr;
		OBSDataArrayAutoRelease arr = saved ? obs_data_get_array(saved, "bindings") : nullptr;
		if (arr) {
			obs_hotkey_load(id, arr);
		} else if (const QString key = d["key"].toString().toUpper(); key.size() == 1 && key[0] >= 'A' && key[0] <= 'Z') {
			obs_key_combination_t combo{};
			combo.modifiers = (d["ctrl"].toBool() ? INTERACT_CONTROL_KEY : 0) | (d["shift"].toBool() ? INTERACT_SHIFT_KEY : 0) |
					  (d["alt"].toBool() ? INTERACT_ALT_KEY : 0);
			combo.key = obs_key_from_name(QStringLiteral("OBS_KEY_%1").arg(key).toUtf8().constData());
			obs_hotkey_load_bindings(id, &combo, 1);
		}
		return done();
	}
	if (req == "coal.closePage") {
		if (QDialog *w = HubWindows().value(d["name"].toString()))
			w->close();
		return done();
	}
	return false;
}

/* Saves the Hub's hotkey bindings when Coal closes. */
void CoalSaveHubHotkeys()
{
	for (auto it = HubHotkeys().begin(); it != HubHotkeys().end(); ++it)
		SaveHubHotkey(it.key(), it.value());
}
