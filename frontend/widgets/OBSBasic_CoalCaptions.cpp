/* Coal Captions (official app): the engine side.
 *
 * What you say is turned into text by Coal Hub (server/hub/services/captions.mjs, with whisper.cpp on
 * this PC), outside this open-source app. The app offers two generic pieces:
 *  - coal.audioTap: a source's audio, mixed to mono and resampled to 16 kHz, sent to the Hub as
 *    "CoalAudio" events (16-bit samples, base64) about 4 times a second.
 *  - The "Coal Captions" source, which draws the words the Hub sends (coal.captionText) in the given
 *    style: font, size, outline or box, newest words highlighted.
 * Settings are the Hub page "app-coal-captions".
 */

#include "OBSBasic.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <graphics/graphics.h>

#include <cstring>

#include <QByteArray>
#include <QElapsedTimer>
#include <QMap>
#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

void CoalHubEmit(const QString &event, const QJsonObject &data);

namespace {

const char *kSlug = "coal-captions";
const char *kSourceId = "coal_captions";

/* ---------------- what the scene source shows ---------------- */
struct Shared {
	std::mutex lock;
	QImage image; // premultiplied ARGB, written on the UI thread
	quint64 version = 0;
} gShared;

struct CaptionSource {
	obs_source_t *source = nullptr;
	gs_texture_t *tex = nullptr;
	quint64 version = 0;
	uint32_t w = 1600, h = 200;
};

void *CsCreate(obs_data_t *, obs_source_t *source)
{
	auto *c = new CaptionSource;
	c->source = source;
	return c;
}

void CsDestroy(void *data)
{
	auto *c = static_cast<CaptionSource *>(data);
	if (c->tex) {
		obs_enter_graphics();
		gs_texture_destroy(c->tex);
		obs_leave_graphics();
	}
	delete c;
}

uint32_t CsWidth(void *data)
{
	return static_cast<CaptionSource *>(data)->w;
}

uint32_t CsHeight(void *data)
{
	return static_cast<CaptionSource *>(data)->h;
}

void CsRender(void *data, gs_effect_t *)
{
	auto *c = static_cast<CaptionSource *>(data);
	{
		std::lock_guard<std::mutex> g(gShared.lock);
		if (gShared.version != c->version && !gShared.image.isNull()) {
			const QImage &img = gShared.image;
			if (!c->tex || c->w != uint32_t(img.width()) || c->h != uint32_t(img.height())) {
				if (c->tex)
					gs_texture_destroy(c->tex);
				c->w = img.width();
				c->h = img.height();
				const uint8_t *bits = img.constBits();
				c->tex = gs_texture_create(c->w, c->h, GS_BGRA, 1, &bits, GS_DYNAMIC);
			} else {
				gs_texture_set_image(c->tex, img.constBits(), img.bytesPerLine(), false);
			}
			c->version = gShared.version;
		}
	}
	if (!c->tex)
		return;
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"), c->tex);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(c->tex, 0, c->w, c->h);
	gs_blend_state_pop();
}

obs_properties_t *CsProperties(void *)
{
	obs_properties_t *p = obs_properties_create();
	obs_properties_add_text(p, "info",
				"Coal Captions shows what you say, live. Change the look, language and audio in "
				"App Store > Coal Captions > Settings.",
				OBS_TEXT_INFO);
	return p;
}

/* ---------------- drawing the words ---------------- */
/* Animation state: when each word arrived (ms on the anim clock) and where each line sits now, so new
 * words pop in and a centered line glides to its new spot instead of jumping. */
struct DrawAnim {
	QVector<qint64> born;
	QMap<int, double> lineX; // first word index of a line -> its current left edge
	qint64 now = 0, prev = 0;
	bool moving = false; // set by Draw: something is still animating
};
constexpr qint64 kPopMs = 260;

/* easeOutBack: overshoots a little, then settles. Gives the "pop". */
double PopScale(double t)
{
	t = std::clamp(t, 0.0, 1.0);
	const double c1 = 1.9, c3 = c1 + 1;
	return 1 + c3 * std::pow(t - 1, 3) + c1 * std::pow(t - 1, 2);
}

QImage Draw(const QJsonObject &settings, const QStringList &all, int highlightFrom, DrawAnim *anim = nullptr)
{
	const int width = settings.value("width").toInt(1600);
	const int size = settings.value("size").toInt(46);
	const int maxLines = settings.value("lines").toInt(2);
	QFont f(settings.value("font").toString("Arial"));
	f.setPixelSize(size);
	f.setBold(true);
	const QFontMetrics fm(f);
	const int pad = size / 3;
	const int lineH = fm.height() + size / 8;
	const int height = maxLines * lineH + pad * 2;
	// Wrap into lines; keep the last ones.
	QVector<QVector<int>> lines{{}};
	int lineW = 0;
	const int space = fm.horizontalAdvance(' ');
	for (int i = 0; i < all.size(); i++) {
		const int ww = fm.horizontalAdvance(all[i]);
		if (!lines.last().isEmpty() && lineW + space + ww > width - pad * 2) {
			lines.push_back({});
			lineW = 0;
		}
		lineW += (lines.last().isEmpty() ? 0 : space) + ww;
		lines.last().push_back(i);
	}
	while (lines.size() > maxLines)
		lines.removeFirst();
	if (anim) {
		QMap<int, double> keep;
		for (const auto &l : lines)
			if (!l.isEmpty() && anim->lineX.contains(l[0]))
				keep.insert(l[0], anim->lineX.value(l[0]));
		anim->lineX = keep;
	}

	QImage img(width, height, QImage::Format_ARGB32_Premultiplied);
	img.fill(Qt::transparent);
	if (all.isEmpty())
		return img;
	QPainter p(&img);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::TextAntialiasing);
	const QString box = settings.value("box").toString("box");
	const int boxA = settings.value("boxOpacity").toInt(65) * 255 / 100;
	const QColor color(settings.value("color").toString("#FFFFFF"));
	const QColor hi(settings.value("highlight").toString("#FFB000"));
	const bool outline = settings.value("outline").toBool(true);
	const bool highlight = settings.value("highlightWords").toBool(true);
	const int top = height - pad - lines.size() * lineH;
	if (box == "bar" && boxA > 0) {
		p.fillRect(QRect(0, top - pad / 2, width, height - top + pad / 2), QColor(0, 0, 0, boxA));
	}
	for (int li = 0; li < lines.size(); li++) {
		int w = 0;
		for (int k = 0; k < lines[li].size(); k++)
			w += (k ? space : 0) + fm.horizontalAdvance(all[lines[li][k]]);
		const int targetX = (width - w) / 2;
		double lx = targetX;
		if (anim && !lines[li].isEmpty()) {
			// Glide toward the centered spot (about 90 ms to settle most of the way).
			const int key = lines[li][0];
			auto it = anim->lineX.find(key);
			if (it == anim->lineX.end()) {
				anim->lineX.insert(key, targetX);
			} else {
				const double dt = double(std::max<qint64>(1, anim->now - anim->prev));
				const double k = 1.0 - std::exp(-dt / 70.0);
				lx = it.value() + (targetX - it.value()) * k;
				if (std::abs(targetX - lx) < 0.5)
					lx = targetX;
				else
					anim->moving = true;
				it.value() = lx;
			}
		}
		int x = int(std::lround(lx));
		const int y = top + li * lineH;
		if (box == "box" && boxA > 0 && w > 0) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, boxA));
			p.drawRoundedRect(QRect(x - pad / 2, y, w + pad, lineH), size / 6, size / 6);
		}
		for (int k = 0; k < lines[li].size(); k++) {
			const int idx = lines[li][k];
			const QString word = all[idx];
			const QColor c = highlight && idx >= highlightFrom ? hi : color;
			QPainterPath path;
			path.addText(x, y + (lineH + fm.ascent() - fm.descent()) / 2, f, word);
			// Pop: a new word grows from 55% with a little overshoot, and fades in.
			double scale = 1.0, alpha = 1.0;
			if (anim && idx < anim->born.size()) {
				const double t = double(anim->now - anim->born[idx]) / double(kPopMs);
				if (t < 1.0) {
					anim->moving = true;
					scale = 0.55 + 0.45 * PopScale(t);
					alpha = std::clamp(t * 2.5, 0.0, 1.0);
				}
			}
			p.save();
			if (scale != 1.0) {
				const QPointF c(x + fm.horizontalAdvance(word) / 2.0, y + lineH / 2.0);
				p.translate(c);
				p.scale(scale, scale);
				p.translate(-c);
			}
			p.setOpacity(alpha);
			if (outline) {
				p.setPen(QPen(QColor(0, 0, 0, 230), qMax(2.0, size / 11.0), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
				p.setBrush(Qt::NoBrush);
				p.drawPath(path);
			}
			p.setPen(Qt::NoPen);
			p.setBrush(c);
			p.drawPath(path);
			p.restore();
			x += fm.horizontalAdvance(word) + space;
		}
	}
	return img;
}


