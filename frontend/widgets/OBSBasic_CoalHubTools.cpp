/* Coal Hub: small helpers the Hub can ask Coal for, beyond obs-websocket's requests.
 *
 * Coaly (Coal's AI assistant) runs in Coal Hub, outside this open-source app. These are the generic
 * pieces of the app it needs that OBS's WebSocket doesn't offer: draw a source or scene as a picture,
 * how bright a source's picture is, listen to audio levels for a moment, whether game capture is
 * hooked, flip/fit an item, hotkeys, file pickers, opening Coal's own windows, undo snapshots, and
 * Coal's quality presets and split audio tracks. What to check, what to change and what to
 * tell the user is decided in the Hub.
 *
 * Also here: the window Coaly lives in (F1, the mascot, the AI Assistant menu), which shows the
 * Hub's "coaly" page.
 */

#include "OBSBasic.hpp"
#include <utility/CoalAccount.hpp>
#include <utility/CoalApps.hpp>
#include <obs-frontend-api.h>
#include <OBSApp.hpp>
#include <models/SceneCollection.hpp>
#include <util/platform.h>
#include <graphics/matrix4.h>

#include <cmath>
#include <cstring>
#include <algorithm>
#include <memory>
#include <vector>

#include <QEvent>
#include <QBuffer>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

void CoalHubEmit(const QString &event, const QJsonObject &data);
void CoalAppStoreOpen(const QString &slug);
int CoalCameraScore(const QString &deviceName);
void CoalWebcamDefaults(obs_data_t *s);
bool CoalIsCameraSource(obs_source_t *source);     // OBSBasic_ContextToolbar.cpp
obs_source_t *CoalFindEnhance(obs_source_t *source); // (a new reference, or nullptr)
bool CoalEnhanceOn(obs_source_t *source);

