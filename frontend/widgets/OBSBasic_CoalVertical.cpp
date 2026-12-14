/* Coal Vertical: a second 9:16 canvas (1080x1920) next to the normal 16:9 one.
 *
 * - A "Vertical" panel (View > Vertical (9:16)) shows the vertical picture and a layout picker:
 *   Game top + cam bottom, Cam top + game bottom, Game only, Whole scene (cropped), Whole scene (fit).
 *   Coal builds the vertical layout from what's in the scene that's live (game capture, webcam), and
 *   rebuilds it when you switch scenes, so BRB and Starting Soon follow along.
 * - Where it goes: each platform from "Also stream to" can go out normal or vertical, plus one custom
 *   vertical destination (TikTok LIVE or anything with a server and stream key). The vertical video is
 *   encoded once and sent to every vertical destination. It can also be recorded next to the normal one.
 *
 * Built on libobs canvases (obs_canvas_*): the canvas and its "Vertical Layout" scene are saved in the
 * scene collection; the size and the settings live in Coal's user config ([CoalVertical]).
 */

#include "OBSBasic.hpp"
#include "OBSQTDisplay.hpp"
#include <OBSApp.hpp>
#include <utility/CoalAccount.hpp>
#include <utility/display-helpers.hpp>
#include <qt-wrappers.hpp>
#include <obs-frontend-api.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>

namespace {
const char *const kCanvasName = "Coal Vertical";
const char *const kSceneName = "Vertical Layout";
const int kWidth = 1080, kHeight = 1920;

config_t *Cfg()
{
	return App()->GetUserConfig();
}
bool VerticalOn()
{
	config_set_default_bool(Cfg(), "CoalVertical", "Enabled", false);
	return config_get_bool(Cfg(), "CoalVertical", "Enabled");
}
QString Layout()
{
	const char *v = config_get_string(Cfg(), "CoalVertical", "Layout");
	return v && *v ? QString::fromUtf8(v) : QStringLiteral("stack");
}
QString CfgStr(const char *key)
{
	const char *v = config_get_string(Cfg(), "CoalVertical", key);
	return v ? QString::fromUtf8(v) : QString();
}
void SetCfgStr(const char *key, const QString &v)
{
	config_set_string(Cfg(), "CoalVertical", key, v.toUtf8().constData());
	config_save_safe(Cfg(), "tmp", nullptr);
}
QStringList VerticalPlatforms()
{
	return CfgStr("Platforms").split(',', Qt::SkipEmptyParts);
}

const QList<QPair<QString, QString>> &Layouts()
{
	static const QList<QPair<QString, QString>> l = {
		{"stack", "Game on top, webcam below"},     {"camtop", "Webcam on top, game below"},
		{"game", "Game only (cropped to fit)"},     {"fill", "Whole scene (cropped to fit)"},
		{"fit", "Whole scene (fit, bars top and bottom)"}};
	return l;
}

bool IsGameCapture(const char *id)
{
	static const char *ids[] = {"game_capture", "window_capture", "monitor_capture", "xcomposite_input", "pipewire-screen-capture-source",
				    "pipewire-window-capture-source", "screen_capture", "display_capture", "ffmpeg_source"};
	for (const char *g : ids)
		if (strcmp(id, g) == 0)
			return true;
	return false;
}
bool IsWebcam(const char *id)
{
	return !strcmp(id, "dshow_input") || !strcmp(id, "av_capture_input") || !strcmp(id, "v4l2_input");
}

/* First visible game capture and webcam in a scene (looking inside groups and nested scenes). */
void FindParts(obs_scene_t *scene, OBSSource &game, OBSSource &cam, int depth = 0)
{
	if (!scene || depth > 4)
		return;
	struct Ctx {
		OBSSource *game, *cam;
		int depth;
	} ctx{&game, &cam, depth};
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
			auto *c = static_cast<Ctx *>(p);
			if (!obs_sceneitem_visible(item))
				return true;
			obs_source_t *src = obs_sceneitem_get_source(item);
			const char *id = obs_source_get_unversioned_id(src);
			if (obs_sceneitem_is_group(item) || obs_source_is_scene(src)) {
				obs_scene_t *inner = obs_sceneitem_is_group(item) ? obs_sceneitem_group_get_scene(item) : obs_scene_from_source(src);
				FindParts(inner, *c->game, *c->cam, c->depth + 1);
			} else if (!*c->game && IsGameCapture(id)) {
				*c->game = src;
			} else if (!*c->cam && IsWebcam(id)) {
				*c->cam = src;
			}
			return true;
		},
		&ctx);
}