/* ---------------- a source's audio for the Hub ---------------- */
const char *MicKind()
{
#if defined(_WIN32)
	return "wasapi_input_capture";
#elif defined(__APPLE__)
	return "coreaudio_input_capture";
#else
	return "pulse_input_capture";
#endif
}

class AudioTap : public QObject {
public:
	AudioTap(const QString &id) : id(id)
	{
		timer.setInterval(250);
		connect(&timer, &QTimer::timeout, this, [this]() { Flush(); });
		timer.start();
	}
	~AudioTap() override { Detach(); }

	/* Empty name: the first mic (Mic/Aux) that's set up. "device:<id>": that microphone, opened privately
	 * (it isn't added to any scene or the mixer). Anything else: a source by name. Returns what's used. */
	QString Attach(const QString &want)
	{
		Detach();
		obs_source_t *src = nullptr;
		if (want.startsWith(QStringLiteral("device:"))) {
			OBSDataAutoRelease s = obs_data_create();
			obs_data_set_string(s, "device_id", want.mid(7).toUtf8().constData());
			owned = obs_source_create_private(MicKind(), "Coal Captions mic", s);
			src = owned ? obs_source_get_ref(owned) : nullptr;
		} else if (!want.isEmpty()) {
			src = obs_get_source_by_name(want.toUtf8().constData());
		} else {
			for (int c = 1; c <= 6 && !src; c++) {
				obs_source_t *s = obs_get_output_source(c);
				if (s && QString::fromUtf8(obs_source_get_unversioned_id(s)).contains("input_capture"))
					src = s;
				else
					obs_source_release(s);
			}
		}
		if (!src)
			return QString();
		obs_audio_info ai;
		obs_get_audio_info(&ai);
		rate = ai.samples_per_sec;
		channels = std::max(1, int(audio_output_get_channels(obs_get_audio())));
		const QString name = QString::fromUtf8(obs_source_get_name(src));
		weak = OBSWeakSourceAutoRelease(obs_source_get_weak_source(src));
		obs_source_add_audio_capture_callback(src, OnAudio, this);
		obs_source_release(src);
		return owned ? want : name;
	}

