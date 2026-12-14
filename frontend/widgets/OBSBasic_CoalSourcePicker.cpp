/******************************************************************************
    Coal: Add Source picker.

    Replaces OBS's source select dialog with one that sorts sources into
    categories (Capture, Audio, Images & Media, Text & Web, Coal Apps,
    Organize), searches by everyday words ("webcam", "mic"), and shows a
    live preview of the source you click: the real picture for cameras,
    screens and windows, and a moving level meter for audio.

    Adding goes through OBSBasicSourceSelect::CoalCreateNew/CoalAddExisting,
    so naming, scene setup and undo are the same as OBS's own dialog.

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

#include "OBSBasic.hpp"

#include <OBSApp.hpp>
#include <dialogs/OBSBasicSourceSelect.hpp>
#include <utility/display-helpers.hpp>
#include <utility/undo_stack.hpp>
#include <widgets/OBSQTDisplay.hpp>

#include <obs-frontend-api.h>
#include <qt-wrappers.hpp>

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QStackedWidget>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iterator>
#include <mutex>

// App Store apps that put something on screen (OBSBasic_CoalOverlays.cpp)
QList<QPair<QString, QString>> CoalSourceApps();
bool CoalAddAppSource(QWidget *parent, const QString &slug);

namespace {

/* ---------------------------------------------------------------------------
   Catalog: friendly names, descriptions and categories for the source types
   ------------------------------------------------------------------------- */

enum class Preview { Live, Audio, Card };

struct Category {
	const char *key;
	const char *title;
	const char *color;
	const char *icon; // source type whose icon stands for the category
};

const Category kCategories[] = {
	{"capture", "Capture", "#F2600F", "game_capture"},
	{"audio", "Audio", "#3DC48A", "wasapi_input_capture"},
	{"media", "Images & Media", "#4C9BFF", "image_source"},
	{"text", "Text & Web", "#C58BFF", "text_gdiplus"},
	{"coal", "Coal Apps", "#FFB020", "browser_source"},
	{"organize", "Organize", "#A89F98", "scene"},
	{"more", "More", "#A89F98", "browser_source"},
};

struct TypeInfo {
	const char *id; // unversioned id
	const char *cat;
	const char *name;
	const char *desc;
	const char *badge;
	const char *about;
	const char *good[3];
	const char *keywords;
	Preview preview;
	const char *cardText; // what the preview box says when there's nothing live to show
};

const TypeInfo kTypes[] = {
	{"game_capture", "capture", "Game Capture", "Your game, smooth and full speed", "MOST USED",
	 "Captures your game straight from the GPU, so it stays smooth and doesn't slow the game down. Coal picks the game you have open.",
	 {"Fullscreen and borderless games", "Best quality with the lowest lag", "Low CPU use while you play"},
	 "game gaming play fullscreen", Preview::Live, "Open your game and it shows here."},
	{"monitor_capture", "capture", "Display Capture", "A whole monitor", nullptr,
	 "Shows everything on one of your monitors, mouse included.",
	 {"Tutorials and desktop work", "Games Game Capture can't grab", "Showing several apps at once"},
	 "screen monitor desktop display", Preview::Live, "Pick a monitor next."},
	{"window_capture", "capture", "Window Capture", "One app or browser window", nullptr,
	 "Shows a single window, even when other windows are on top of it.",
	 {"Browsers, Discord and other apps", "Keeping private windows off stream", "Windowed and retro games"},
	 "window app browser chrome discord", Preview::Live, "Pick a window next."},
	{"dshow_input", "capture", "Webcam & Capture Card", "Cameras, Elgato, consoles", nullptr,
	 "Your webcam, a capture card (Elgato and others) or a console feed.",
	 {"Your face cam", "Consoles through a capture card", "A second camera angle"},
	 "webcam camera cam facecam elgato capture card console video device", Preview::Live,
	 "Plug in a camera and it shows here."},
	{"wasapi_input_capture", "audio", "Microphone", "Your mic or any input", nullptr,
	 "Adds a microphone or another audio input to this scene.",
	 {"A mic that isn't in the mixer yet", "Mixers and audio interfaces", "A second mic for a guest"},
	 "mic microphone voice input headset audio", Preview::Audio, nullptr},
	{"wasapi_output_capture", "audio", "Desktop Audio", "Everything you hear on PC", nullptr,
	 "Captures the sound coming out of a speaker or headset: games, music and alerts.",
	 {"Game and music sound", "A second output device", "Scenes with their own audio"},
	 "desktop audio sound speakers headphones output", Preview::Audio, nullptr},
	{"wasapi_process_output_capture", "audio", "App Audio", "Just one app, like Spotify", "BETA",
	 "Captures the sound of one app only, so it gets its own slider in the mixer.",
	 {"Spotify or music on its own slider", "Discord voice chat", "A game without your notifications"},
	 "app application audio spotify discord process music", Preview::Audio, nullptr},
	{"image_source", "media", "Image", "A logo, frame or picture", nullptr,
	 "Shows a picture from your PC: PNG, JPG, GIF and more.",
	 {"Logos and frames", "Starting Soon and BRB backgrounds", "Animated GIFs"},
	 "image picture png jpg gif logo photo", Preview::Card, "Pick a picture next and it shows here."},
	{"slideshow", "media", "Slideshow", "A folder of images on a loop", nullptr,
	 "Plays a set of pictures one after another, with a transition between them.",
	 {"Sponsor and social rotations", "Photo galleries", "Rules and info screens"},
	 "slideshow slides images photos gallery", Preview::Card, "Pick your pictures next."},
	{"ffmpeg_source", "media", "Video / Media", "Video or audio files", nullptr,
	 "Plays a video or audio file, once or on a loop.",
	 {"Intro and outro videos", "Background loops", "Sound effects"},
	 "video media mp4 mov movie file loop sound effect", Preview::Card, "Pick a video next and it plays here."},
	{"vlc_source", "media", "VLC Playlist", "A playlist of videos", nullptr,
	 "Plays a list of videos and music files in order.",
	 {"Music playlists", "Video rotations", "Intermission reels"},
	 "vlc playlist video music", Preview::Card, "Pick your files next."},
	{"color_source", "media", "Color", "A solid color block", nullptr,
	 "A block of one color you can size and place anywhere.",
	 {"Backgrounds", "Bars and boxes behind text", "Masking parts of the screen"},
	 "color colour solid background block", Preview::Live, nullptr},
	{"text_gdiplus", "text", "Text", "Titles, names, labels", nullptr,
	 "Words on screen in any font, size and color, with outlines and shadows.",
	 {"Titles and labels", "Your social handles", "Text read from a file"},
	 "text title label words font name", Preview::Card, "Type your text next."},
	{"browser_source", "text", "Browser", "Any web page or widget URL", nullptr,
	 "Shows a web page. Use it for widgets from other sites like StreamElements.",
	 {"Widgets from other sites", "Web pages and dashboards", "Your own HTML overlays"},
	 "browser web url page widget streamelements streamlabs html website", Preview::Card,
	 "Paste a link next and it shows here."},
	{"coal_captions", "coal", "Coal Captions", "Live subtitles of your voice", "COAL",
	 "Your words on screen as you say them, made on your PC.",
	 {"Viewers watching with the sound off", "Accessibility", "Clips that make sense muted"},
	 "captions subtitles cc speech words transcribe", Preview::Card, "Talk and your words show up here on stream."},
	{"scene", "organize", "Scene", "Put a scene inside this one", nullptr,
	 "Adds another scene as one source, so you can reuse a layout in many scenes.",
	 {"A webcam frame used in every scene", "Shared alerts and overlays", "Building layouts from parts"},
	 "scene nested reuse layout", Preview::Live, "Pick a scene below."},
};

/* The setting that says which device/window/monitor a type uses: shown as a picker under the preview. */
struct DeviceProp {
	const char *type;
	const char *key;
	const char *label;
	bool preferUnused; // pick a device you aren't already using (a camera can only be opened once)
};

const DeviceProp kDeviceProps[] = {
	{"dshow_input", "video_device_id", "DEVICE", true},
	{"window_capture", "window", "WINDOW", false},
	{"monitor_capture", "monitor_id", "MONITOR", false},
	{"wasapi_input_capture", "device_id", "MICROPHONE", false},
	{"wasapi_output_capture", "device_id", "OUTPUT DEVICE", false},
	{"wasapi_process_output_capture", "window", "APP", false},
};