/* Adds a source filling a box of the vertical canvas; cover = crop to fill, otherwise fit inside. */
void AddBox(obs_scene_t *scene, obs_source_t *src, float x, float y, float w, float h, bool cover)
{
	if (!src)
		return;
	obs_sceneitem_t *item = obs_scene_add(scene, src);
	if (!item)
		return;
	vec2 pos{x, y}, bounds{w, h};
	obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
	obs_sceneitem_set_bounds_type(item, cover ? OBS_BOUNDS_SCALE_OUTER : OBS_BOUNDS_SCALE_INNER);
	obs_sceneitem_set_bounds_alignment(item, OBS_ALIGN_CENTER);
	obs_sceneitem_set_bounds_crop(item, cover);
	obs_sceneitem_set_bounds(item, &bounds);
	obs_sceneitem_set_pos(item, &pos);
}

void RenderVertical(void *data, uint32_t cx, uint32_t cy)
{
	obs_canvas_t *canvas = static_cast<OBSBasic *>(data)->CoalVerticalCanvas();
	if (!canvas)
		return;
	obs_video_info ovi;
	if (!obs_canvas_get_video_info(canvas, &ovi))
		return;
	int x, y;
	float scale;
	GetScaleAndCenterPos(int(ovi.base_width), int(ovi.base_height), int(cx), int(cy), x, y, scale);
	const int ncx = int(scale * float(ovi.base_width)), ncy = int(scale * float(ovi.base_height));
	gs_projection_push();
	gs_viewport_push();
	gs_set_viewport(x, y, ncx, ncy);
	gs_ortho(0.0f, float(ovi.base_width), 0.0f, float(ovi.base_height), -100.0f, 100.0f);
	obs_render_canvas_texture(canvas);
	gs_viewport_pop();
	gs_projection_pop();
}

/* The encoder settings to copy: the live stream's, then the recording's, else a sensible x264 setup. */
void EncoderToCopy(QString &id, OBSDataAutoRelease &settings, OBSEncoder &audio)
{
	OBSOutputAutoRelease stream = obs_frontend_get_streaming_output();
	OBSOutputAutoRelease rec = obs_frontend_get_recording_output();
	for (obs_output_t *o : {stream.Get(), rec.Get()}) {
		if (!o || !obs_output_active(o))
			continue;
		obs_encoder_t *v = obs_output_get_video_encoder(o);
		obs_encoder_t *a = obs_output_get_audio_encoder(o, 0);
		if (!v || !a)
			continue;
		id = QString::fromUtf8(obs_encoder_get_id(v));
		settings = obs_encoder_get_settings(v);
		audio = a;
		return;
	}
	id = QStringLiteral("obs_x264");
	settings = obs_data_create();
	obs_data_set_string(settings, "rate_control", "CBR");
	obs_data_set_int(settings, "bitrate", 6000);
	obs_data_set_int(settings, "keyint_sec", 2);
	obs_data_set_string(settings, "preset", "veryfast");
}
} // namespace

obs_canvas_t *OBSBasic::CoalVerticalCanvas() const
{
	return coalVertical;
}