	void Detach()
	{
		if (weak) {
			OBSSourceAutoRelease src = obs_weak_source_get_source(weak);
			if (src)
				obs_source_remove_audio_capture_callback(src, OnAudio, this);
			weak = nullptr;
		}
		owned = nullptr; // closes a privately opened microphone
		std::lock_guard<std::mutex> g(lock);
		pending.clear();
	}

	bool Attached() const { return weak != nullptr; }
	QString want;

private:
	static void OnAudio(void *param, obs_source_t *, const struct audio_data *audio, bool muted)
	{
		auto *self = static_cast<AudioTap *>(param);
		if (!audio || !audio->frames || !self->rate)
			return;
		const double step = double(self->rate) / 16000.0;
		const int ch = self->channels;
		std::lock_guard<std::mutex> g(self->lock);
		for (uint32_t i = 0; i < audio->frames; i++) {
			float s = 0;
			if (!muted)
				for (int c = 0; c < ch; c++)
					if (audio->data[c])
						s += reinterpret_cast<const float *>(audio->data[c])[i];
			self->acc += s / ch;
			self->accN++;
			self->phase += 1.0;
			if (self->phase >= step) {
				self->phase -= step;
				const float v = float(self->acc / self->accN);
				self->pending.push_back(int16_t(std::lround(std::clamp(v, -1.f, 1.f) * 32767.f)));
				self->acc = 0;
				self->accN = 0;
			}
		}
		if (self->pending.size() > 16000 * 10)
			self->pending.erase(self->pending.begin(), self->pending.begin() + 16000 * 5);
	}

	void Flush()
	{
		if (!weak) {
			// The source may not exist yet when the Hub asks (Coal still loading): try again once a second.
			if (++ticks % 4 == 0)
				Attach(want);
			return;
		}
		std::vector<int16_t> out;
		{
			std::lock_guard<std::mutex> g(lock);
			out.swap(pending);
		}
		if (out.empty())
			return;
		const QByteArray raw(reinterpret_cast<const char *>(out.data()), int(out.size() * sizeof(int16_t)));
		CoalHubEmit(QStringLiteral("CoalAudio"), QJsonObject{{"id", id}, {"pcm", QString::fromLatin1(raw.toBase64())}});
	}