const DeviceProp *FindDeviceProp(const QString &id)
{
	for (const DeviceProp &d : kDeviceProps)
		if (id == d.type)
			return &d;
	return nullptr;
}

/* (name, value) pairs of a list setting, e.g. every camera for video_device_id */
QList<QPair<QString, QString>> ListChoices(const QString &typeId, const char *key)
{
	QList<QPair<QString, QString>> out;
	const QByteArray id = typeId.toUtf8();
	const char *versioned = obs_get_latest_input_type_id(id.constData());
	if (!versioned)
		return out;
	obs_properties_t *props = obs_get_source_properties(versioned);
	if (!props)
		return out;
	obs_property_t *p = obs_properties_get(props, key);
	if (p && obs_property_get_type(p) == OBS_PROPERTY_LIST && obs_property_list_format(p) == OBS_COMBO_FORMAT_STRING) {
		const size_t n = obs_property_list_item_count(p);
		for (size_t i = 0; i < n; ++i) {
			const char *val = obs_property_list_item_string(p, i);
			const char *name = obs_property_list_item_name(p, i);
			if (val && *val && !obs_property_list_item_disabled(p, i))
				out << qMakePair(QString::fromUtf8(name ? name : val), QString::fromUtf8(val));
		}
	}
	obs_properties_destroy(props);
	return out;
}

QString SettingOf(obs_source_t *src, const char *key)
{
	OBSDataAutoRelease s = obs_source_get_settings(src);
	return QString::fromUtf8(obs_data_get_string(s, key));
}

const TypeInfo *FindType(const QString &id)
{
	for (const TypeInfo &t : kTypes)
		if (id == t.id)
			return &t;
	return nullptr;
}

const Category &FindCategory(const QString &key)
{
	for (const Category &c : kCategories)
		if (key == c.key)
			return c;
	return kCategories[std::size(kCategories) - 1];
}

QString ObsDisplayName(const char *unversioned)
{
	const char *name = obs_source_get_display_name(obs_get_latest_input_type_id(unversioned));
	return name ? QString::fromUtf8(name) : QString::fromUtf8(unversioned);
}

std::string FreeName(const QString &base)
{
	std::string name = base.toStdString();
	for (int n = 2;; ++n) {
		OBSSourceAutoRelease existing = obs_get_source_by_name(name.c_str());
		if (!existing)
			return name;
		name = base.toStdString() + " " + std::to_string(n);
	}
}

QPixmap Tinted(const QIcon &icon, int size, const QColor &color, qreal dpr)
{
	QPixmap pix = icon.pixmap(QSize(size, size), dpr);
	if (pix.isNull())
		return pix;
	QPixmap out(pix.size());
	out.setDevicePixelRatio(pix.devicePixelRatio());
	out.fill(Qt::transparent);
	QPainter p(&out);
	p.drawPixmap(0, 0, pix);
	p.setCompositionMode(QPainter::CompositionMode_SourceIn);
	p.fillRect(out.rect(), color);
	return out;
}

QFont Body(int px, int weight = QFont::Medium)
{
	QFont f(QStringLiteral("CoalBody"));
	f.setPixelSize(px);
	f.setWeight(QFont::Weight(weight));
	return f;
}

/* ---------------------------------------------------------------------------
   A tile in the grid
   ------------------------------------------------------------------------- */

enum class Kind { Type, App, Existing };

struct Item {
	Kind kind = Kind::Type;
	QString typeId; // unversioned id (Type and Existing)
	QString slug;   // Coal app (App)
	QString uuid;   // Existing
	QString name, desc, badge, keywords, cat;
	QIcon icon;
};

class Tile : public QAbstractButton {
public:
	Item item;
	QColor color;

	Tile(const Item &it, QWidget *parent) : QAbstractButton(parent), item(it)
	{
		color = QColor(FindCategory(it.cat).color);
		setCheckable(true);
		setCursor(Qt::PointingHandCursor);
		setMinimumSize(220, 56);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setToolTip(it.desc);
	}

	QSize sizeHint() const override { return QSize(260, 56); }

protected:
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }

	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		const bool hot = underMouse();
		p.fillRect(r, isChecked() ? QColor("#2A170C") : hot ? QColor("#261E19") : QColor("#1F1814"));
		p.setPen(QPen(isChecked() ? QColor("#F2600F") : hot ? QColor("#4A3B30") : QColor("#2C231D"),
			      isChecked() ? 2 : 1));
		p.drawRect(isChecked() ? r.adjusted(0.5, 0.5, -0.5, -0.5) : r);

		const QRectF box(10, (height() - 32) / 2.0, 32, 32);
		QColor fill = color;
		fill.setAlphaF(0.14);
		QColor edge = color;
		edge.setAlphaF(0.35);
		p.fillRect(box, fill);
		p.setPen(edge);
		p.drawRect(box);
		const QPixmap pm = Tinted(item.icon, 17, color, devicePixelRatioF());
		if (!pm.isNull())
			p.drawPixmap(QPointF(box.center().x() - 8.5, box.center().y() - 8.5), pm);

		const int tx = 54;
		QFont nameFont = Body(14, QFont::Bold);
		p.setFont(nameFont);
		p.setPen(QColor("#F4EEE9"));
		const QFontMetrics nfm(nameFont);
		const int nameW = std::min(nfm.horizontalAdvance(item.name), width() - tx - 12);
		const int top = height() / 2 - 17;
		p.drawText(QRect(tx, top, nameW, 18), Qt::AlignLeft | Qt::AlignVCenter,
			   nfm.elidedText(item.name, Qt::ElideRight, nameW));

		if (!item.badge.isEmpty() && tx + nameW + 70 < width()) {
			QFont bf = Body(10, QFont::Bold);
			bf.setLetterSpacing(QFont::AbsoluteSpacing, 1.0);
			const QFontMetrics bfm(bf);
			const bool coal = item.badge == "COAL";
			const bool beta = item.badge == "BETA";
			const QColor bc = beta ? QColor("#9A918A") : coal ? QColor("#FFB020") : QColor("#FF7A2E");
			const QRect br(tx + nameW + 8, top + 2, bfm.horizontalAdvance(item.badge) + 12, 15);
			QColor bfill = bc;
			bfill.setAlphaF(beta ? 0.0 : 0.18);
			p.fillRect(br, bfill);
			if (beta) {
				p.setPen(bc);
				p.drawRect(QRectF(br).adjusted(0.5, 0.5, -0.5, -0.5));
			}
			p.setFont(bf);
			p.setPen(bc);
			p.drawText(br, Qt::AlignCenter, item.badge);
		}

		QFont descFont = Body(12, QFont::Medium);
		p.setFont(descFont);
		p.setPen(QColor("#9A918A"));
		const QFontMetrics dfm(descFont);
		p.drawText(QRect(tx, top + 18, width() - tx - 12, 17), Qt::AlignLeft | Qt::AlignVCenter,
			   dfm.elidedText(item.desc, Qt::ElideRight, width() - tx - 12));
	}
};

/* A row in the left category list */
class NavRow : public QAbstractButton {
public:
	QIcon icon;
	QColor color;
	int count = 0;
	NavRow(const QString &text, const QIcon &ic, const QColor &c, QWidget *parent)
		: QAbstractButton(parent), icon(ic), color(c)
	{
		setText(text);
		setCheckable(true);
		setAutoExclusive(true);
		setCursor(Qt::PointingHandCursor);
		setFixedHeight(32);
	}
	QSize sizeHint() const override { return QSize(200, 32); }

protected:
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		if (isChecked()) {
			QColor bg("#6B2806");
			bg.setAlphaF(0.55);
			p.fillRect(rect(), bg);
			p.fillRect(QRect(0, 0, 3, height()), QColor("#F2600F"));
		} else if (underMouse()) {
			p.fillRect(rect(), QColor("#1C1613"));
		}
		const QPixmap pm = Tinted(icon, 16, isChecked() ? QColor("#FF7A2E") : color, devicePixelRatioF());
		if (!pm.isNull())
			p.drawPixmap(14, (height() - 16) / 2, pm);
		p.setFont(Body(14, isChecked() ? QFont::Bold : QFont::DemiBold));
		p.setPen(isChecked() ? QColor("#F4EEE9") : QColor("#D9D0C9"));
		p.drawText(QRect(40, 0, width() - 80, height()), Qt::AlignLeft | Qt::AlignVCenter, text());
		if (count > 0) {
			p.setFont(Body(13, QFont::DemiBold));
			p.setPen(isChecked() ? QColor("#FF7A2E") : QColor("#6E655E"));
			p.drawText(QRect(0, 0, width() - 12, height()), Qt::AlignRight | Qt::AlignVCenter,
				   QString::number(count));
		}
	}
};