/* Makes sure the vertical canvas, its video and its layout scene exist (when Vertical is on). */
void OBSBasic::CoalVerticalEnsure()
{
	if (!VerticalOn()) {
		if (coalVertical && !obs_canvas_video_active(coalVertical)) {
			OBSCanvas c = coalVertical;
			coalVertical = nullptr;
			obs_canvas_remove(c);
			RemoveCanvas(c);
		}
		return;
	}
	if (!coalVertical) {
		for (const OBS::Canvas &c : canvases)
			if (strcmp(obs_canvas_get_name(c), kCanvasName) == 0)
				coalVertical = static_cast<obs_canvas_t *>(c);
	}
	obs_video_info ovi;
	obs_get_video_info(&ovi);
	ovi.base_width = ovi.output_width = kWidth;
	ovi.base_height = ovi.output_height = kHeight;
	if (!coalVertical)
		coalVertical = static_cast<obs_canvas_t *>(AddCanvas(kCanvasName, &ovi, ACTIVATE | SCENE_REF));
	else if (!obs_canvas_has_video(coalVertical))
		obs_canvas_reset_video(coalVertical, &ovi);
	if (!coalVertical)
		return;
	OBSSceneAutoRelease scene = obs_canvas_get_scene_by_name(coalVertical, kSceneName);
	if (!scene) {
		obs_scene_t *made = obs_canvas_scene_create(coalVertical, kSceneName);
		scene = made;
	}
	obs_canvas_set_channel(coalVertical, 0, obs_scene_get_source(scene));
	CoalVerticalApplyLayout();
}

/* Rebuilds the vertical layout from the scene that's live now. */
void OBSBasic::CoalVerticalApplyLayout()
{
	if (!coalVertical)
		return;
	OBSSceneAutoRelease vscene = obs_canvas_get_scene_by_name(coalVertical, kSceneName);
	if (!vscene)
		return;
	OBSSource program = GetProgramSource();
	if (!program)
		program = GetCurrentSceneSource();
	if (!program)
		return;
	OBSSource game, cam;
	FindParts(obs_scene_from_source(program), game, cam);

	// Clear, then add the pieces for the chosen layout.
	std::vector<OBSSceneItem> old;
	obs_scene_enum_items(
		vscene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
			static_cast<std::vector<OBSSceneItem> *>(p)->emplace_back(item);
			return true;
		},
		&old);
	for (OBSSceneItem &i : old)
		obs_sceneitem_remove(i);

	QString layout = Layout();
	const float W = kWidth, H = kHeight;
	if ((layout == "stack" || layout == "camtop") && (!game || !cam))
		layout = game ? "game" : "fill"; // e.g. BRB: no camera or no game -> the whole scene
	if (layout == "game" && !game)
		layout = "fill";
	const float camH = H * 0.34f, gameH = H - camH;
	if (layout == "stack") {
		AddBox(vscene, game, 0, 0, W, gameH, true);
		AddBox(vscene, cam, 0, gameH, W, camH, true);
	} else if (layout == "camtop") {
		AddBox(vscene, cam, 0, 0, W, camH, true);
		AddBox(vscene, game, 0, camH, W, gameH, true);
	} else if (layout == "game") {
		AddBox(vscene, game, 0, 0, W, H, true);
	} else if (layout == "fit") {
		AddBox(vscene, program, 0, 0, W, H, false);
	} else {
		AddBox(vscene, program, 0, 0, W, H, true);
	}
}

/* ---- outputs ---------------------------------------------------------------------------------- */
static OBSEncoder MakeVerticalEncoder(obs_canvas_t *canvas, OBSEncoder &audio)
{
	QString id;
	OBSDataAutoRelease settings;
	EncoderToCopy(id, settings, audio);
	OBSEncoder enc = obs_video_encoder_create(id.toUtf8().constData(), "coal_vertical_video", settings, nullptr);
	obs_encoder_release(enc); // OBSEncoder took its own reference
	if (enc)
		obs_encoder_set_video(enc, obs_canvas_get_video(canvas));
	return enc;
}