namespace {

#ifdef _WIN32
constexpr const char *kOs = "windows";
#else
constexpr const char *kOs = "other";
#endif

QString U(const char *s)
{
	return QString::fromUtf8(s ? s : "");
}

OBSSourceAutoRelease SourceByName(const QJsonValue &v)
{
	return obs_get_source_by_name(v.toString().toUtf8().constData());
}

obs_sceneitem_t *ItemById(const QJsonObject &d)
{
	OBSSourceAutoRelease sc = SourceByName(d["scene"]);
	obs_scene_t *scene = sc ? obs_scene_from_source(sc) : nullptr;
	if (!scene)
		return nullptr;
	return obs_scene_find_sceneitem_by_id(scene, (int64_t)d["id"].toDouble());
}

/* ---- Looking at a source's picture ---- */
QJsonObject LookAt(obs_source_t *src)
{
	QJsonObject out{{"rendered", false}};
	const uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	if (!w || !h)
		return out;
	const uint32_t sw = 64, sh = std::max<uint32_t>(8, uint32_t(64.0 * h / w));
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *ss = gs_stagesurface_create(sw, sh, GS_RGBA);
	if (tr && ss && gs_texrender_begin(tr, sw, sh)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, float(w), 0.0f, float(h), -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		obs_source_video_render(src);
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(ss, gs_texrender_get_texture(tr));
		uint8_t *data = nullptr;
		uint32_t line = 0;
		if (gs_stagesurface_map(ss, &data, &line)) {
			double sum = 0, sum2 = 0, maxv = 0;
			const double n = double(sw) * sh;
			for (uint32_t y = 0; y < sh; y++)
				for (uint32_t x = 0; x < sw; x++) {
					const uint8_t *p = data + y * line + x * 4;
					const double v = 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
					sum += v;
					sum2 += v * v;
					maxv = std::max(maxv, v);
				}
			const double avg = sum / n;
			out = QJsonObject{{"rendered", true}, {"avg", avg}, {"max", maxv}, {"spread", std::sqrt(std::max(0.0, sum2 / n - avg * avg))}};
			gs_stagesurface_unmap(ss);
		}
	}
	if (ss)
		gs_stagesurface_destroy(ss);
	if (tr)
		gs_texrender_destroy(tr);
	obs_leave_graphics();
	return out;
}

/* Renders the source at up to maxW pixels wide, keeping transparency. */
QImage RenderImage(obs_source_t *src, uint32_t maxW)
{
	const uint32_t w = obs_source_get_width(src), h = obs_source_get_height(src);
	if (!w || !h)
		return {};
	const double k = std::min(1.0, double(maxW) / w);
	const uint32_t sw = std::max<uint32_t>(2, uint32_t(w * k)), sh = std::max<uint32_t>(2, uint32_t(h * k));
	QImage img;
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *ss = gs_stagesurface_create(sw, sh, GS_RGBA);
	if (tr && ss && gs_texrender_begin(tr, sw, sh)) {
		vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, float(w), 0.0f, float(h), -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		obs_source_inc_showing(src);
		obs_source_video_render(src);
		obs_source_dec_showing(src);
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
	return img;
}

/* Transparent areas of a picture that don't touch its edge, as fractions 0..1, biggest first. */
QVector<QRectF> FindHoles(const QImage &img)
{
	QVector<QRectF> out;
	if (img.isNull())
		return out;
	const QImage a = img.width() > 480 ? img.scaledToWidth(480, Qt::FastTransformation) : img;
	const int W = a.width(), H = a.height();
	std::vector<uint8_t> clear(size_t(W) * H), seen(size_t(W) * H, 0);
	for (int y = 0; y < H; y++) {
		const uchar *row = a.constScanLine(y);
		for (int x = 0; x < W; x++)
			clear[size_t(y) * W + x] = row[x * 4 + 3] < 40;
	}
	std::vector<int> stack;
	auto flood = [&](int sx, int sy, uint8_t mark, QRect *box) {
		int count = 0;
		stack.clear();
		stack.push_back(sy * W + sx);
		seen[size_t(sy) * W + sx] = mark;
		while (!stack.empty()) {
			const int i = stack.back();
			stack.pop_back();
			const int x = i % W, y = i / W;
			count++;
			if (box)
				*box = box->isNull() ? QRect(x, y, 1, 1) : box->united(QRect(x, y, 1, 1));
			const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
			for (auto &d : nb) {
				const int nx = x + d[0], ny = y + d[1];
				if (nx < 0 || ny < 0 || nx >= W || ny >= H)
					continue;
				const size_t j = size_t(ny) * W + nx;
				if (clear[j] && !seen[j]) {
					seen[j] = mark;
					stack.push_back(int(j));
				}
			}
		}
		return count;
	};
	for (int x = 0; x < W; x++)
		for (int y : {0, H - 1})
			if (clear[size_t(y) * W + x] && !seen[size_t(y) * W + x])
				flood(x, y, 1, nullptr);
	for (int y = 0; y < H; y++)
		for (int x : {0, W - 1})
			if (clear[size_t(y) * W + x] && !seen[size_t(y) * W + x])
				flood(x, y, 1, nullptr);
	const int minArea = std::max(30, W * H / 400);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			if (clear[size_t(y) * W + x] && !seen[size_t(y) * W + x]) {
				QRect box;
				if (flood(x, y, 2, &box) >= minArea)
					out.push_back(QRectF(double(box.x()) / W, double(box.y()) / H, double(box.width()) / W, double(box.height()) / H));
			}
	std::sort(out.begin(), out.end(), [](const QRectF &l, const QRectF &r) { return l.width() * l.height() > r.width() * r.height(); });
	if (out.size() > 6)
		out.resize(6);
	return out;
}

QPointF SourceToCanvas(obs_sceneitem_t *item, double fx, double fy)
{
	obs_source_t *src = obs_sceneitem_get_source(item);
	obs_sceneitem_crop cr;
	obs_sceneitem_get_crop(item, &cr);
	const double px = fx * obs_source_get_width(src) - cr.left, py = fy * obs_source_get_height(src) - cr.top;
	matrix4 m;
	obs_sceneitem_get_draw_transform(item, &m);
	vec3 v, o;
	vec3_set(&v, float(px), float(py), 0.0f);
	vec3_transform(&o, &v, &m);
	return QPointF(o.x, o.y);
}

QRectF ItemBox(obs_sceneitem_t *item)
{
	matrix4 m;
	obs_sceneitem_get_box_transform(item, &m);
	double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
	const float corners[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
	for (auto &c : corners) {
		vec3 v, o;
		vec3_set(&v, c[0], c[1], 0.0f);
		vec3_transform(&o, &v, &m);
		x0 = std::min(x0, double(o.x));
		y0 = std::min(y0, double(o.y));
		x1 = std::max(x1, double(o.x));
		y1 = std::max(y1, double(o.y));
	}
	return QRectF(QPointF(x0, y0), QPointF(x1, y1));
}

QJsonObject Rect(const QRectF &r)
{
	return QJsonObject{{"x", qRound(r.x())}, {"y", qRound(r.y())}, {"w", qRound(r.width())}, {"h", qRound(r.height())}};
}

QJsonArray ItemHoles(obs_sceneitem_t *item)
{
	QJsonArray out;
	obs_source_t *src = obs_sceneitem_get_source(item);
	if (!(obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO))
		return out;
	const QString id = U(obs_source_get_unversioned_id(src));
	if (id != "image_source" && id != "browser_source" && id != "slideshow" && id != "ffmpeg_source")
		return out;
	for (const QRectF &h : FindHoles(RenderImage(src, 960))) {
		const QPointF a = SourceToCanvas(item, h.left(), h.top()), b = SourceToCanvas(item, h.right(), h.bottom());
		out.append(Rect(QRectF(a, b).normalized()));
	}
	return out;
}

void Flip(obs_sceneitem_t *item, bool horizontal)
{
	matrix4 m;
	obs_sceneitem_get_box_transform(item, &m);
	vec3 c0, c1, mid;
	vec3_set(&mid, 0.5f, 0.5f, 0.0f);
	vec3_transform(&c0, &mid, &m);
	vec2 sc;
	obs_sceneitem_get_scale(item, &sc);
	if (horizontal)
		sc.x = -sc.x;
	else
		sc.y = -sc.y;
	obs_sceneitem_set_scale(item, &sc);
	obs_transform_info info;
	obs_sceneitem_get_info2(item, &info);
	if (info.bounds_type != OBS_BOUNDS_NONE) {
		if (horizontal)
			info.bounds.x = -info.bounds.x;
		else
			info.bounds.y = -info.bounds.y;
		info.scale.x = std::fabs(info.scale.x);
		info.scale.y = std::fabs(info.scale.y);
		obs_sceneitem_set_info2(item, &info);
	}
	obs_sceneitem_get_box_transform(item, &m);
	vec3_transform(&c1, &mid, &m);
	vec2 pos;
	obs_sceneitem_get_pos(item, &pos);
	pos.x += c0.x - c1.x;
	pos.y += c0.y - c1.y;
	obs_sceneitem_set_pos(item, &pos);
}

/* "Ctrl+Shift+F9", "F9", "Mouse 4", "Num 1", "M" -> one binding; empty object if not understood. */
QJsonObject ParseKey(const QString &raw)
{
	QStringList parts = raw.split('+', Qt::SkipEmptyParts);
	QJsonObject b;
	QString key;
	for (QString p : parts) {
		p = p.trimmed();
		const QString l = p.toLower();
		if (l == "ctrl" || l == "control")
			b["control"] = true;
		else if (l == "shift")
			b["shift"] = true;
		else if (l == "alt")
			b["alt"] = true;
		else if (l == "win" || l == "cmd" || l == "command")
			b["command"] = true;
		else if (key.isEmpty())
			key = p;
		else
			return QJsonObject();
	}
	key = key.trimmed().toUpper().replace(' ', "");
	if (key.startsWith("MOUSE"))
		key = "MOUSE" + key.mid(5);
	else if (key.startsWith("NUMPAD"))
		key = "NUM" + key.mid(6);
	else if (key == "SPACEBAR")
		key = "SPACE";
	else if (key == "ESC")
		key = "ESCAPE";
	else if (key == "PGUP")
		key = "PAGEUP";
	else if (key == "PGDN")
		key = "PAGEDOWN";
	const QByteArray name = ("OBS_KEY_" + key).toUtf8();
	if (key.isEmpty() || obs_key_from_name(name.constData()) == OBS_KEY_NONE)
		return QJsonObject();
	b["key"] = QString::fromUtf8(name);
	return b;
}

struct HotkeyFind {
	QString name;
	obs_source_t *source;
	std::vector<obs_hotkey_id> ids;
};

/* Device lists from a source type's properties (an existing source of that type, or a short-lived one). */
QJsonArray ListProperty(const char *sourceId, const char *prop)
{
	QJsonArray out;
	OBSSourceAutoRelease temp;
	struct Find {
		const char *id;
		obs_source_t *found;
	} f{sourceId, nullptr};
	obs_enum_sources(
		[](void *p, obs_source_t *s) {
			auto *f = static_cast<Find *>(p);
			if (strcmp(obs_source_get_unversioned_id(s), f->id) == 0 || strcmp(obs_source_get_id(s), f->id) == 0) {
				f->found = s;
				return false;
			}
			return true;
		},
		&f);
	obs_source_t *src = f.found;
	if (!src) {
		temp = obs_source_create_private(sourceId, "coal-hub-probe", nullptr);
		src = temp;
	}
	if (!src)
		return out;
	obs_properties_t *props = obs_source_properties(src);
	if (!props)
		return out;
	if (obs_property_t *p = obs_properties_get(props, prop))
		for (size_t i = 0; i < obs_property_list_item_count(p); i++) {
			QJsonObject o{{"name", U(obs_property_list_item_name(p, i))}};
			if (obs_property_list_format(p) == OBS_COMBO_FORMAT_STRING)
				o["id"] = U(obs_property_list_item_string(p, i));
			out << o;
		}
	obs_properties_destroy(props);
	return out;
}

struct Ear {
	obs_source_t *src;
	float peak = 0.0f;
};
void EarCb(void *p, obs_source_t *, const struct audio_data *a, bool)
{
	auto *e = static_cast<Ear *>(p);
	for (int ch = 0; ch < 2; ch++) {
		if (!a->data[ch])
			continue;
		const float *f = reinterpret_cast<const float *>(a->data[ch]);
		for (uint32_t i = 0; i < a->frames; i++)
			e->peak = std::max(e->peak, std::fabs(f[i]));
	}
}

QList<QByteArray> &Snapshots()
{
	static QList<QByteArray> s;
	return s;
}

} // namespace

/* coal.* helpers for Coal Hub (see the top of the file). reply(ok, data); data["error"] when not ok. */
bool OBSBasic::CoalHubTool(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply)
{
	auto fail = [&](const QString &why) {
		reply(false, QJsonObject{{"error", why}});
		return true;
	};
	auto done = [&](const QJsonObject &o = {}) {
		reply(true, o);
		return true;
	};

	if (req == "coal.save") {
		SaveProject();
		return done();
	}
	if (req == "coal.info") {
		config_t *c = Config();
		QJsonArray platforms;
		for (const CoalStreamTarget &t : CoalAccount::Get()->streamTargets())
			platforms << QJsonObject{{"platform", t.platform}, {"name", t.label}, {"has_key", !t.key.isEmpty()}};
		return done(QJsonObject{{"quality_preset", CoalCurrentQualityPreset().isEmpty() ? QStringLiteral("custom") : CoalCurrentQualityPreset()},
					{"encoder", U(config_get_string(c, "SimpleOutput", "StreamEncoder"))},
					{"bitrate_kbps", int(config_get_uint(c, "SimpleOutput", "VBitrate"))},
					{"fps", U(config_get_string(c, "Video", "FPSCommon"))},
					{"rec_path", U(config_get_string(c, "SimpleOutput", "FilePath"))},
					{"platforms", platforms},
					{"streaming_to", CoalAccount::Get()->effectivePlatform()},
					{"also_streaming_to", QJsonArray::fromStringList(CoalAccount::Get()->alsoStreamTo())},
					{"split_audio_tracks", CoalSplitAudioEnabled()},
					{"plan", CoalAccount::Get()->plan()},
					{"lagged_frames", (double)obs_get_lagged_frames()},
					{"total_frames", (double)obs_get_total_frames()},
					{"cpu_percent", GetCPUUsage()},
					{"platform_os", QString::fromLatin1(kOs)},
					{"version", QStringLiteral(COAL_VERSION)}}); // Coal: Coaly reads the version
	}
	if (req == "coal.devices") {
		// kind: mic | cam | desktop | window (game/window capture) | app_audio
		const QString kind = d["kind"].toString();
#ifdef _WIN32
		if (kind == "mic")
			return done(QJsonObject{{"devices", ListProperty("wasapi_input_capture", "device_id")}});
		if (kind == "desktop")
			return done(QJsonObject{{"devices", ListProperty("wasapi_output_capture", "device_id")}});
		if (kind == "cam")
			return done(QJsonObject{{"devices", ListProperty("dshow_input", "video_device_id")}});
		if (kind == "app_audio")
			return done(QJsonObject{{"devices", ListProperty("wasapi_process_output_capture", "window")}});
		if (kind == "window")
			return done(QJsonObject{{"devices", ListProperty("game_capture", "window")}});
#else
		if (kind == "mic")
			return done(QJsonObject{{"devices", ListProperty("pulse_input_capture", "device_id")}});
		if (kind == "desktop")
			return done(QJsonObject{{"devices", ListProperty("pulse_output_capture", "device_id")}});
		if (kind == "cam")
			return done(QJsonObject{{"devices", ListProperty("v4l2_input", "device_id")}});
#endif
		return done(QJsonObject{{"devices", QJsonArray()}});
	}
	if (req == "coal.cameraScore") {
		QJsonArray out;
		for (const QJsonValue &n : d["names"].toArray())
			out << CoalCameraScore(n.toString());
		return done(QJsonObject{{"scores", out}});
	}
	if (req == "coal.webcamDefaults") {
		OBSDataAutoRelease s = obs_data_create();
		CoalWebcamDefaults(s);
		return done(QJsonObject{{"settings", QJsonDocument::fromJson(obs_data_get_json(s)).object()}});
	}
	if (req == "coal.look") {
		OBSSourceAutoRelease src = SourceByName(d["source"]);
		if (!src)
			return fail("no such source");
		QJsonObject o = LookAt(src);
		o["width"] = int(obs_source_get_width(src));
		o["height"] = int(obs_source_get_height(src));
		o["showing"] = obs_source_showing(src);
		o["enabled"] = obs_source_enabled(src);
		o["filters"] = int(obs_source_filter_count(src));
		o["video"] = bool(obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO);
		return done(o);
	}
	if (req == "coal.enhance") {
		// The Enhance filter's own measurements of a webcam (plugins/obs-filters/coal-enhance-filter.c), read on
		// this PC. "measure": N also times the GPU work for the next N frames. Changing the filter itself is done
		// with the normal filter requests.
		OBSSourceAutoRelease src = SourceByName(d["source"]);
		if (!src)
			return fail("no such source");
		OBSSourceAutoRelease filter = CoalFindEnhance(src);
		QJsonObject o{{"camera", CoalIsCameraSource(src)},
			      {"present", filter.Get() != nullptr},
			      {"on", CoalEnhanceOn(src)},
			      {"showing", obs_source_showing(src)},
			      {"width", int(obs_source_get_width(src))},
			      {"height", int(obs_source_get_height(src))},
			      {"lagged_frames", int(obs_get_lagged_frames())},
			      {"total_frames", int(obs_get_total_frames())}};
		if (proc_handler_t *ph = filter ? obs_source_get_proc_handler(filter) : nullptr) {
			if (d.contains("measure")) {
				calldata_t m = {};
				calldata_set_int(&m, "frames", d["measure"].toInt(10));
				proc_handler_call(ph, "coal_enhance_measure", &m);
				calldata_free(&m);
			}
			calldata_t cd = {};
			if (proc_handler_call(ph, "coal_enhance_stats", &cd)) {
				const char *json = calldata_string(&cd, "json");
				o["stats"] = QJsonDocument::fromJson(QByteArray(json ? json : "{}")).object();
			}
			calldata_free(&cd);
		}
		if (d["refresh_toolbar"].toBool())
			UpdateContextBar(true);
		return done(o);
	}
	if (req == "coal.gameHook") {
		OBSSourceAutoRelease src = SourceByName(d["source"]);
		proc_handler_t *ph = src ? obs_source_get_proc_handler(src) : nullptr;
		QJsonObject o;
		calldata_t cd = {};
		if (ph && proc_handler_call(ph, "get_hooked", &cd)) {
			o["hooked"] = calldata_bool(&cd, "hooked");
			o["window_title"] = U(calldata_string(&cd, "title"));
			o["program"] = U(calldata_string(&cd, "executable"));
		}
		calldata_free(&cd);
		return done(o);
	}
	if (req == "coal.listen") {
		// Every audio source's loudest moment over ms milliseconds (answered later, Coal keeps running).
		auto all = std::make_shared<std::vector<OBSSource>>();
		obs_enum_sources(
			[](void *p, obs_source_t *s) {
				if (obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO)
					static_cast<std::vector<OBSSource> *>(p)->push_back(OBSSource(s));
				return true;
			},
			all.get());
		for (int ch = 1; ch <= 6; ch++)
			if (OBSSourceAutoRelease s = obs_get_output_source(ch))
				all->push_back(OBSSource(s.Get()));
		auto ears = std::make_shared<std::vector<std::unique_ptr<Ear>>>();
		for (OBSSource &s : *all) {
			ears->push_back(std::make_unique<Ear>());
			ears->back()->src = s;
			obs_source_add_audio_capture_callback(s, EarCb, ears->back().get());
		}
		QTimer::singleShot(qBound(200, d["ms"].toInt(1500), 5000), this, [all, ears, reply]() {
			QJsonArray out;
			for (size_t i = 0; i < ears->size(); i++) {
				obs_source_t *s = (*all)[i];
				obs_source_remove_audio_capture_callback(s, EarCb, (*ears)[i].get());
				const float peak = (*ears)[i]->peak;
				OBSDataAutoRelease st = obs_source_get_settings(s);
				out << QJsonObject{{"name", U(obs_source_get_name(s))},
						   {"kind", U(obs_source_get_unversioned_id(s))},
						   {"db", peak > 0.000001f ? 20.0 * std::log10(peak) : -100.0},
						   {"muted", obs_source_muted(s)},
						   {"volume_percent", std::cbrt(obs_source_get_volume(s)) * 100.0},
						   {"device", U(obs_data_get_string(st, "device_id"))},
						   {"tracks", int(obs_source_get_audio_mixers(s) & 0x3F)}};
			}
			reply(true, QJsonObject{{"sources", out}});
		});
		return true;
	}
	if (req == "coal.boxes") {
		// Where every item of a scene sits on the canvas, top layer first; holes = see-through windows.
		OBSSourceAutoRelease sc = SourceByName(d["scene"]);
		obs_scene_t *scene = sc ? obs_scene_from_source(sc) : nullptr;
		if (!scene)
			return fail("no such scene");
		struct Ctx {
			QJsonArray items;
			bool holes;
		} ctx{QJsonArray(), d["holes"].toBool()};
		obs_scene_enum_items(
			scene,
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				auto *c = static_cast<Ctx *>(p);
				obs_source_t *src = obs_sceneitem_get_source(it);
				obs_sceneitem_crop cr;
				obs_sceneitem_get_crop(it, &cr);
				QJsonObject o{{"id", (double)obs_sceneitem_get_id(it)},
					      {"name", U(obs_source_get_name(src))},
					      {"kind", U(obs_source_get_unversioned_id(src))},
					      {"video", bool(obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO)},
					      {"visible", obs_sceneitem_visible(it)},
					      {"locked", obs_sceneitem_locked(it)},
					      {"box", Rect(ItemBox(it))},
					      {"rot", obs_sceneitem_get_rot(it)},
					      {"crop", QJsonObject{{"left", cr.left}, {"right", cr.right}, {"top", cr.top}, {"bottom", cr.bottom}}},
					      {"order", obs_sceneitem_get_order_position(it)}};
				if (c->holes && obs_sceneitem_visible(it))
					o["holes"] = ItemHoles(it);
				c->items.prepend(o);
				return true;
			},
			&ctx);
		obs_video_info ovi;
		obs_get_video_info(&ovi);
		return done(QJsonObject{{"items", ctx.items}, {"canvas", QJsonObject{{"w", int(ovi.base_width)}, {"h", int(ovi.base_height)}}}});
	}
	if (req == "coal.render") {
		OBSSourceAutoRelease src = SourceByName(d["source"]);
		if (!src)
			return fail("no such source");
		const QImage img = RenderImage(src, uint32_t(qBound(64, d["width"].toInt(1024), 1920)));
		if (img.isNull())
			return fail("couldn't draw it");
		QImage flat(img.size(), QImage::Format_RGB888);
		flat.fill(Qt::black);
		{
			QPainter p(&flat);
			p.drawImage(0, 0, img);
		}
		QByteArray jpg;
		QBuffer buf(&jpg);
		buf.open(QIODevice::WriteOnly);
		flat.save(&buf, "JPEG", 75);
		return done(QJsonObject{{"jpg", QString::fromLatin1(jpg.toBase64())}, {"width", img.width()}, {"height", img.height()}});
	}
	if (req == "coal.flip" || req == "coal.fit") {
		obs_sceneitem_t *it = ItemById(d);
		if (!it)
			return fail("no such item");
		if (req == "coal.flip")
			Flip(it, d["horizontal"].toBool(true));
		else
			CoalFitNewItem(it);
		SaveProject();
		return done();
	}
	if (req == "coal.sourceEnabled") {
		OBSSourceAutoRelease src = SourceByName(d["source"]);
		if (!src)
			return fail("no such source");
		obs_source_set_enabled(src, d["enabled"].toBool());
		SaveProject();
		return done();
	}
	if (req == "coal.mono") {
		OBSSourceAutoRelease src = SourceByName(d["source"]);
		if (!src)
			return fail("no such source");
		uint32_t fl = obs_source_get_flags(src);
		fl = d["on"].toBool() ? (fl | OBS_SOURCE_FLAG_FORCE_MONO) : (fl & ~OBS_SOURCE_FLAG_FORCE_MONO);
		obs_source_set_flags(src, fl);
		SaveProject();
		return done();
	}
	if (req == "coal.transition") {
		// Use a transition type (cut_transition, fade_transition...), adding it to the list if it's not there.
		const QString want = d["id"].toString();
		for (auto &[uuid, tr] : transitions)
			if (U(obs_source_get_unversioned_id(tr)) == want) {
				SetCurrentTransition(QString::fromStdString(uuid));
				return done();
			}
		const QString label = U(obs_source_get_display_name(want.toUtf8().constData()));
		obs_source_t *source = label.isEmpty() ? nullptr : obs_source_create_private(want.toUtf8().constData(), label.toUtf8().constData(), nullptr);
		if (!source)
			return fail("that transition isn't available");
		InitTransition(source);
		const std::string uuid = obs_source_get_uuid(source);
		transitions.insert({uuid, source});
		transitionNameToUuids.insert({label.toStdString(), uuid});
		transitionUuids.push_back(uuid);
		emit TransitionAdded(label, QString::fromStdString(uuid));
		UpdateCurrentTransition(uuid, true);
		obs_source_release(source);
		OnEvent(OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED);
		return done();
	}
	if (req == "coal.duplicateScene") {
		OBSSourceAutoRelease src = SourceByName(d["scene"]);
		obs_scene_t *sc = src ? obs_scene_from_source(src) : nullptr;
		if (!sc)
			return fail("no such scene");
		obs_scene_t *dup = obs_scene_duplicate(sc, d["name"].toString().toUtf8().constData(), OBS_SCENE_DUP_REFS);
		if (!dup)
			return fail("couldn't copy the scene");
		obs_scene_release(dup);
		SaveProject();
		return done();
	}
	if (req == "coal.sceneThemes") {
		QJsonObject o;
		obs_frontend_source_list scenes = {};
		obs_frontend_get_scenes(&scenes);
		for (size_t i = 0; i < scenes.sources.num; i++) {
			OBSDataAutoRelease ps = obs_source_get_private_settings(scenes.sources.array[i]);
			o[U(obs_source_get_name(scenes.sources.array[i]))] = U(obs_data_get_string(ps, "coal_theme"));
		}
		obs_frontend_source_list_free(&scenes);
		return done(QJsonObject{{"themes", o}});
	}
	if (req == "coal.hotkey") {
		OBSSourceAutoRelease src;
		if (!d["source"].toString().isEmpty() && !(src = SourceByName(d["source"])))
			return fail("no such source");
		HotkeyFind hf{QString(), src.Get(), {}};
		QStringList names;
		for (const QJsonValue &v : d["names"].toArray())
			names << v.toString();
		for (const QString &n : names) {
			hf.name = n;
			obs_enum_hotkeys(
				[](void *p, obs_hotkey_id id, obs_hotkey_t *k) {
					auto *f = static_cast<HotkeyFind *>(p);
					if (U(obs_hotkey_get_name(k)) != f->name)
						return true;
					const obs_hotkey_registerer_type t = obs_hotkey_get_registerer_type(k);
					if (!f->source && t == OBS_HOTKEY_REGISTERER_FRONTEND)
						f->ids.push_back(id);
					else if (f->source && t == OBS_HOTKEY_REGISTERER_SOURCE &&
						 obs_weak_source_references_source(static_cast<obs_weak_source_t *>(obs_hotkey_get_registerer(k)), f->source))
						f->ids.push_back(id);
					return true;
				},
				&hf);
		}
		if (hf.ids.empty())
			return fail("that hotkey isn't available in this Coal build");
		const bool clear = d["clear"].toBool();
		QJsonObject bind;
		if (!clear) {
			bind = ParseKey(d["key"].toString());
			if (bind.isEmpty())
				return fail("unknown key");
		}
		auto bindings = [&]() {
			obs_data_array_t *arr = obs_data_array_create();
			if (!clear) {
				OBSDataAutoRelease b = obs_data_create_from_json(QJsonDocument(bind).toJson(QJsonDocument::Compact).constData());
				obs_data_array_push_back(arr, b);
			}
			return arr;
		};
		for (obs_hotkey_id id : hf.ids) {
			OBSDataArrayAutoRelease arr = bindings();
			obs_hotkey_load(id, arr);
		}
		if (!src) {
			for (const QString &n : names) {
				OBSDataArrayAutoRelease arr = bindings();
				OBSDataAutoRelease data = obs_data_create();
				obs_data_set_array(data, "bindings", arr);
				config_set_string(Config(), "Hotkeys", n.toUtf8().constData(), obs_data_get_json(data));
			}
			config_save_safe(Config(), "tmp", nullptr);
		}
		if (src && d.contains("push_to_talk"))
			obs_source_enable_push_to_talk(src, d["push_to_talk"].toBool());
		if (src && d.contains("push_to_mute"))
			obs_source_enable_push_to_mute(src, d["push_to_mute"].toBool());
		SaveProject();
		return done();
	}
	if (req == "coal.encoders") {
		auto has = [](const char *id) {
			const char *t;
			for (size_t i = 0; obs_enum_encoder_types(i, &t); i++)
				if (strcmp(t, id) == 0)
					return true;
			return false;
		};
		QString hw;
		if (has("obs_nvenc_h264_tex") || has("jim_nvenc") || has("ffmpeg_nvenc"))
			hw = SIMPLE_ENCODER_NVENC;
		else if (has("h264_texture_amf") || has("amd_amf_h264"))
			hw = SIMPLE_ENCODER_AMD;
		else if (has("obs_qsv11_v2") || has("obs_qsv11"))
			hw = SIMPLE_ENCODER_QSV;
		return done(QJsonObject{{"hardware", hw}, {"software", SIMPLE_ENCODER_X264}, {"nvenc", SIMPLE_ENCODER_NVENC}, {"amd", SIMPLE_ENCODER_AMD}, {"qsv", SIMPLE_ENCODER_QSV}});
	}
	if (req == "coal.resetOutputs") {
		// After the Hub changed output settings in the profile (SetProfileParameter).
		if (Active())
			return fail("stop streaming and recording first");
		config_save_safe(Config(), "tmp", nullptr);
		if (d["video"].toBool())
			ResetVideo();
		ResetOutputs();
		return done();
	}
	if (req == "coal.pickFile" || req == "coal.pickFolder") {
		const QString title = d["title"].toString(QStringLiteral("Pick a file"));
		const QString path = req == "coal.pickFile" ? QFileDialog::getOpenFileName(this, title, QString(), d["filter"].toString())
							   : QFileDialog::getExistingDirectory(this, title, d["start"].toString());
		return done(QJsonObject{{"path", path.isEmpty() ? QString() : QDir::toNativeSeparators(path)}});
	}
	if (req == "coal.open") {
		const QString place = d["place"].toString(), base = CoalAccount::Get()->apiBase();
		OBSSourceAutoRelease src = d["source"].toString().isEmpty() ? nullptr : SourceByName(d["source"]);
		if ((place == "properties" || place == "filters") && !src)
			return fail("no such source");
		OBSSource keep(src.Get());
		const QString slug = d["slug"].toString();
		QTimer::singleShot(0, this, [this, place, base, keep, slug]() {
			if (place == "app_store")
				CoalAppStoreOpen(slug);
			else if (place == "overlays")
				CoalShowOverlayLibrary();
			else if (place == "quality")
				CoalShowQualityPresets();
			else if (place == "speed_test")
				QMetaObject::invokeMethod(this, "on_autoConfigure_triggered");
			else if (place == "settings")
				QMetaObject::invokeMethod(this, "on_action_Settings_triggered");
			else if (place == "advanced_audio")
				CoalShowAdvancedAudio(0);
			else if (place == "audio_tracks")
				CoalShowAdvancedAudio(1);
			else if (place == "go_live")
				CoalGoLiveClicked();
			else if (place == "recordings_folder")
				QMetaObject::invokeMethod(this, "on_actionShow_Recordings_triggered");
			else if (place == "stats")
				QMetaObject::invokeMethod(this, "on_stats_triggered");
			else if (place == "clips_folder")
				QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::homePath() + "/Videos/Coal AI Clips"));
			else if (place == "properties")
				CoalOpenProperties(keep);
			else if (place == "filters")
				CoalOpenFilters(keep);
			else if (place == "alerts_site")
				QDesktopServices::openUrl(QUrl(base + "/dashboard/alerts"));
			else if (place == "account_site")
				QDesktopServices::openUrl(QUrl(base + "/account"));
			else if (place == "support_site")
				QDesktopServices::openUrl(QUrl(base + "/dashboard/support"));
			else if (place == "check_updates") // Coal: Coaly starts the update check
				CoalCheckForUpdate(true);
		});
		return done();
	}
	if (req == "coal.snapshot") {
		// Undo for Coaly: a copy of the scene collection before it changes anything.
		try {
			SceneCollection &cur = GetCurrentSceneCollection();
			Save(cur);
			QFile f(QString::fromStdString(cur.getFilePathString()));
			if (!f.open(QIODevice::ReadOnly))
				return fail("couldn't read the scenes");
			Snapshots().append(f.readAll());
			while (Snapshots().size() > 5)
				Snapshots().removeFirst();
			return done(QJsonObject{{"count", Snapshots().size()}});
		} catch (...) {
			return fail("couldn't read the scenes");
		}
	}
	if (req == "coal.restore") {
		if (Snapshots().isEmpty())
			return fail("Nothing to undo.");
		if (Active())
			return fail("Undo is off while you're live or recording, so your stream isn't interrupted. Try again after.");
		try {
			SceneCollection &cur = GetCurrentSceneCollection();
			QFile f(QString::fromStdString(cur.getFilePathString()));
			if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
				return fail("Couldn't undo: the scene file is locked.");
			f.write(Snapshots().takeLast());
			f.close();
			ActivateSceneCollection(cur);
			return done(QJsonObject{{"count", Snapshots().size()}});
		} catch (...) {
			return fail("Couldn't undo that change.");
		}
	}
	/* Coal's own features that live in the app for now */
	if (req == "coal.quality") {
		QString err;
		return CoalApplyQualityPreset(d["preset"].toString(), &err) ? done() : fail(err.isEmpty() ? QStringLiteral("unknown preset") : err);
	}
	if (req == "coal.splitAudio") {
		if (Active())
			return fail("stop streaming and recording first, then try again");
		CoalSetSplitAudio(d["on"].toBool());
		return done();
	}
	if (req == "coal.audioRole") {
		OBSSourceAutoRelease src = SourceByName(d["source"]);
		if (!src)
			return fail("no such source");
		return done(QJsonObject{{"result", CoalSetAudioRole(src, d["role"].toString())}});
	}
	return false;
}