/* A moving level meter for audio sources */
class LevelMeter : public QWidget {
public:
	std::atomic<float> level{-60.0f};
	std::atomic<float> peak{-60.0f};
	float shown = -60.0f;
	QString caption;

	explicit LevelMeter(QWidget *parent) : QWidget(parent)
	{
		auto *t = new QTimer(this);
		connect(t, &QTimer::timeout, this, [this]() {
			const float l = level.load();
			shown = l > shown ? l : std::max(l, shown - 1.5f); // quick attack, smooth fall
			update();
		});
		t->start(33);
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor("#0E0B09"));
		const int segs = 30;
		const int gap = 3;
		const int bw = width() - 40;
		const int segW = (bw - gap * (segs - 1)) / segs;
		const int barH = 26;
		const int x0 = (width() - (segW * segs + gap * (segs - 1))) / 2;
		const int y0 = height() / 2 - barH / 2 - 8;
		const float frac = std::clamp((shown + 60.0f) / 60.0f, 0.0f, 1.0f);
		const int lit = int(std::round(frac * segs));
		for (int i = 0; i < segs; ++i) {
			QColor c = i < segs * 0.66 ? QColor("#3DC48A") : i < segs * 0.86 ? QColor("#FFB020") : QColor("#F2503F");
			if (i >= lit)
				c.setAlphaF(0.13);
			p.fillRect(QRect(x0 + i * (segW + gap), y0, segW, barH), c);
		}
		p.setFont(Body(12, QFont::DemiBold));
		p.setPen(QColor("#9A918A"));
		p.drawText(QRect(0, y0 + barH + 10, width(), 18), Qt::AlignCenter, caption);
	}
};

/* What the preview box shows when there's nothing live (a picture to pick, text to type...) */
class PreviewCard : public QWidget {
public:
	QIcon icon;
	QColor color = QColor("#F2600F");
	QString text;
	explicit PreviewCard(QWidget *parent) : QWidget(parent) {}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		QLinearGradient g(rect().topLeft(), rect().bottomRight());
		QColor a = color;
		a.setAlphaF(0.22);
		g.setColorAt(0, a);
		g.setColorAt(1, QColor("#120D0A"));
		p.fillRect(rect(), g);
		const QRectF box(width() / 2.0 - 30, height() / 2.0 - 44, 60, 60);
		QColor f = color;
		f.setAlphaF(0.16);
		p.fillRect(box, f);
		QColor e = color;
		e.setAlphaF(0.5);
		p.setPen(e);
		p.drawRect(box);
		const QPixmap pm = Tinted(icon, 30, color, devicePixelRatioF());
		if (!pm.isNull())
			p.drawPixmap(QPointF(box.center().x() - 15, box.center().y() - 15), pm);
		p.setFont(Body(12, QFont::DemiBold));
		p.setPen(QColor("#CFC6BF"));
		p.drawText(QRect(12, int(box.bottom()) + 8, width() - 24, 34), Qt::AlignHCenter | Qt::TextWordWrap, text);
	}
};

const char *kStyle = R"(
#coalSourcePicker { background: #16120F; }
#coalSourcePicker QLabel { font-family: "CoalBody"; color: #D9D0C9; }
#coalSourcePicker #cspHeader { border-bottom: 1px solid #2A211B; }
#coalSourcePicker #cspTitle { font-family: "CoalDisplay"; font-size: 34px; color: #F4EEE9; letter-spacing: 1px; }
#coalSourcePicker #cspSceneNote { font-size: 14px; color: #9A918A; }
#coalSourcePicker #cspSearch { background: #0E0B09; border: 1px solid #33291F; color: #F4EEE9; font-family: "CoalBody";
  font-size: 14px; font-weight: 600; padding: 8px 12px; min-width: 340px; }
#coalSourcePicker #cspSearch:focus { border-color: #F2600F; }
#coalSourcePicker #cspNav { background: #110D0B; border-right: 1px solid #2A211B; }
#coalSourcePicker QLabel#cspSmall { font-size: 11px; font-weight: 700; color: #6E655E; letter-spacing: 1.8px; }
#coalSourcePicker #cspOlder { border: 1px dashed #2A211B; }
#coalSourcePicker #cspOlder QPushButton { background: transparent; border: none; color: #9A918A; text-align: left;
  font-family: "CoalBody"; font-size: 12px; font-weight: 600; padding: 2px 0; }
#coalSourcePicker #cspOlder QPushButton:hover { color: #F4EEE9; }
#coalSourcePicker QScrollArea, #coalSourcePicker #cspGrid { background: transparent; border: none; }
#coalSourcePicker QLabel#cspSection { font-family: "CoalDisplay"; font-size: 21px; color: #F4EEE9; letter-spacing: 1.5px; }
#coalSourcePicker QLabel#cspCount { font-size: 13px; font-weight: 700; color: #6E655E; }
#coalSourcePicker #cspRule { background: #2A211B; }
#coalSourcePicker QLabel#cspEmpty { font-size: 15px; color: #9A918A; }
#coalSourcePicker #cspDetails { background: #1A1512; border-left: 1px solid #2A211B; }
#coalSourcePicker #cspPreviewFrame { border: 1px solid rgba(242, 96, 15, 0.4); background: #0E0B09; }
#coalSourcePicker QLabel#cspPreviewNote { font-size: 11px; font-weight: 700; color: #6E655E; letter-spacing: 1.2px; }
#coalSourcePicker QLabel#cspName { font-family: "CoalDisplay"; font-size: 30px; color: #F4EEE9; letter-spacing: 1px; }
#coalSourcePicker QLabel#cspChip { font-size: 11px; font-weight: 700; letter-spacing: 1.2px; padding: 1px 7px; }
#coalSourcePicker QLabel#cspAbout { font-size: 14px; color: #CFC6BF; }
#coalSourcePicker QLabel#cspGood { font-size: 14px; font-weight: 600; color: #E2D9D2; }
#coalSourcePicker #cspNameEdit { background: #0E0B09; border: 1px solid #3A2F26; color: #F4EEE9; font-family: "CoalBody";
  font-size: 15px; font-weight: 600; padding: 7px 10px; }
#coalSourcePicker #cspNameEdit:focus { border-color: #F2600F; }
#coalSourcePicker #cspReuseRow { background: #1F1814; border: 1px solid #2C231D; }
#coalSourcePicker #cspReuseRow[current="true"] { border-color: #F2600F; }
#coalSourcePicker #cspReuseName { background: transparent; border: none; color: #F4EEE9; text-align: left;
  font-family: "CoalBody"; font-size: 14px; font-weight: 700; padding: 6px 4px; }
#coalSourcePicker #cspUse { background: transparent; border: 1px solid rgba(242, 96, 15, 0.7); color: #FF7A2E;
  font-family: "CoalBody"; font-size: 12px; font-weight: 700; letter-spacing: 1.2px; padding: 3px 10px; }
#coalSourcePicker #cspUse:hover { background: rgba(242, 96, 15, 0.18); }
#coalSourcePicker QComboBox#cspDevice { background: #0E0B09; border: 1px solid #3A2F26; color: #F4EEE9;
  font-family: "CoalBody"; font-size: 14px; font-weight: 600; padding: 6px 10px; }
#coalSourcePicker QComboBox#cspDevice:hover, #coalSourcePicker QComboBox#cspDevice:focus { border-color: #F2600F; }
#coalSourcePicker QComboBox#cspDevice QAbstractItemView { background: #1A1512; color: #F4EEE9; border: 1px solid #3A2F26;
  selection-background-color: #6B2806; font-family: "CoalBody"; font-size: 14px; }
#coalSourcePicker #cspFooter { background: #110D0B; border-top: 1px solid #2A211B; }
#coalSourcePicker QCheckBox { font-family: "CoalBody"; font-size: 14px; font-weight: 600; color: #D9D0C9; }
#coalSourcePicker QLabel#cspTip { font-size: 13px; color: #6E655E; }
#coalSourcePicker #cspCancel { background: transparent; border: 1px solid #3A2F26; color: #9A918A;
  font-family: "CoalDisplay"; font-size: 18px; letter-spacing: 1.2px; padding: 5px 18px; }
#coalSourcePicker #cspCancel:hover { color: #F4EEE9; border-color: #5A4A3D; }
#coalSourcePicker #cspAdd { background: #F2600F; border: none; color: #FFFFFF; font-family: "CoalDisplay";
  font-size: 18px; letter-spacing: 1.2px; padding: 6px 20px; }