void OBSBasic::CoalStartVerticalStreams()
{
	if (!VerticalOn() || !coalVertical)
		return;
	struct Target {
		QString label, server, key;
	};
	QList<Target> targets;
	CoalAccount *acct = CoalAccount::Get();
	const QStringList vplat = VerticalPlatforms(), also = acct->alsoStreamTo();
	for (const CoalStreamTarget &t : acct->streamTargets())
		if (vplat.contains(t.platform) && also.contains(t.platform) && !t.key.isEmpty() && !t.server.isEmpty())
			targets.append({t.label.isEmpty() ? t.platform : t.label,
					t.platform == "twitch" ? QStringLiteral("rtmp://live.twitch.tv/app") : t.server, t.key});
	if (!CfgStr("CustomServer").isEmpty() && !CfgStr("CustomKey").isEmpty())
		targets.append({CfgStr("CustomName").isEmpty() ? QStringLiteral("vertical") : CfgStr("CustomName"), CfgStr("CustomServer"),
				CfgStr("CustomKey")});
	if (targets.isEmpty())
		return;
	OBSEncoder audio;
	if (!coalVerticalVideo) {
		coalVerticalVideo = MakeVerticalEncoder(coalVertical, audio);
	} else {
		QString id; // only the audio encoder is needed
		OBSDataAutoRelease st;
		EncoderToCopy(id, st, audio);
	}
	if (!coalVerticalVideo || !audio) {
		statusBar()->showMessage(QStringLiteral("Couldn't start the vertical stream (no encoder)."), 10000);
		return;
	}
	for (const Target &t : targets) {
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "server", t.server.toUtf8().constData());
		obs_data_set_string(s, "key", t.key.toUtf8().constData());
		const QString name = "coal_vertical_" + t.label;
		OBSServiceAutoRelease svc = obs_service_create_private("rtmp_custom", name.toUtf8().constData(), s);
		OBSOutputAutoRelease out = obs_output_create("rtmp_output", name.toUtf8().constData(), nullptr, nullptr);
		if (!svc || !out)
			continue;
		obs_output_set_video_encoder(out, coalVerticalVideo);
		obs_output_set_audio_encoder(out, audio, 0);
		obs_output_set_service(out, svc);
		obs_output_set_reconnect_settings(out, 25, 2);
		if (obs_output_start(out)) {
			coalExtraOutputs.push_back(OBSOutput(out.Get()));
			coalExtraServices.push_back(OBSService(svc.Get()));
			blog(LOG_INFO, "[Coal] Vertical: also live on %s", t.label.toUtf8().constData());
		} else {
			const char *err = obs_output_get_last_error(out);
			blog(LOG_WARNING, "[Coal] Vertical stream to %s failed to start: %s", t.label.toUtf8().constData(), err ? err : "unknown");
			statusBar()->showMessage(QString("Couldn't go live vertical on %1.").arg(t.label), 10000);
		}
	}
}

void OBSBasic::CoalStartVerticalRecording()
{
	if (!VerticalOn() || !coalVertical || !config_get_bool(Cfg(), "CoalVertical", "Record") || coalVerticalRecord)
		return;
	OBSEncoder audio;
	if (!coalVerticalVideo)
		coalVerticalVideo = MakeVerticalEncoder(coalVertical, audio);
	else {
		QString id;
		OBSDataAutoRelease st;
		EncoderToCopy(id, st, audio);
	}
	if (!coalVerticalVideo || !audio)
		return;
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + "/Coal Vertical";
	QDir().mkpath(dir);
	const QString file = dir + "/" + QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss") + " vertical.mp4";
	OBSDataAutoRelease s = obs_data_create();
	obs_data_set_string(s, "path", file.toUtf8().constData());
	OBSOutputAutoRelease out = obs_output_create("ffmpeg_muxer", "coal_vertical_record", s, nullptr);
	if (!out)
		return;
	obs_output_set_video_encoder(out, coalVerticalVideo);
	obs_output_set_audio_encoder(out, audio, 0);
	if (obs_output_start(out)) {
		coalVerticalRecord = out.Get();
		blog(LOG_INFO, "[Coal] Vertical: recording to %s", QT_TO_UTF8(file));
	}
}

void OBSBasic::CoalStopVerticalRecording()
{
	if (coalVerticalRecord) {
		obs_output_stop(coalVerticalRecord);
		coalVerticalRecord = nullptr;
	}
}