/* ---- Coaly's window: the Hub's "coaly" page (F1, the AI Assistant menu or the mascot) ---- */
/* Closing a top-level Qt window destroys its native window, and the embedded browser's child window with it;
 * showing it again then fails ("Failed to create platform window") and Coaly comes back black or not at all.
 * So the X button only hides the window: nothing is destroyed and the chat is still there when it reopens.
 * Closes Coal itself asks for (shutting down) are left alone. */
namespace {
class CoalHideOnClose : public QObject {
public:
	using QObject::QObject;

protected:
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (e->type() == QEvent::Close && e->spontaneous()) {
			if (auto *w = qobject_cast<QWidget *>(o))
				w->hide();
			e->ignore();
			return true;
		}
		return QObject::eventFilter(o, e);
	}
};
} // namespace

void OBSBasic::CoalSetupAssistantDock()
{
	if (coalAssistantDock)
		return;
	auto *win = new QWidget(this, Qt::Window);
	win->setObjectName(QStringLiteral("coalAssistantWindow"));
	win->setWindowTitle(QStringLiteral("Coaly · AI Assistant"));
	win->setAttribute(Qt::WA_DeleteOnClose, false);
	win->installEventFilter(new CoalHideOnClose(win));
	win->setStyleSheet(QStringLiteral("#coalAssistantWindow { background: #16120F; }"));
	auto *l = new QVBoxLayout(win);
	l->setContentsMargins(0, 0, 0, 0);
	win->setMinimumSize(360, 480);
	const char *geo = config_get_string(App()->GetUserConfig(), "CoalAssistant", "Geometry");
	if (!geo || !*geo || !win->restoreGeometry(QByteArray::fromBase64(geo)))
		win->resize(460, 720);
	coalAssistantDock = win;
}