#coalSourcePicker #cspAdd:hover { background: #FF7A2E; }
#coalSourcePicker #cspAdd:disabled { background: #3A2F26; color: #8A8079; }
)";

/* ---------------------------------------------------------------------------
   The dialog
   ------------------------------------------------------------------------- */

class CoalSourcePicker : public QDialog {
public:
	CoalSourcePicker(OBSBasic *main, undo_stack &undo) : QDialog(main), main(main), undo(undo)
	{
		setObjectName(QStringLiteral("coalSourcePicker"));
		setAttribute(Qt::WA_StyledBackground);
		setWindowTitle(QStringLiteral("Add Source"));
		setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
		setStyleSheet(QString::fromUtf8(kStyle));
		resize(1120, 720);
		setMinimumSize(900, 600);

		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(0, 0, 0, 0);
		root->setSpacing(0);
		root->addWidget(BuildHeader());

		auto *body = new QHBoxLayout();
		body->setContentsMargins(0, 0, 0, 0);
		body->setSpacing(0);
		body->addWidget(BuildNav());
		body->addWidget(BuildGrid(), 1);
		body->addWidget(BuildDetails());
		root->addLayout(body, 1);
		root->addWidget(BuildFooter());

		pvTimer = new QTimer(this);
		pvTimer->setSingleShot(true);
		pvTimer->setInterval(220);
		connect(pvTimer, &QTimer::timeout, this, [this]() { StartPreview(); });

		auto *find = new QShortcut(QKeySequence::Find, this);
		connect(find, &QShortcut::activated, this, [this]() { search->setFocus(); });

		BuildItems();
		ShowFilter(QStringLiteral("all"));
		if (!tiles.isEmpty())
			Select(tiles.first());
		App()->DisableHotkeys();
	}

	~CoalSourcePicker() override
	{
		StopPreview();
		if (display && display->GetDisplay())
			obs_display_remove_draw_callback(display->GetDisplay(), DrawPreview, this);
		App()->UpdateHotkeyFocusSetting();
	}

private:
	OBSBasic *main;
	undo_stack &undo;

	QLineEdit *search = nullptr;
	QVBoxLayout *gridLayout = nullptr;
	QScrollArea *gridScroll = nullptr;
	QLabel *emptyLabel = nullptr;
	QWidget *olderBox = nullptr;
	QVBoxLayout *olderList = nullptr;
	QList<NavRow *> navRows;
	QString filter = QStringLiteral("all");

	struct Section {
		QString key;
		QWidget *box;
		QLabel *count;
		QGridLayout *grid;
		QList<Tile *> tiles;
	};
	QList<Section> sections;
	Section recent;
	QList<Tile *> tiles;
	Tile *current = nullptr;

	// details
	QStackedWidget *pvStack = nullptr;
	OBSQTDisplay *display = nullptr;
	LevelMeter *meter = nullptr;
	PreviewCard *card = nullptr;
	QLabel *pvNote = nullptr;
	QWidget *deviceBox = nullptr;
	QLabel *deviceLabel = nullptr;
	QComboBox *deviceCombo = nullptr;
	const DeviceProp *deviceProp = nullptr;
	QLabel *nameLabel = nullptr;
	QLabel *chip1 = nullptr, *chip2 = nullptr;
	QLabel *about = nullptr;
	QWidget *goodBox = nullptr;
	QLabel *good[3] = {};
	QWidget *nameBox = nullptr;
	QLineEdit *nameEdit = nullptr;
	QWidget *reuseBox = nullptr;
	QLabel *reuseTitle = nullptr;
	QVBoxLayout *reuseList = nullptr;

	QCheckBox *visibleBox = nullptr;
	QPushButton *addButton = nullptr;

	// live preview
	QTimer *pvTimer = nullptr;
	std::mutex pvMutex;
	OBSSource pvSource;       // what the display draws (guarded by pvMutex)
	OBSSource pvShowing;      // source we called inc_showing on
	OBSSource pvTemp;         // a private source made just for the preview
	obs_volmeter_t *volmeter = nullptr;
	QString pvUuid;           // existing source the user picked in "reuse" (empty = automatic)

	/* ---------------- building ---------------- */

	QWidget *BuildHeader()
	{
		auto *w = new QWidget(this);
		w->setObjectName(QStringLiteral("cspHeader"));
		w->setAttribute(Qt::WA_StyledBackground);
		auto *h = new QHBoxLayout(w);
		h->setContentsMargins(28, 16, 24, 16);
		h->setSpacing(16);
		auto *col = new QVBoxLayout();
		col->setSpacing(0);
		auto *title = new QLabel(QStringLiteral("ADD SOURCE"), w);
		title->setObjectName(QStringLiteral("cspTitle"));
		col->addWidget(title);
		OBSSource scene = main->GetCurrentSceneSource();
		const QString sceneName = scene ? QString::fromUtf8(obs_source_get_name(scene)) : QString();
		auto *note = new QLabel(QStringLiteral("Adding to scene <span style='color:#F2600F'>&#9679;</span> "
						       "<b style='color:#FF7A2E'>%1</b>")
						.arg(sceneName.toHtmlEscaped()),
					w);
		note->setObjectName(QStringLiteral("cspSceneNote"));
		col->addWidget(note);
		h->addLayout(col);
		h->addStretch(1);
		search = new QLineEdit(w);
		search->setObjectName(QStringLiteral("cspSearch"));
		search->setPlaceholderText(QStringLiteral("Search sources: try \"webcam\", \"mic\" or \"chat\"   (Ctrl+F)"));
		search->setClearButtonEnabled(true);
		connect(search, &QLineEdit::textChanged, this, [this]() { ApplyFilter(); });
		h->addWidget(search);
		return w;
	}

	QWidget *BuildNav()
	{
		auto *w = new QWidget(this);
		w->setObjectName(QStringLiteral("cspNav"));
		w->setAttribute(Qt::WA_StyledBackground);
		w->setFixedWidth(232);
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(12, 14, 12, 14);
		v->setSpacing(2);
		auto small = [w, v](const QString &t) {
			auto *l = new QLabel(t, w);
			l->setObjectName(QStringLiteral("cspSmall"));
			l->setContentsMargins(12, 10, 0, 4);
			v->addWidget(l);
		};
		auto row = [this, w, v](const QString &key, const QString &title, const QIcon &icon, const QColor &c) {
			auto *r = new NavRow(title, icon, c, w);
			r->setProperty("key", key);
			connect(r, &QAbstractButton::clicked, this, [this, key]() { ShowFilter(key); });
			navRows << r;
			v->addWidget(r);
		};
		small(QStringLiteral("BROWSE"));
		row(QStringLiteral("all"), QStringLiteral("All sources"), main->GetSourceIcon("image_source"), QColor("#9A918A"));
		row(QStringLiteral("recent"), QStringLiteral("Recently added"), main->GetSceneIcon(), QColor("#9A918A"));
		small(QStringLiteral("CATEGORIES"));
		for (const Category &c : kCategories)
			row(QString::fromUtf8(c.key), QString::fromUtf8(c.title),
			    QString(c.icon) == "scene" ? main->GetSceneIcon() : main->GetSourceIcon(c.icon), QColor(c.color));
		v->addStretch(1);

		olderBox = new QWidget(w);
		olderBox->setObjectName(QStringLiteral("cspOlder"));
		olderBox->setAttribute(Qt::WA_StyledBackground);
		olderList = new QVBoxLayout(olderBox);
		olderList->setContentsMargins(12, 8, 12, 8);
		olderList->setSpacing(0);
		auto *ol = new QLabel(QStringLiteral("OLDER TYPES"), olderBox);
		ol->setObjectName(QStringLiteral("cspSmall"));
		olderList->addWidget(ol);
		v->addWidget(olderBox);
		return w;
	}

	QWidget *BuildGrid()
	{
		gridScroll = new QScrollArea(this);
		gridScroll->setWidgetResizable(true);
		gridScroll->setFrameShape(QFrame::NoFrame);
		gridScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		auto *inner = new QWidget(gridScroll);
		inner->setObjectName(QStringLiteral("cspGrid"));
		gridLayout = new QVBoxLayout(inner);
		gridLayout->setContentsMargins(24, 18, 24, 24);
		gridLayout->setSpacing(18);
		emptyLabel = new QLabel(inner);
		emptyLabel->setObjectName(QStringLiteral("cspEmpty"));
		emptyLabel->setAlignment(Qt::AlignCenter);
		emptyLabel->setWordWrap(true);
		emptyLabel->hide();
		gridLayout->addWidget(emptyLabel);
		gridLayout->addStretch(1); // sections go in above the empty note and this stretch
		gridScroll->setWidget(inner);
		gridScroll->viewport()->setAutoFillBackground(false);
		inner->setAutoFillBackground(false);
		return gridScroll;
	}