	QString id;
	QTimer timer;
	OBSWeakSourceAutoRelease weak;
	OBSSourceAutoRelease owned; // a microphone opened just for this tap
	std::mutex lock;
	std::vector<int16_t> pending;
	uint32_t rate = 48000;
	int channels = 2, accN = 0, ticks = 0;
	double phase = 0, acc = 0;
};

QHash<QString, AudioTap *> &Taps()
{
	static QHash<QString, AudioTap *> t;
	return t;
}

/* Redraws the captions about 60 times a second while words are popping in or a line is gliding, then rests. */
class CaptionAnimator : public QObject {
public:
	CaptionAnimator()
	{
		clock.start();
		timer.setTimerType(Qt::PreciseTimer);
		timer.setInterval(16);
		connect(&timer, &QTimer::timeout, this, [this]() { Frame(); });
	}
	void Set(const QJsonObject &s, const QStringList &w, int hi)
	{
		const qint64 now = clock.elapsed();
		QVector<qint64> born(w.size(), now);
		for (int i = 0; i < w.size() && i < words.size(); i++)
			if (w[i] == words[i])
				born[i] = anim.born.value(i, now);
		anim.born = born;
		style = s;
		words = w;
		highlightFrom = hi;
		Frame();
		if (!timer.isActive())
			timer.start();
	}

private:
	void Frame()
	{
		anim.prev = anim.now ? anim.now : clock.elapsed();
		anim.now = clock.elapsed();
		anim.moving = false;
		const QImage img = Draw(style, words, highlightFrom, &anim);
		{
			std::lock_guard<std::mutex> g(gShared.lock);
			gShared.image = img;
			gShared.version++;
		}
		if (!anim.moving)
			timer.stop();
	}
	QElapsedTimer clock;
	QTimer timer;
	DrawAnim anim;
	QJsonObject style;
	QStringList words;
	int highlightFrom = 0;
};

CaptionAnimator &Animator()
{
	static CaptionAnimator *a = new CaptionAnimator;
	return *a;
}

} // namespace

bool CoalCaptionsHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply)
{
	if (req == "coal.captionText") {
		QStringList words;
		for (const QJsonValue &v : d["words"].toArray())
			words << v.toString();
		Animator().Set(d["style"].toObject(), words, d["highlightFrom"].toInt());
		reply(true, {});
		return true;
	}
	if (req == "coal.audioTap") {
		const QString id = d["id"].toString(QStringLiteral("default"));
		if (!d["on"].toBool()) {
			delete Taps().take(id);
			reply(true, {});
			return true;
		}
		AudioTap *t = Taps().value(id);
		if (!t)
			Taps().insert(id, t = new AudioTap(id));
		t->want = d["source"].toString();
		reply(true, QJsonObject{{"source", t->Attach(t->want)}});
		return true;
	}
	if (req == "coal.audioInputs") {
		QJsonArray list;
		obs_enum_sources(
			[](void *p, obs_source_t *src) {
				if ((obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO) && obs_source_get_type(src) == OBS_SOURCE_TYPE_INPUT)
					static_cast<QJsonArray *>(p)->append(QString::fromUtf8(obs_source_get_name(src)));
				return true;
			},
			&list);
		// The PC's microphones too, so one can be picked without adding it to a scene.
		QJsonArray devices;
		if (obs_properties_t *props = obs_get_source_properties(MicKind())) {
			if (obs_property_t *p = obs_properties_get(props, "device_id")) {
				for (size_t i = 0; i < obs_property_list_item_count(p); i++) {
					const char *val = obs_property_list_item_string(p, i);
					const char *name = obs_property_list_item_name(p, i);
					if (val && *val && strcmp(val, "default") != 0)
						devices.append(QJsonObject{{"id", QString::fromUtf8(val)}, {"name", QString::fromUtf8(name ? name : val)}});
				}
			}
			obs_properties_destroy(props);
		}
		reply(true, QJsonObject{{"inputs", list}, {"devices", devices}});
		return true;
	}
	return false;
}

void CoalRegisterCaptionsSource()
{
	static bool done = false;
	if (done)
		return;
	done = true;
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.get_name = [](void *) -> const char * { return "Coal Captions"; };
	info.create = CsCreate;
	info.destroy = CsDestroy;
	info.get_width = CsWidth;
	info.get_height = CsHeight;
	info.video_render = CsRender;
	info.get_properties = CsProperties;
	info.icon_type = OBS_ICON_TYPE_TEXT;
	obs_register_source(&info);
}

void CoalRegisterHubApp(const QString &slug); // OBSBasic_CoalHub.cpp

void CoalRegisterCaptions()
{
	CoalRegisterHubApp(QString::fromUtf8(kSlug));
}