void OBSBasic::CoalSaveAssistantGeometry()
{
	if (coalAssistantDock) {
		config_set_string(App()->GetUserConfig(), "CoalAssistant", "Geometry", coalAssistantDock->saveGeometry().toBase64().constData());
		config_save_safe(App()->GetUserConfig(), "tmp", nullptr);
	}
}

void OBSBasic::CoalShowAssistant(const QString &ask)
{
	CoalSetupAssistantDock();
	QWidget *win = coalAssistantDock;
	const bool reopening = !win->isVisible();
	if (!win->property("coalLoaded").toBool()) {
		win->setProperty("coalLoaded", true);
		CoalEmbedHubPage(win, QStringLiteral("coaly"));
	}
	win->show();
	win->raise();
	win->activateWindow();
	// The page picks these up when it's ready (it may still be loading).
	CoalHubEmit(QStringLiteral("CoalAsk"), QJsonObject{{"text", ask}, {"fresh", reopening}});
	coalPendingAsk = QJsonObject{{"text", ask}, {"fresh", reopening}};
}

void OBSBasic::CoalAssistantNote(const QString &text)
{
	if (coalAssistantDock && coalAssistantDock->property("coalLoaded").toBool()) {
		CoalHubEmit(QStringLiteral("CoalNote"), QJsonObject{{"text", text}});
		coalAssistantDock->show();
		coalAssistantDock->raise();
	} else {
		statusBar()->showMessage(text, 15000);
	}
}