	QWidget *BuildDetails()
	{
		auto *scroll = new QScrollArea(this);
		scroll->setObjectName(QStringLiteral("cspDetails"));
		scroll->setFixedWidth(316);
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		auto *w = new QWidget(scroll);
		w->setObjectName(QStringLiteral("cspDetailsInner"));
		w->setStyleSheet(QStringLiteral("#cspDetailsInner { background: #1A1512; }"));
		auto *v = new QVBoxLayout(w);
		v->setContentsMargins(20, 18, 20, 18);
		v->setSpacing(12);

		auto *frame = new QWidget(w);
		frame->setObjectName(QStringLiteral("cspPreviewFrame"));
		frame->setAttribute(Qt::WA_StyledBackground);
		frame->setFixedHeight(156);
		auto *fl = new QVBoxLayout(frame);
		fl->setContentsMargins(1, 1, 1, 1);
		pvStack = new QStackedWidget(frame);
		display = new OBSQTDisplay(pvStack);
		display->SetDisplayBackgroundColor(QColor("#0E0B09"));
		connect(display, &OBSQTDisplay::DisplayCreated, this,
			[this]() {
				obs_display_remove_draw_callback(display->GetDisplay(), DrawPreview, this);
				obs_display_add_draw_callback(display->GetDisplay(), DrawPreview, this);
			});
		meter = new LevelMeter(pvStack);
		card = new PreviewCard(pvStack);
		pvStack->addWidget(display);
		pvStack->addWidget(meter);
		pvStack->addWidget(card);
		pvStack->setCurrentWidget(card);
		fl->addWidget(pvStack);
		v->addWidget(frame);
		pvNote = new QLabel(w);
		pvNote->setObjectName(QStringLiteral("cspPreviewNote"));
		v->addWidget(pvNote);

		// Which camera / window / monitor / mic: switching it switches the preview, and it's what gets added.
		deviceBox = new QWidget(w);
		auto *dv = new QVBoxLayout(deviceBox);
		dv->setContentsMargins(0, 0, 0, 4);
		dv->setSpacing(5);
		deviceLabel = new QLabel(deviceBox);
		deviceLabel->setObjectName(QStringLiteral("cspSmall"));
		dv->addWidget(deviceLabel);
		deviceCombo = new QComboBox(deviceBox);
		deviceCombo->setObjectName(QStringLiteral("cspDevice"));
		deviceCombo->setCursor(Qt::PointingHandCursor);
		deviceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		deviceCombo->setMinimumContentsLength(18);
		connect(deviceCombo, &QComboBox::currentIndexChanged, this, [this]() {
			pvUuid.clear();
			MarkReuseRow();
			StopPreview();
			ShowPreviewPlaceholder();
			pvTimer->start();
		});
		dv->addWidget(deviceCombo);
		deviceBox->hide();
		v->addWidget(deviceBox);

		nameLabel = new QLabel(w);
		nameLabel->setObjectName(QStringLiteral("cspName"));
		nameLabel->setWordWrap(true);
		v->addWidget(nameLabel);
		auto *chips = new QHBoxLayout();
		chips->setSpacing(6);
		chip1 = new QLabel(w);
		chip2 = new QLabel(w);
		for (QLabel *c : {chip1, chip2}) {
			c->setObjectName(QStringLiteral("cspChip"));
			chips->addWidget(c);
		}
		chips->addStretch(1);
		v->addLayout(chips);
		about = new QLabel(w);
		about->setObjectName(QStringLiteral("cspAbout"));
		about->setWordWrap(true);
		v->addWidget(about);

		goodBox = new QWidget(w);
		auto *gv = new QVBoxLayout(goodBox);
		gv->setContentsMargins(0, 2, 0, 0);
		gv->setSpacing(5);
		auto *gl = new QLabel(QStringLiteral("GOOD FOR"), goodBox);
		gl->setObjectName(QStringLiteral("cspSmall"));
		gv->addWidget(gl);
		for (QLabel *&g : good) {
			g = new QLabel(goodBox);
			g->setObjectName(QStringLiteral("cspGood"));
			g->setTextFormat(Qt::RichText);
			gv->addWidget(g);
		}
		v->addWidget(goodBox);

		nameBox = new QWidget(w);
		auto *nv = new QVBoxLayout(nameBox);
		nv->setContentsMargins(0, 2, 0, 0);
		nv->setSpacing(5);
		auto *nl = new QLabel(QStringLiteral("NAME"), nameBox);
		nl->setObjectName(QStringLiteral("cspSmall"));
		nv->addWidget(nl);
		nameEdit = new QLineEdit(nameBox);
		nameEdit->setObjectName(QStringLiteral("cspNameEdit"));
		connect(nameEdit, &QLineEdit::returnPressed, this, [this]() { AddCurrent(); });
		nv->addWidget(nameEdit);
		v->addWidget(nameBox);

		reuseBox = new QWidget(w);
		auto *rv = new QVBoxLayout(reuseBox);
		rv->setContentsMargins(0, 2, 0, 0);
		rv->setSpacing(5);
		reuseTitle = new QLabel(QStringLiteral("OR REUSE ONE YOU HAVE"), reuseBox);
		reuseTitle->setObjectName(QStringLiteral("cspSmall"));
		rv->addWidget(reuseTitle);
		reuseList = new QVBoxLayout();
		reuseList->setSpacing(6);
		rv->addLayout(reuseList);
		v->addWidget(reuseBox);
		v->addStretch(1);
		scroll->setWidget(w);
		return scroll;
	}

	QWidget *BuildFooter()
	{
		auto *w = new QWidget(this);
		w->setObjectName(QStringLiteral("cspFooter"));
		w->setAttribute(Qt::WA_StyledBackground);
		auto *h = new QHBoxLayout(w);
		h->setContentsMargins(24, 10, 20, 10);
		h->setSpacing(14);
		visibleBox = new QCheckBox(QStringLiteral("Show it right away"), w);
		visibleBox->setChecked(true);
		visibleBox->setCursor(Qt::PointingHandCursor);
		h->addWidget(visibleBox);
		h->addStretch(1);
		auto *tip = new QLabel(QStringLiteral("Tip: double-click a source to add it"), w);
		tip->setObjectName(QStringLiteral("cspTip"));
		h->addWidget(tip);
		auto *cancel = new QPushButton(QStringLiteral("CANCEL"), w);
		cancel->setObjectName(QStringLiteral("cspCancel"));
		cancel->setCursor(Qt::PointingHandCursor);
		connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
		h->addWidget(cancel);
		addButton = new QPushButton(w);
		addButton->setObjectName(QStringLiteral("cspAdd"));
		addButton->setCursor(Qt::PointingHandCursor);
		addButton->setDefault(true);
		connect(addButton, &QPushButton::clicked, this, [this]() { AddCurrent(); });
		h->addWidget(addButton);
		return w;
	}

	/* ---------------- items ---------------- */

	Section MakeSection(const QString &key, const QString &title, const QColor &color)
	{
		Section s;
		s.key = key;
		s.box = new QWidget(gridScroll->widget());
		auto *v = new QVBoxLayout(s.box);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(8);
		auto *h = new QHBoxLayout();
		h->setSpacing(10);
		auto *bar = new QWidget(s.box);
		bar->setFixedSize(4, 16);
		bar->setStyleSheet(QStringLiteral("background: %1;").arg(color.name()));
		h->addWidget(bar, 0, Qt::AlignVCenter);
		auto *t = new QLabel(title.toUpper(), s.box);
		t->setObjectName(QStringLiteral("cspSection"));
		h->addWidget(t);
		s.count = new QLabel(s.box);
		s.count->setObjectName(QStringLiteral("cspCount"));
		h->addWidget(s.count);
		auto *rule = new QWidget(s.box);
		rule->setObjectName(QStringLiteral("cspRule"));
		rule->setAttribute(Qt::WA_StyledBackground);
		rule->setFixedHeight(1);
		h->addWidget(rule, 1, Qt::AlignVCenter);
		v->addLayout(h);
		s.grid = new QGridLayout();
		s.grid->setHorizontalSpacing(8);
		s.grid->setVerticalSpacing(8);
		s.grid->setColumnStretch(0, 1);
		s.grid->setColumnStretch(1, 1);
		v->addLayout(s.grid);
		gridLayout->insertWidget(gridLayout->count() - 2, s.box);
		return s;
	}