/* The encoder goes once nothing uses it, so the next start copies fresh settings. */
void OBSBasic::CoalReleaseVerticalEncoder()
{
	if (coalVerticalVideo && !obs_encoder_active(coalVerticalVideo))
		coalVerticalVideo = nullptr;
}

/* ---- settings and panel ----------------------------------------------------------------------- */
void OBSBasic::CoalShowVerticalSettings()
{
	QDialog dlg(this);
	dlg.setWindowTitle(QStringLiteral("Vertical: where it goes live"));
	auto *v = new QVBoxLayout(&dlg);
	auto *intro = new QLabel(QStringLiteral("The vertical (9:16) video can go to platforms at the same time as your normal stream. "
						"A platform here also needs to be ticked under Also stream to."),
				 &dlg);
	intro->setWordWrap(true);
	v->addWidget(intro);
	auto *form = new QFormLayout();
	QHash<QString, QComboBox *> picks;
	const QStringList vplat = VerticalPlatforms();
	for (const CoalStreamTarget &t : CoalAccount::Get()->streamTargets()) {
		if (t.isMain)
			continue; // your main platform always gets the normal picture
		auto *c = new QComboBox(&dlg);
		c->addItem(QStringLiteral("Normal (16:9)"), false);
		c->addItem(QStringLiteral("Vertical (9:16)"), true);
		c->setCurrentIndex(vplat.contains(t.platform) ? 1 : 0);
		form->addRow(t.label.isEmpty() ? t.platform : t.label, c);
		picks.insert(t.platform, c);
	}
	auto *cname = new QLineEdit(CfgStr("CustomName"), &dlg);
	cname->setPlaceholderText(QStringLiteral("e.g. TikTok"));
	auto *cserver = new QLineEdit(CfgStr("CustomServer"), &dlg);
	cserver->setPlaceholderText(QStringLiteral("Server URL (rtmp://...)"));
	auto *ckey = new QLineEdit(CfgStr("CustomKey"), &dlg);
	ckey->setEchoMode(QLineEdit::Password);
	ckey->setPlaceholderText(QStringLiteral("Stream key"));
	form->addRow(QStringLiteral("Extra vertical destination"), cname);
	form->addRow(QStringLiteral("Server"), cserver);
	form->addRow(QStringLiteral("Stream key"), ckey);
	v->addLayout(form);
	auto *rec = new QCheckBox(QStringLiteral("Also record the vertical video when I record (Videos\\Coal Vertical)"), &dlg);
	rec->setChecked(config_get_bool(Cfg(), "CoalVertical", "Record"));
	v->addWidget(rec);
	auto *note = new QLabel(QStringLiteral("TikTok gives you a server and key in TikTok LIVE Studio or on its LIVE settings page (if your account can go live from a PC). "
					       "The vertical video is encoded once more, so it needs some extra upload and GPU."),
				&dlg);
	note->setWordWrap(true);
	note->setObjectName(QStringLiteral("coalCardBody"));
	v->addWidget(note);
	auto *bb = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
	connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	v->addWidget(bb);
	if (dlg.exec() != QDialog::Accepted)
		return;
	QStringList chosen;
	for (auto it = picks.begin(); it != picks.end(); ++it)
		if (it.value()->currentData().toBool())
			chosen << it.key();
	SetCfgStr("Platforms", chosen.join(','));
	SetCfgStr("CustomName", cname->text().trimmed());
	SetCfgStr("CustomServer", cserver->text().trimmed());
	SetCfgStr("CustomKey", ckey->text().trimmed());
	config_set_bool(Cfg(), "CoalVertical", "Record", rec->isChecked());
	config_save_safe(Cfg(), "tmp", nullptr);
}