	Tile *AddTile(Section &s, const Item &it)
	{
		auto *t = new Tile(it, s.box);
		connect(t, &QAbstractButton::clicked, this, [this, t]() { Select(t); });
		t->installEventFilter(this);
		s.tiles << t;
		tiles << t;
		return t;
	}

	void BuildItems()
	{
		// Source types this build of Coal has, in catalog order, then anything a plugin added.
		QStringList available;
		QStringList deprecated;
		size_t idx = 0;
		const char *type = nullptr;
		const char *unversioned = nullptr;
		while (obs_enum_input_types2(idx++, &type, &unversioned)) {
			const uint32_t caps = obs_get_source_output_flags(type);
			if (caps & OBS_SOURCE_CAP_DISABLED)
				continue;
			if (caps & OBS_SOURCE_DEPRECATED) {
				deprecated << QString::fromUtf8(unversioned);
				continue;
			}
			if (!available.contains(QString::fromUtf8(unversioned)))
				available << QString::fromUtf8(unversioned);
		}
		available << QStringLiteral("scene");

		for (const Category &c : kCategories) {
			Section s = MakeSection(QString::fromUtf8(c.key), QString::fromUtf8(c.title), QColor(c.color));
			const QString key = QString::fromUtf8(c.key);
			for (const TypeInfo &t : kTypes) {
				if (key != t.cat || !available.contains(QString::fromUtf8(t.id)))
					continue;
				Item it;
				it.typeId = QString::fromUtf8(t.id);
				it.name = QString::fromUtf8(t.name);
				it.desc = QString::fromUtf8(t.desc);
				it.badge = t.badge ? QString::fromUtf8(t.badge) : QString();
				it.keywords = QString::fromUtf8(t.keywords);
				it.cat = key;
				it.icon = it.typeId == "scene" ? main->GetSceneIcon() : main->GetSourceIcon(t.id);
				AddTile(s, it);
			}
			if (key == "coal") {
				for (const auto &app : CoalSourceApps()) {
					Item it;
					it.kind = Kind::App;
					it.slug = app.first;
					it.name = app.second;
					it.desc = QStringLiteral("From your App Store apps");
					it.badge = QStringLiteral("COAL");
					it.keywords = app.second + QStringLiteral(" widget app timer");
					it.cat = key;
					it.icon = main->GetSourceIcon("browser_source");
					AddTile(s, it);
				}
			}
			if (key == "more") {
				for (const QString &id : available) {
					if (FindType(id))
						continue;
					const QByteArray idUtf8 = id.toUtf8();
					Item it;
					it.typeId = id;
					it.name = ObsDisplayName(idUtf8.constData());
					it.desc = QStringLiteral("Added by a plugin");
					it.keywords = id;
					it.cat = key;
					it.icon = main->GetSourceIcon(idUtf8.constData());
					AddTile(s, it);
				}
			}
			sections << s;
		}

		// Older (deprecated) types: small links at the bottom of the left list
		for (const QString &id : deprecated) {
			auto *b = new QPushButton(ObsDisplayName(id.toUtf8().constData()), olderBox);
			b->setCursor(Qt::PointingHandCursor);
			b->setToolTip(QStringLiteral("Kept for old setups. Click to add one."));
			connect(b, &QPushButton::clicked, this, [this, id]() {
				Item it;
				it.typeId = id;
				it.name = ObsDisplayName(id.toUtf8().constData());
				it.desc = QStringLiteral("Older type, kept for old setups");
				it.cat = QStringLiteral("more");
				it.icon = main->GetSourceIcon(id.toUtf8().constData());
				ShowFilter(QStringLiteral("all"));
				AddNew(it);
			});
			olderList->addWidget(b);
		}
		olderBox->setVisible(!deprecated.isEmpty());

		// Recently added: the sources you already have, newest first
		recent = MakeSection(QStringLiteral("recent"), QStringLiteral("Recently added"), QColor("#9A918A"));
		QList<OBSSource> existing = AllExisting();
		std::reverse(existing.begin(), existing.end());
		int n = 0;
		for (const OBSSource &src : existing) {
			const QString id = QString::fromUtf8(obs_source_get_unversioned_id(src));
			if (id == "scene" || id == "group")
				continue;
			const TypeInfo *t = FindType(id);
			Item it;
			it.kind = Kind::Existing;
			it.uuid = QString::fromUtf8(obs_source_get_uuid(src));
			it.typeId = id;
			it.name = QString::fromUtf8(obs_source_get_name(src));
			it.desc = t ? QString::fromUtf8(t->name) : ObsDisplayName(obs_source_get_unversioned_id(src));
			it.keywords = it.desc;
			it.cat = t ? QString::fromUtf8(t->cat) : QStringLiteral("more");
			it.icon = main->GetSourceIcon(obs_source_get_unversioned_id(src));
			AddTile(recent, it);
			if (++n >= 16)
				break;
		}

		for (NavRow *r : navRows) {
			const QString key = r->property("key").toString();
			if (key == "all")
				r->count = std::count_if(tiles.begin(), tiles.end(),
							 [](Tile *t) { return t->item.kind != Kind::Existing; });
			else if (key == "recent")
				r->count = recent.tiles.size();
			else
				for (const Section &s : sections)
					if (s.key == key)
						r->count = s.tiles.size();
			r->setVisible(r->count > 0 || key == "all" || key == "recent");
		}
	}

	static QList<OBSSource> AllExisting()
	{
		QList<OBSSource> out;
		obs_enum_sources(
			[](void *data, obs_source_t *src) {
				static_cast<QList<OBSSource> *>(data)->append(OBSSource(src));
				return true;
			},
			&out);
		return out;
	}

	QList<OBSSource> ExistingOfType(const QString &id)
	{
		QList<OBSSource> out;
		if (id == "scene") {
			OBSSource cur = main->GetCurrentSceneSource();
			struct obs_frontend_source_list list = {};
			obs_frontend_get_scenes(&list);
			for (size_t i = 0; i < list.sources.num; ++i)
				if (list.sources.array[i] != cur.Get())
					out << OBSSource(list.sources.array[i]);
			obs_frontend_source_list_free(&list);
			return out;
		}
		for (const OBSSource &src : AllExisting())
			if (id == QString::fromUtf8(obs_source_get_unversioned_id(src)) && !obs_source_removed(src))
				out << src;
		return out;
	}

	/* ---------------- filtering ---------------- */

	void ShowFilter(const QString &key)
	{
		filter = key;
		for (NavRow *r : navRows) {
			QSignalBlocker b(r);
			r->setChecked(r->property("key").toString() == key);
			r->update();
		}
		ApplyFilter();
		gridScroll->verticalScrollBar()->setValue(0);
	}

	void ApplyFilter()
	{
		const QStringList words = search->text().simplified().toLower().split(' ', Qt::SkipEmptyParts);
		auto matches = [&words](const Item &it) {
			const QString hay = (it.name + " " + it.desc + " " + it.keywords).toLower();
			return std::all_of(words.begin(), words.end(), [&hay](const QString &w) { return hay.contains(w); });
		};
		int shownSections = 0;
		auto layoutSection = [&](Section &s, bool sectionOn) {
			while (s.grid->count())
				delete s.grid->takeAt(0); // the tile itself stays
			int n = 0;
			for (Tile *t : s.tiles) {
				const bool on = sectionOn && matches(t->item);
				t->setVisible(on);
				if (on) {
					s.grid->addWidget(t, n / 2, n % 2);
					++n;
				}
			}
			s.count->setText(QString::number(n));
			s.box->setVisible(n > 0);
			if (n > 0)
				++shownSections;
		};
		const bool searching = !words.isEmpty();
		layoutSection(recent, filter == "recent" && !searching);
		for (Section &s : sections)
			layoutSection(s, searching || filter == "all" || filter == s.key);
		if (shownSections == 0) {
			emptyLabel->setText(searching ? QStringLiteral("Nothing matches \"%1\".\nTry \"camera\", \"screen\", "
								       "\"mic\" or \"image\".")
								.arg(search->text().simplified())
						      : QStringLiteral("Nothing here yet."));
			emptyLabel->show();
		} else {
			emptyLabel->hide();
		}
	}