void OBSBasic::CoalSetupVertical()
{
	if (coalVerticalDock)
		return;
	auto *dock = new OBSDock(this);
	dock->setObjectName(QStringLiteral("coalVerticalDock"));
	dock->setWindowTitle(QStringLiteral("Vertical (9:16)"));
	dock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);
	auto *w = new QWidget(dock);
	auto *l = new QVBoxLayout(w);
	l->setContentsMargins(8, 8, 8, 8);
	l->setSpacing(8);
	auto *on = new QCheckBox(QStringLiteral("Vertical video for TikTok, Shorts and Reels"), w);
	on->setChecked(VerticalOn());
	l->addWidget(on);
	auto *layout = new QComboBox(w);
	for (const auto &p : Layouts())
		layout->addItem(p.second, p.first);
	layout->setCurrentIndex(std::max(0, layout->findData(Layout())));
	l->addWidget(layout);
	auto *display = new OBSQTDisplay(w);
	display->setMinimumSize(180, 320);
	display->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	l->addWidget(display, 1);
	auto *off = new QLabel(QStringLiteral("Turn it on to make a vertical version of your stream at the same time."), w);
	off->setWordWrap(true);
	off->setObjectName(QStringLiteral("coalCardBody"));
	l->addWidget(off);
	auto *where = new QPushButton(QStringLiteral("Where it goes live…"), w);
	l->addWidget(where);
	dock->setWidget(w);
	addDockWidget(Qt::RightDockWidgetArea, dock);
	if (coalChatDock)
		tabifyDockWidget(coalChatDock, dock);
	dock->hide();
	coalVerticalDock = dock;
	QAction *toggle = dock->toggleViewAction();
	toggle->setText(QStringLiteral("Vertical (9:16)"));
	ui->viewMenu->insertAction(ui->viewMenu->actions().value(0), toggle);
	ui->menuDocks->addAction(toggle);

	auto refresh = [=]() {
		const bool v = VerticalOn();
		layout->setEnabled(v);
		display->setVisible(v);
		off->setVisible(!v);
	};
	refresh();
	connect(display, &OBSQTDisplay::DisplayCreated, display,
		[this, display]() { obs_display_add_draw_callback(display->GetDisplay(), RenderVertical, this); });
	connect(display, &QObject::destroyed, this, [] {}); // the display removes its callbacks when it goes
	connect(on, &QCheckBox::toggled, this, [=](bool checked) {
		if (!checked && coalVertical && obs_canvas_video_active(coalVertical)) {
			on->setChecked(true);
			statusBar()->showMessage(QStringLiteral("Stop streaming and recording first, then turn Vertical off."), 8000);
			return;
		}
		config_set_bool(Cfg(), "CoalVertical", "Enabled", checked);
		config_save_safe(Cfg(), "tmp", nullptr);
		CoalVerticalEnsure();
		refresh();
	});
	connect(layout, &QComboBox::currentIndexChanged, this, [=]() {
		SetCfgStr("Layout", layout->currentData().toString());
		CoalVerticalApplyLayout();
	});
	connect(where, &QPushButton::clicked, this, &OBSBasic::CoalShowVerticalSettings);

	obs_frontend_add_event_callback(
		[](enum obs_frontend_event ev, void *p) {
			auto *self = static_cast<OBSBasic *>(p);
			switch (ev) {
			case OBS_FRONTEND_EVENT_SCENE_CHANGED:
			case OBS_FRONTEND_EVENT_TRANSITION_STOPPED:
				self->CoalVerticalApplyLayout();
				break;
			case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
				self->CoalStopVerticalRecording();
				self->coalVerticalVideo = nullptr;
				self->coalVertical = nullptr; // the collection's canvases are about to go
				break;
			case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
			case OBS_FRONTEND_EVENT_FINISHED_LOADING:
				self->CoalVerticalEnsure();
				break;
			case OBS_FRONTEND_EVENT_RECORDING_STARTED:
				self->CoalStartVerticalRecording();
				break;
			case OBS_FRONTEND_EVENT_RECORDING_STOPPING:
				self->CoalStopVerticalRecording();
				break;
			case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
			case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
				QTimer::singleShot(2000, self, [self]() { self->CoalReleaseVerticalEncoder(); });
				break;
			case OBS_FRONTEND_EVENT_EXIT:
				self->CoalStopVerticalRecording();
				break;
			default:
				break;
			}
		},
		this);
	CoalVerticalEnsure();
}