	/* ---------------- selecting & details ---------------- */

	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (e->type() == QEvent::MouseButtonDblClick) {
			if (auto *t = dynamic_cast<Tile *>(o)) {
				Select(t);
				AddCurrent();
				return true;
			}
		}
		return QDialog::eventFilter(o, e);
	}

	void Select(Tile *t)
	{
		for (Tile *other : tiles)
			if (other != t && other->isChecked())
				other->setChecked(false);
		t->setChecked(true);
		current = t;
		pvUuid.clear();
		FillDetails();
		StopPreview();
		ShowPreviewPlaceholder();
		pvTimer->start();
	}

	static QString ChipStyle(const QColor &c)
	{
		return QStringLiteral("border: 1px solid rgba(%1,%2,%3,0.6); color: %4;")
			.arg(c.red())
			.arg(c.green())
			.arg(c.blue())
			.arg(c.name());
	}

	void FillDetails()
	{
		const Item &it = current->item;
		const TypeInfo *t = FindType(it.typeId);
		const Category &cat = FindCategory(it.cat);
		const QColor color(cat.color);

		nameLabel->setText(it.name.toUpper());
		chip1->setText(QString::fromUtf8(cat.title).toUpper());
		chip1->setStyleSheet(ChipStyle(color));
		const QString second = it.kind == Kind::Existing ? QStringLiteral("IN YOUR COLLECTION") : it.badge;
		chip2->setText(second);
		chip2->setStyleSheet(ChipStyle(QColor("#9A918A")));
		chip2->setVisible(!second.isEmpty());

		if (it.kind == Kind::Existing) {
			about->setText(QStringLiteral("A %1 you already have. Adding it here uses the same source, so "
						      "changes to it show in every scene it's in.")
					       .arg(it.desc));
		} else if (it.kind == Kind::App) {
			about->setText(QStringLiteral("Adds an on-screen part of %1. You pick which one next.").arg(it.name));
		} else {
			about->setText(t ? QString::fromUtf8(t->about)
					 : QStringLiteral("A source added by a plugin: %1.").arg(it.name));
		}

		const bool showGood = t && it.kind == Kind::Type;
		goodBox->setVisible(showGood);
		if (showGood)
			for (int i = 0; i < 3; ++i)
				good[i]->setText(QStringLiteral("<span style='color:#FF7A2E'>&#10003;</span>&nbsp; %1")
							 .arg(QString::fromUtf8(t->good[i]).toHtmlEscaped()));

		const bool isScene = it.typeId == "scene" && it.kind == Kind::Type;
		const bool canName = it.kind == Kind::Type && !isScene;
		nameBox->setVisible(canName);
		if (canName)
			nameEdit->setText(QString::fromStdString(FreeName(it.name)));

		FillDevices();
		FillReuse(isScene);

		OBSSource scene = main->GetCurrentSceneSource();
		QString sceneName = scene ? QString::fromUtf8(obs_source_get_name(scene)) : QStringLiteral("scene");
		if (sceneName.size() > 14)
			sceneName = sceneName.left(13) + QStringLiteral("…");
		addButton->setEnabled(!isScene);
		addButton->setText(isScene ? QStringLiteral("PICK A SCENE BELOW")
					   : QStringLiteral("+  ADD TO %1").arg(sceneName.toUpper()));
	}

	void FillDevices()
	{
		QSignalBlocker block(deviceCombo);
		deviceCombo->clear();
		const Item &it = current->item;
		deviceProp = it.kind == Kind::Type ? FindDeviceProp(it.typeId) : nullptr;
		const QList<QPair<QString, QString>> choices = deviceProp ? ListChoices(it.typeId, deviceProp->key)
									  : QList<QPair<QString, QString>>();
		if (choices.isEmpty()) {
			deviceProp = nullptr;
			deviceBox->hide();
			return;
		}
		QStringList used;
		for (const OBSSource &src : ExistingOfType(it.typeId))
			used << SettingOf(src, deviceProp->key);
		int pick = 0;
		for (int i = 0; i < choices.size(); ++i) {
			deviceCombo->addItem(choices[i].first, choices[i].second);
			deviceCombo->setItemData(i, choices[i].first, Qt::ToolTipRole);
		}
		if (deviceProp->preferUnused)
			for (int i = 0; i < choices.size(); ++i)
				if (!used.contains(choices[i].second)) {
					pick = i;
					break;
				}
		deviceCombo->setCurrentIndex(pick);
		deviceLabel->setText(QString::fromUtf8(deviceProp->label));
		deviceBox->show();
	}

	OBSData ChosenSettings()
	{
		if (!deviceProp || !deviceBox->isVisible() || deviceCombo->currentIndex() < 0)
			return nullptr;
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, deviceProp->key, deviceCombo->currentData().toString().toUtf8().constData());
		return OBSData(s.Get());
	}

	void FillReuse(bool isScene)
	{
		while (QLayoutItem *li = reuseList->takeAt(0)) {
			if (li->widget())
				li->widget()->deleteLater();
			delete li;
		}
		const Item &it = current->item;
		if (it.kind != Kind::Type) {
			reuseBox->hide();
			return;
		}
		const QList<OBSSource> have = ExistingOfType(it.typeId);
		reuseBox->setVisible(!have.isEmpty() || isScene);
		reuseTitle->setText(isScene ? QStringLiteral("YOUR SCENES") : QStringLiteral("OR REUSE ONE YOU HAVE"));
		if (have.isEmpty()) {
			auto *l = new QLabel(QStringLiteral("You only have this scene."), reuseBox);
			l->setObjectName(QStringLiteral("cspTip"));
			reuseList->addWidget(l);
			return;
		}
		int shown = 0;
		for (const OBSSource &src : have) {
			if (++shown > 6)
				break;
			const QString uuid = QString::fromUtf8(obs_source_get_uuid(src));
			auto *row = new QWidget(reuseBox);
			row->setObjectName(QStringLiteral("cspReuseRow"));
			row->setAttribute(Qt::WA_StyledBackground);
			row->setProperty("uuid", uuid);
			auto *h = new QHBoxLayout(row);
			h->setContentsMargins(8, 2, 6, 2);
			h->setSpacing(6);
			auto *icon = new QLabel(row);
			icon->setPixmap(Tinted(current->item.icon, 15, current->color, devicePixelRatioF()));
			h->addWidget(icon);
			auto *name = new QPushButton(QString::fromUtf8(obs_source_get_name(src)), row);
			name->setObjectName(QStringLiteral("cspReuseName"));
			name->setCursor(Qt::PointingHandCursor);
			name->setToolTip(QStringLiteral("Preview this one"));
			connect(name, &QPushButton::clicked, this, [this, uuid]() {
				pvUuid = uuid;
				MarkReuseRow();
				StopPreview();
				StartPreview();
			});
			h->addWidget(name, 1);
			auto *use = new QPushButton(QStringLiteral("USE"), row);
			use->setObjectName(QStringLiteral("cspUse"));
			use->setCursor(Qt::PointingHandCursor);
			use->setToolTip(QStringLiteral("Add this one to the scene"));
			connect(use, &QPushButton::clicked, this, [this, uuid]() { AddExisting(uuid); });
			h->addWidget(use);
			reuseList->addWidget(row);
		}
	}

	void MarkReuseRow()
	{
		for (int i = 0; i < reuseList->count(); ++i) {
			QWidget *w = reuseList->itemAt(i)->widget();
			if (!w)
				continue;
			w->setProperty("current", w->property("uuid").toString() == pvUuid);
			w->style()->unpolish(w);
			w->style()->polish(w);
		}
	}

	/* ---------------- live preview ---------------- */

	static void DrawPreview(void *data, uint32_t cx, uint32_t cy)
	{
		auto *self = static_cast<CoalSourcePicker *>(data);
		OBSSource src;
		{
			std::lock_guard<std::mutex> lock(self->pvMutex);
			src = self->pvSource;
		}
		if (!src)
			return;
		const uint32_t sourceCX = std::max(obs_source_get_width(src), 1u);
		const uint32_t sourceCY = std::max(obs_source_get_height(src), 1u);
		int x, y;
		float scale;
		GetScaleAndCenterPos(sourceCX, sourceCY, cx, cy, x, y, scale);
		const int newCX = int(scale * float(sourceCX));
		const int newCY = int(scale * float(sourceCY));
		gs_viewport_push();
		gs_projection_push();
		const bool previous = gs_set_linear_srgb(true);
		gs_ortho(0.0f, float(sourceCX), 0.0f, float(sourceCY), -100.0f, 100.0f);
		gs_set_viewport(x, y, newCX, newCY);
		obs_source_video_render(src);
		gs_set_linear_srgb(previous);
		gs_projection_pop();
		gs_viewport_pop();
	}

	static void MeterUpdated(void *data, const float magnitude[MAX_AUDIO_CHANNELS],
				 const float peak[MAX_AUDIO_CHANNELS], const float[MAX_AUDIO_CHANNELS])
	{
		auto *m = static_cast<LevelMeter *>(data);
		float mag = -60.0f, pk = -60.0f;
		for (int i = 0; i < MAX_AUDIO_CHANNELS; ++i) {
			if (std::isfinite(magnitude[i]))
				mag = std::max(mag, magnitude[i]);
			if (std::isfinite(peak[i]))
				pk = std::max(pk, peak[i]);
		}
		m->level.store(pk);
		m->peak.store(mag);
	}

	void ShowPreviewPlaceholder()
	{
		const Item &it = current->item;
		const TypeInfo *t = FindType(it.typeId);
		card->icon = it.icon;
		card->color = current->color;
		card->text = t && t->cardText ? QString::fromUtf8(t->cardText) : QString();
		if (t && t->preview == Preview::Live && it.kind == Kind::Type)
			card->text = QStringLiteral("Starting preview…");
		card->update();
		pvStack->setCurrentWidget(card);
		pvNote->setText(QStringLiteral("PREVIEW"));
	}

	/* A private copy of the source with sensible picks (first camera, first window) just for the preview. */
	static OBSSource MakeTempSource(const QString &typeId, obs_data_t *chosen = nullptr)
	{
		const QByteArray id = typeId.toUtf8();
		const char *versioned = obs_get_latest_input_type_id(id.constData());
		if (!versioned)
			return nullptr;
		OBSDataAutoRelease settings = obs_data_create();
		obs_properties_t *props = obs_get_source_properties(versioned);
		if (props) {
			for (const char *key : {"video_device_id", "window", "monitor_id"}) {
				obs_property_t *p = obs_properties_get(props, key);
				if (!p || obs_property_get_type(p) != OBS_PROPERTY_LIST ||
				    obs_property_list_format(p) != OBS_COMBO_FORMAT_STRING)
					continue;
				const size_t n = obs_property_list_item_count(p);
				for (size_t i = 0; i < n; ++i) {
					const char *val = obs_property_list_item_string(p, i);
					if (val && *val && !obs_property_list_item_disabled(p, i)) {
						obs_data_set_string(settings, key, val);
						break;
					}
				}
			}
			obs_properties_destroy(props);
		}
		if (typeId == "color_source")
			obs_data_set_int(settings, "color", 0xFF0F60F2); // Coal orange (ABGR)
		if (chosen)
			obs_data_apply(settings, chosen);
		OBSSourceAutoRelease src = obs_source_create_private(versioned, "Coal preview", settings);
		return OBSSource(src.Get());
	}

	void StartPreview()
	{
		if (!current)
			return;
		const Item &it = current->item;
		const TypeInfo *t = FindType(it.typeId);

		// Which source to show: one the user picked under "reuse", the existing source itself,
		// the first one of this type they already have, or a private copy made just for the preview.
		OBSSource src;
		QString from;
		if (!pvUuid.isEmpty()) {
			OBSSourceAutoRelease s = obs_get_source_by_uuid(pvUuid.toUtf8().constData());
			src = s.Get();
		} else if (it.kind == Kind::Existing) {
			OBSSourceAutoRelease s = obs_get_source_by_uuid(it.uuid.toUtf8().constData());
			src = s.Get();
		} else if (it.kind == Kind::Type && deviceProp) {
			// The device picked under the preview: show the source that already uses it (so a camera isn't
			// opened twice), or a private copy with that device.
			const QString val = deviceCombo->currentData().toString();
			for (const OBSSource &have : ExistingOfType(it.typeId))
				if (SettingOf(have, deviceProp->key) == val) {
					src = have;
					break;
				}
		} else if (it.kind == Kind::Type) {
			const QList<OBSSource> have = ExistingOfType(it.typeId);
			if (!have.isEmpty() && it.typeId != "scene")
				src = have.first();
		}
		if (src)
			from = QString::fromUtf8(obs_source_get_name(src));

		const bool audioOnly = src ? (obs_source_get_output_flags(src) & OBS_SOURCE_VIDEO) == 0
					   : (t && t->preview == Preview::Audio);
		if (!src && it.kind == Kind::Type && t && (t->preview == Preview::Live || t->preview == Preview::Audio) &&
		    it.typeId != "scene") {
			OBSData chosen = ChosenSettings();
			pvTemp = MakeTempSource(it.typeId, chosen);
			src = pvTemp;
		}
		if (!src) {
			card->text = t && t->cardText ? QString::fromUtf8(t->cardText) : QString();
			card->update();
			return;
		}

		if (audioOnly) {
			meter->caption = from.isEmpty() ? QStringLiteral("Make some noise: the bar should move")
							: QStringLiteral("Live level of \"%1\"").arg(from);
			meter->level.store(-60.0f);
			volmeter = obs_volmeter_create(OBS_FADER_LOG);
			obs_volmeter_attach_source(volmeter, src);
			obs_volmeter_add_callback(volmeter, MeterUpdated, meter);
			pvStack->setCurrentWidget(meter);
			pvNote->setText(QStringLiteral("LIVE AUDIO LEVEL"));
			pvShowing = nullptr;
			std::lock_guard<std::mutex> lock(pvMutex);
			pvSource = nullptr;
			return;
		}

		obs_source_inc_showing(src);
		pvShowing = src;
		{
			std::lock_guard<std::mutex> lock(pvMutex);
			pvSource = src;
		}
		pvStack->setCurrentWidget(display);
		pvNote->setText(from.isEmpty() ? QStringLiteral("LIVE PREVIEW")
					       : QStringLiteral("LIVE PREVIEW  ·  FROM \"%1\"").arg(from.toUpper()));
	}

	void StopPreview()
	{
		pvTimer->stop();
		if (volmeter) {
			obs_volmeter_remove_callback(volmeter, MeterUpdated, meter);
			obs_volmeter_detach_source(volmeter);
			obs_volmeter_destroy(volmeter);
			volmeter = nullptr;
		}
		{
			std::lock_guard<std::mutex> lock(pvMutex);
			pvSource = nullptr;
		}
		if (pvShowing) {
			obs_source_dec_showing(pvShowing);
			pvShowing = nullptr;
		}
		pvTemp = nullptr; // releases the private preview copy
	}

	/* ---------------- adding ---------------- */

	void AddCurrent()
	{
		if (!current)
			return;
		const Item &it = current->item;
		if (it.kind == Kind::Existing) {
			AddExisting(it.uuid);
		} else if (it.kind == Kind::App) {
			StopPreview();
			if (CoalAddAppSource(this, it.slug))
				close();
		} else if (it.typeId != "scene") {
			AddNew(it);
		}
	}

	void AddNew(const Item &it)
	{
		QString name = nameEdit->text().trimmed();
		if (name.isEmpty() || !nameBox->isVisible() || !current || current->item.typeId != it.typeId)
			name = QString::fromStdString(FreeName(it.name));
		// Let go of the preview first: a camera can usually only be opened once.
		StopPreview();
		const QByteArray id = it.typeId.toUtf8();
		const QByteArray nameUtf8 = name.toUtf8();
		OBSData chosen = current && current->item.typeId == it.typeId ? ChosenSettings() : OBSData();
		OBSSource src = OBSBasicSourceSelect::CoalCreateNew(this, id.constData(), nameUtf8.constData(),
								    visibleBox->isChecked(), undo, chosen);
		if (!src) {
			pvTimer->start();
			return;
		}
		main->CreatePropertiesWindow(src);
		close();
	}

	void AddExisting(const QString &uuid)
	{
		StopPreview();
		if (OBSBasicSourceSelect::CoalAddExisting(uuid.toStdString(), visibleBox->isChecked(), undo))
			close();
	}
};

QPointer<CoalSourcePicker> openPicker;

} // namespace

void CoalShowSourcePicker(OBSBasic *main, undo_stack &undo)
{
	if (openPicker) {
		openPicker->close();
	}
	openPicker = new CoalSourcePicker(main, undo);
	openPicker->setAttribute(Qt::WA_DeleteOnClose, true);
	openPicker->show();
	openPicker->raise();
	openPicker->activateWindow();
}
