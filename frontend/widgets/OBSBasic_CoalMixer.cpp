/* Coal audio mixer (Streamlabs-style) and the Advanced Audio window.
 *
 * Mixer rows (one line each): type icon, name, one track that is both the level meter (green /
 * yellow / red blocks) and the volume slider (white marker), the dB, a mute button and a gear. The gear opens a menu: Properties, Filters, Rename, Advanced
 * audio, Hide, Unhide all, Remove.
 *
 * Advanced Audio: one row per audio source with mute, volume (slider and number), the stream
 * tracks (1 Live, 2 VOD) and recording tracks (3-6), and an expandable section with the device
 * or window, sync offset, monitoring, Filters and Properties. A second tab holds split tracks.
 */

#include "OBSBasic.hpp"
#include <dialogs/OBSBasicFilters.hpp>
#include <obs-frontend-api.h>

#include <functional>
#include <qt-wrappers.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <atomic>
#include <cmath>

namespace {

const QColor kAccent(0xFF, 0x7A, 0x2E);

bool HasAudio(obs_source_t *s)
{
	return s && (obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO) &&
	       obs_source_get_type(s) == OBS_SOURCE_TYPE_INPUT;
}

bool MixerHidden(obs_source_t *s)
{
	OBSDataAutoRelease priv = obs_source_get_private_settings(s);
	return obs_data_get_bool(priv, "mixer_hidden");
}

void SetMixerHidden(obs_source_t *s, bool hidden)
{
	OBSDataAutoRelease priv = obs_source_get_private_settings(s);
	obs_data_set_bool(priv, "mixer_hidden", hidden);
}

/* Sources the mixer shows: Desktop/Mic channels plus audio sources in the current scene
   (inside groups too), the same set OBS shows by default. */
QList<OBSSource> MixerSources(bool includeHidden)
{
	QList<OBSSource> out;
	auto add = [&](obs_source_t *s) {
		if (!HasAudio(s) || (!includeHidden && MixerHidden(s)))
			return;
		for (const OBSSource &have : out)
			if (have.Get() == s)
				return;
		out << OBSSource(s);
	};
	for (int ch = 1; ch <= 6; ch++) {
		OBSSourceAutoRelease s = obs_get_output_source(ch);
		add(s);
	}
	OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
	// Collect items (separate pass so the add lambda can be used inside a plain callback).
	QList<obs_source_t *> items;
	std::function<void(obs_scene_t *)> collect = [&](obs_scene_t *scene) {
		struct C {
			std::function<void(obs_scene_t *)> *self;
			QList<obs_source_t *> *items;
		} c{&collect, &items};
		obs_scene_enum_items(
			scene,
			[](obs_scene_t *, obs_sceneitem_t *item, void *p) {
				auto *c = static_cast<C *>(p);
				if (obs_sceneitem_is_group(item))
					(*c->self)(obs_sceneitem_group_get_scene(item));
				else
					c->items->append(obs_sceneitem_get_source(item));
				return true;
			},
			&c);
	};
	if (obs_scene_t *scene = obs_scene_from_source(cur))
		collect(scene);
	for (obs_source_t *s : items)
		add(s);
	return out;
}

int VolumePercent(obs_source_t *s)
{
	return qRound(std::cbrt(obs_source_get_volume(s)) * 100.0);
}

void SetVolumePercent(obs_source_t *s, int pct)
{
	obs_source_set_volume(s, float(std::pow(qBound(0, pct, 100) / 100.0, 3.0)));
}

QString DbText(obs_source_t *s)
{
	const float mul = obs_source_get_volume(s);
	if (mul <= 0.0f)
		return QStringLiteral("-inf dB");
	return QString("%1 dB").arg(20.0 * std::log10(mul), 0, 'f', 1);
}

/* One bar that shows the live level behind the volume slider. Drag or click to set volume. */
class MeterSlider : public QWidget {
public:
	MeterSlider(obs_source_t *source, QWidget *parent) : QWidget(parent), weak(OBSGetWeakRef(source))
	{
		setFixedHeight(18);
		setCursor(Qt::PointingHandCursor);
		setToolTip(QStringLiteral("The blocks are your level. Drag (or scroll) to set the volume."));
		meter = obs_volmeter_create(OBS_FADER_LOG);
		obs_volmeter_attach_source(meter, source);
		obs_volmeter_add_callback(meter, &MeterSlider::OnLevels, this);
	}
	~MeterSlider() override
	{
		obs_volmeter_remove_callback(meter, &MeterSlider::OnLevels, this);
		obs_volmeter_destroy(meter);
	}

	void tick()
	{
		// Peak falls back slowly so the bar reads like a real meter.
		const float target = level.load();
		shown = target > shown ? target : shown + (target - shown) * 0.25f;
		update();
	}

protected:
	static void OnLevels(void *param, const float magnitude[MAX_AUDIO_CHANNELS], const float peak[MAX_AUDIO_CHANNELS],
			     const float inputPeak[MAX_AUDIO_CHANNELS])
	{
		UNUSED_PARAMETER(magnitude);
		UNUSED_PARAMETER(inputPeak);
		float db = -96.0f;
		for (int i = 0; i < 2; i++)
			if (std::isfinite(peak[i]))
				db = std::max(db, peak[i]);
		static_cast<MeterSlider *>(param)->level.store(qBound(0.0f, (db + 60.0f) / 60.0f, 1.0f));
	}

	void paintEvent(QPaintEvent *) override
	{
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (!s)
			return;
		QPainter p(this);
		const float vol = qBound(0.0f, float(std::cbrt(obs_source_get_volume(s))), 1.0f);
		const bool muted = obs_source_muted(s);

		// The track: the level meter lives inside it as blocks, the volume is the white marker.
		const QRect track = rect().adjusted(0, 1, -1, -2);
		p.fillRect(track, QColor(0x0E, 0x0B, 0x09));
		p.setPen(QColor(0x3A, 0x2F, 0x26));
		p.drawRect(track);
		const int inner = track.width() - 8;
		const int segW = 5, gap = 2;
		const int segs = std::max(8, (inner + gap) / (segW + gap));
		const qreal step = qreal(inner) / segs;
		const qreal lit = muted ? 0.0 : shown * vol;
		const int segH = std::max(4, track.height() - 8);
		for (int i = 0; i < segs; i++) {
			const qreal f = (i + 1) / qreal(segs);
			QColor c = f > 0.86 ? QColor(0xF2, 0x50, 0x3F) : f > 0.66 ? QColor(0xFF, 0xB0, 0x20) : QColor(0x3D, 0xC4, 0x8A);
			c.setAlphaF(f <= lit ? 0.95f : 0.10f);
			p.fillRect(QRectF(track.left() + 4 + i * step, track.top() + 4, std::max(2.0, step - gap), segH), c);
		}
		const qreal mx = track.left() + 4 + inner * vol;
		p.fillRect(QRectF(mx - 1.5, track.top() + 1, 3, track.height() - 1),
			   muted ? QColor(0x5A, 0x4A, 0x3D) : QColor(0xF4, 0xEE, 0xE9));
	}

	void mousePressEvent(QMouseEvent *e) override { setFromX(e->position().x()); }
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (e->buttons() & Qt::LeftButton)
			setFromX(e->position().x());
	}
	void wheelEvent(QWheelEvent *e) override
	{
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (!s)
			return;
		SetVolumePercent(s, VolumePercent(s) + (e->angleDelta().y() > 0 ? 2 : -2));
		update();
	}

private:
	void setFromX(double x)
	{
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (!s)
			return;
		const double f = qBound(0.0, (x - 4) / double(width() - 9), 1.0);
		SetVolumePercent(s, qRound(f * 100));
		update();
	}

	OBSWeakSource weak;
	obs_volmeter_t *meter = nullptr;
	std::atomic<float> level{0.0f};
	float shown = 0.0f;
};

QToolButton *IconButton(const QString &icon, const QString &tip, QWidget *parent)
{
	auto *b = new QToolButton(parent);
	b->setIcon(QIcon(icon));
	b->setIconSize(QSize(16, 16));
	b->setToolTip(tip);
	b->setAutoRaise(true);
	b->setCursor(Qt::PointingHandCursor);
	b->setObjectName(QStringLiteral("coalMixerIcon"));
	return b;
}

class MixerRow : public QFrame {
public:
	MixerRow(OBSBasic *main, obs_source_t *source, QWidget *parent)
		: QFrame(parent),
		  weak(OBSGetWeakRef(source))
	{
		setObjectName(QStringLiteral("coalMixerRow"));
		auto *h = new QHBoxLayout(this);
		h->setContentsMargins(8, 4, 6, 4);
		h->setSpacing(8);
		auto *icon = new QLabel(this);
		icon->setObjectName(QStringLiteral("coalMixerType"));
		{
			// The source's type icon, tinted Coal orange
			QPixmap pm = main->GetSourceIcon(obs_source_get_id(source)).pixmap(QSize(14, 14), devicePixelRatioF());
			if (!pm.isNull()) {
				QPainter tp(&pm);
				tp.setCompositionMode(QPainter::CompositionMode_SourceIn);
				tp.fillRect(pm.rect(), kAccent);
			}
			icon->setPixmap(pm);
		}
		h->addWidget(icon);
		name = new QLabel(this);
		name->setObjectName(QStringLiteral("coalMixerName"));
		name->setFixedWidth(118);
		h->addWidget(name);
		bar = new MeterSlider(source, this);
		h->addWidget(bar, 1);
		db = new QLabel(this);
		db->setObjectName(QStringLiteral("coalMixerDb"));
		db->setFixedWidth(54);
		db->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		h->addWidget(db);
		mute = IconButton(QStringLiteral(":/res/images/coal/speaker.svg"), QStringLiteral("Mute"), this);
		gear = IconButton(QStringLiteral(":/res/images/coal/gear.svg"), QStringLiteral("Settings"), this);
		fx = new QPushButton(QStringLiteral("FX"), this); // Coal: audio effects live on the Mixer side
		fx->setObjectName(QStringLiteral("coalMixerFx"));
		fx->setToolTip(QStringLiteral("Audio effects (noise suppression, gain, compressor...)"));
		fx->setCursor(Qt::PointingHandCursor);
		fx->setFocusPolicy(Qt::NoFocus);
		h->addWidget(fx);
		h->addWidget(mute);
		h->addWidget(gear);
		connect(fx, &QPushButton::clicked, this, [this, main]() {
			OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
			if (s)
				main->CoalOpenFilters(OBSSource(s.Get()), 2);
		});

		connect(mute, &QToolButton::clicked, this, [this]() {
			OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
			if (s)
				obs_source_set_muted(s, !obs_source_muted(s));
			refresh();
		});
		connect(gear, &QToolButton::clicked, this, [this, main]() { GearMenu(main); });
		refresh();
	}

	obs_source_t *peek() const
	{
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		return s.Get();
	}
	bool is(obs_source_t *s) const { return obs_weak_source_references_source(weak, s); }

	void refresh()
	{
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (!s)
			return;
		const QString full = QString::fromUtf8(obs_source_get_name(s));
		name->setText(name->fontMetrics().elidedText(full, Qt::ElideRight, name->width()));
		name->setToolTip(full);
		const bool muted = obs_source_muted(s);
		db->setText(muted ? QStringLiteral("MUTED") : DbText(s));
		if (muted != lastMuted) {
			lastMuted = muted;
			// The row turns red while muted
			for (QWidget *w : {static_cast<QWidget *>(this), static_cast<QWidget *>(db)}) {
				w->setProperty("muted", muted);
				w->style()->unpolish(w);
				w->style()->polish(w);
			}
			mute->setIcon(QIcon(muted ? QStringLiteral(":/res/images/coal/speaker-off.svg")
						  : QStringLiteral(":/res/images/coal/speaker.svg")));
			mute->setToolTip(muted ? QStringLiteral("Unmute") : QStringLiteral("Mute"));
		}
		bar->tick();
	}

private:
	void GearMenu(OBSBasic *main)
	{
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (!s)
			return;
		OBSSource src(s.Get());
		QMenu menu(this);
		menu.addAction(QStringLiteral("Audio effects"), main, [main, src]() { main->CoalOpenFilters(src, 2); });
		menu.addAction(QStringLiteral("Settings"), main, [main, src]() { main->CoalOpenProperties(src); });
		menu.addAction(QStringLiteral("Rename"), this, [this, src]() {
			bool ok = false;
			const QString n = QInputDialog::getText(this, QStringLiteral("Rename"), QStringLiteral("Name"),
								QLineEdit::Normal, QString::fromUtf8(obs_source_get_name(src)), &ok);
			if (ok && !n.trimmed().isEmpty()) {
				OBSSourceAutoRelease taken = obs_get_source_by_name(n.trimmed().toUtf8().constData());
				if (!taken)
					obs_source_set_name(src, n.trimmed().toUtf8().constData());
			}
		});
		menu.addAction(QStringLiteral("Advanced audio settings…"), main, [main]() { main->CoalShowAdvancedAudio(0); });
		menu.addSeparator();
		menu.addAction(QStringLiteral("Hide"), main, [src]() { SetMixerHidden(src, true); });
		menu.addAction(QStringLiteral("Unhide all"), main, []() {
			for (const OBSSource &h : MixerSources(true))
				SetMixerHidden(h, false);
		});
		const bool global = [&]() {
			for (int ch = 1; ch <= 6; ch++) {
				OBSSourceAutoRelease g = obs_get_output_source(ch);
				if (g == src)
					return true;
			}
			return false;
		}();
		if (!global) {
			menu.addSeparator();
			menu.addAction(QStringLiteral("Remove"), main, [main, src]() {
				if (OBSMessageBox::question(main, QStringLiteral("Remove"),
							    QString("Remove '%1' from every scene?")
								    .arg(obs_source_get_name(src))) == QMessageBox::Yes)
					obs_source_remove(src);
			});
		}
		menu.exec(gear->mapToGlobal(QPoint(0, gear->height())));
	}

	OBSWeakSource weak;
	QLabel *name, *db;
	MeterSlider *bar;
	QToolButton *mute, *gear;
	QPushButton *fx = nullptr;
	int lastMuted = -1;
};

class MixerPanel : public QWidget {
public:
	MixerPanel(OBSBasic *main, QWidget *parent) : QWidget(parent), main(main)
	{
		setObjectName(QStringLiteral("coalMixerPanel"));
		auto *outer = new QVBoxLayout(this);
		outer->setContentsMargins(0, 0, 0, 0);
		auto *area = new QScrollArea(this);
		area->setWidgetResizable(true);
		area->setFrameShape(QFrame::NoFrame);
		inner = new QWidget(area);
		inner->setObjectName(QStringLiteral("coalMixerInner"));
		list = new QVBoxLayout(inner);
		list->setContentsMargins(6, 6, 6, 6);
		list->setSpacing(6);
		list->addStretch(1);
		area->setWidget(inner);
		outer->addWidget(area);
		empty = new QLabel(QStringLiteral("No audio in this scene yet. Add a mic or game from Sources."), inner);
		empty->setWordWrap(true);
		empty->setAlignment(Qt::AlignCenter);
		empty->setObjectName(QStringLiteral("coalMixerEmpty"));
		list->insertWidget(0, empty);

		timer.setInterval(33);
		connect(&timer, &QTimer::timeout, this, [this]() {
			if (++frame % 15 == 0)
				sync();
			for (MixerRow *r : rows)
				r->refresh();
		});
		timer.start();
		sync();
	}

private:
	/* Rebuild the rows when the set of sources changes (scene switch, add, remove, hide). */
	void sync()
	{
		const QList<OBSSource> want = MixerSources(false);
		bool same = want.size() == rows.size();
		for (int i = 0; same && i < want.size(); i++)
			same = rows[i]->is(want[i]);
		if (same)
			return;
		for (MixerRow *r : rows)
			r->deleteLater();
		rows.clear();
		for (const OBSSource &s : want) {
			auto *row = new MixerRow(main, s, inner);
			list->insertWidget(list->count() - 1, row);
			rows << row;
		}
		empty->setVisible(rows.isEmpty());
	}

	OBSBasic *main;
	QWidget *inner;
	QVBoxLayout *list;
	QLabel *empty;
	QList<MixerRow *> rows;
	QTimer timer;
	int frame = 0;
};

/* ---- Advanced Audio window ---------------------------------------------------------------- */

const char *kAdvStyle = R"(
#coalAdvAudio { background: #16120F; }
#coalAdvRow { background: #1E1915; border: 1px solid #2E2722; border-radius: 6px; }
#coalAdvRow QLabel { color: #EDE6DE; }
#coalAdvName { font-weight: 600; }
#coalAdvDetails { background: #191512; border-top: 1px solid #2E2722; }
QPushButton#coalTrackPill { min-width: 26px; max-width: 34px; min-height: 22px; padding: 0 4px; border-radius: 4px;
	border: 1px solid #4A413A; background: transparent; color: #CFC6BF; font-weight: 600; }
QPushButton#coalTrackPill:checked { background: #FF7A2E; border-color: #FF7A2E; color: #16120F; }
QPushButton#coalTrackPill:hover { border-color: #FF7A2E; }
#coalTrackLabel { color: #9A918A; }
)";

QWidget *TrackPills(obs_source_t *source, QWidget *parent)
{
	auto *w = new QWidget(parent);
	auto *h = new QHBoxLayout(w);
	h->setContentsMargins(0, 0, 0, 0);
	h->setSpacing(4);
	OBSWeakSource weak = OBSGetWeakRef(source);
	static const char *tips[6] = {"Track 1: Live stream", "Track 2: Twitch VOD (no music)", "Track 3: Mic",
				      "Track 4: Game & desktop", "Track 5: Music", "Track 6: Voice chat & other"};
	auto addLabel = [&](const QString &t) {
		auto *l = new QLabel(t, w);
		l->setObjectName(QStringLiteral("coalTrackLabel"));
		h->addWidget(l);
	};
	for (int i = 0; i < 6; i++) {
		if (i == 0)
			addLabel(QStringLiteral("Stream"));
		if (i == 2) {
			h->addSpacing(10);
			addLabel(QStringLiteral("Rec."));
		}
		auto *b = new QPushButton(QString::number(i + 1), w);
		b->setObjectName(QStringLiteral("coalTrackPill"));
		b->setCheckable(true);
		b->setChecked(obs_source_get_audio_mixers(source) & (1u << i));
		b->setToolTip(QString::fromUtf8(tips[i]));
		b->setCursor(Qt::PointingHandCursor);
		QObject::connect(b, &QPushButton::toggled, w, [weak, i](bool on) {
			OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
			if (!s)
				return;
			uint32_t m = obs_source_get_audio_mixers(s);
			m = on ? (m | (1u << i)) : (m & ~(1u << i));
			obs_source_set_audio_mixers(s, m);
		});
		h->addWidget(b);
	}
	return w;
}

/* The device (mic/desktop) or window (app audio) list from the source's own properties. */
QComboBox *DeviceBox(obs_source_t *source, QWidget *parent, QString *labelOut)
{
	const char *keys[] = {"device_id", "window", nullptr};
	obs_properties_t *props = obs_source_properties(source);
	if (!props)
		return nullptr;
	QComboBox *box = nullptr;
	for (int k = 0; keys[k] && !box; k++) {
		obs_property_t *p = obs_properties_get(props, keys[k]);
		if (!p || obs_property_get_type(p) != OBS_PROPERTY_LIST ||
		    obs_property_list_format(p) != OBS_COMBO_FORMAT_STRING)
			continue;
		*labelOut = QString::fromUtf8(obs_property_description(p));
		box = new QComboBox(parent);
		OBSDataAutoRelease st = obs_source_get_settings(source);
		const QString cur = QString::fromUtf8(obs_data_get_string(st, keys[k]));
		for (size_t i = 0; i < obs_property_list_item_count(p); i++) {
			const QString id = QString::fromUtf8(obs_property_list_item_string(p, i));
			box->addItem(QString::fromUtf8(obs_property_list_item_name(p, i)), id);
			if (id == cur)
				box->setCurrentIndex(box->count() - 1);
		}
		OBSWeakSource weak = OBSGetWeakRef(source);
		const QByteArray key(keys[k]);
		QObject::connect(box, &QComboBox::activated, box, [box, weak, key](int idx) {
			OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
			if (!s)
				return;
			OBSDataAutoRelease upd = obs_data_create();
			obs_data_set_string(upd, key.constData(), box->itemData(idx).toString().toUtf8().constData());
			obs_source_update(s, upd);
		});
	}
	obs_properties_destroy(props);
	return box;
}

QWidget *AdvRow(OBSBasic *main, obs_source_t *source, QWidget *parent)
{
	OBSWeakSource weak = OBSGetWeakRef(source);
	auto *row = new QFrame(parent);
	row->setObjectName(QStringLiteral("coalAdvRow"));
	auto *v = new QVBoxLayout(row);
	v->setContentsMargins(0, 0, 0, 0);
	v->setSpacing(0);

	auto *head = new QWidget(row);
	auto *h = new QHBoxLayout(head);
	h->setContentsMargins(10, 8, 12, 8);
	h->setSpacing(8);
	auto *arrow = new QToolButton(head);
	arrow->setArrowType(Qt::RightArrow);
	arrow->setAutoRaise(true);
	arrow->setCursor(Qt::PointingHandCursor);
	h->addWidget(arrow);
	auto *name = new QLabel(QString::fromUtf8(obs_source_get_name(source)), head);
	name->setObjectName(QStringLiteral("coalAdvName"));
	name->setMinimumWidth(150);
	h->addWidget(name, 1);

	auto *mute = IconButton(obs_source_muted(source) ? QStringLiteral(":/res/images/coal/speaker-off.svg")
							 : QStringLiteral(":/res/images/coal/speaker.svg"),
				QStringLiteral("Mute"), head);
	h->addWidget(mute);
	auto *slider = new QSlider(Qt::Horizontal, head);
	slider->setRange(0, 100);
	slider->setValue(VolumePercent(source));
	slider->setFixedWidth(130);
	h->addWidget(slider);
	auto *num = new QSpinBox(head);
	num->setRange(0, 100);
	num->setValue(VolumePercent(source));
	num->setFixedWidth(58);
	h->addWidget(num);
	h->addSpacing(8);
	h->addWidget(TrackPills(source, head));
	v->addWidget(head);

	QObject::connect(mute, &QToolButton::clicked, mute, [weak, mute]() {
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (!s)
			return;
		obs_source_set_muted(s, !obs_source_muted(s));
		mute->setIcon(QIcon(obs_source_muted(s) ? QStringLiteral(":/res/images/coal/speaker-off.svg")
							: QStringLiteral(":/res/images/coal/speaker.svg")));
	});
	auto setVol = [weak](int pct) {
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (s)
			SetVolumePercent(s, pct);
	};
	QObject::connect(slider, &QSlider::valueChanged, num, [num, setVol](int val) {
		QSignalBlocker b(num);
		num->setValue(val);
		setVol(val);
	});
	QObject::connect(num, &QSpinBox::valueChanged, slider, [slider, setVol](int val) {
		QSignalBlocker b(slider);
		slider->setValue(val);
		setVol(val);
	});

	// Details (hidden until the arrow is clicked)
	auto *details = new QWidget(row);
	details->setObjectName(QStringLiteral("coalAdvDetails"));
	auto *grid = new QGridLayout(details);
	grid->setContentsMargins(48, 10, 16, 12);
	grid->setHorizontalSpacing(14);
	grid->setVerticalSpacing(8);
	int r = 0;
	QString devLabel;
	if (QComboBox *dev = DeviceBox(source, details, &devLabel)) {
		grid->addWidget(new QLabel(devLabel.isEmpty() ? QStringLiteral("Device") : devLabel, details), r, 0,
				Qt::AlignRight);
		grid->addWidget(dev, r++, 1);
	}
	auto *sync = new QSpinBox(details);
	sync->setRange(-950, 20000);
	sync->setSuffix(QStringLiteral(" ms"));
	sync->setValue(int(obs_source_get_sync_offset(source) / 1000000));
	QObject::connect(sync, &QSpinBox::valueChanged, sync, [weak](int ms) {
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (s)
			obs_source_set_sync_offset(s, int64_t(ms) * 1000000);
	});
	grid->addWidget(new QLabel(QStringLiteral("Sync offset"), details), r, 0, Qt::AlignRight);
	grid->addWidget(sync, r++, 1, Qt::AlignLeft);

	auto *mon = new QComboBox(details);
	mon->addItems({"Monitor off", "Monitor on (hear it in your headphones)"});
	mon->setCurrentIndex(obs_source_get_monitoring_enabled(source) ? 1 : 0);
	mon->setEnabled(obs_audio_monitoring_available());
	QObject::connect(mon, &QComboBox::activated, mon, [weak](int i) {
		OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
		if (s)
			obs_source_set_monitoring_enabled(s, i == 1);
	});
	grid->addWidget(new QLabel(QStringLiteral("Audio monitoring"), details), r, 0, Qt::AlignRight);
	grid->addWidget(mon, r++, 1);

	auto *btns = new QHBoxLayout();
	auto *filters = new QPushButton(QStringLiteral("Audio effects"), details);
	auto *props = new QPushButton(QStringLiteral("Settings"), details);
	OBSSource strong(source);
	QObject::connect(filters, &QPushButton::clicked, main, [main, strong]() { main->CoalOpenFilters(strong, 2); });
	QObject::connect(props, &QPushButton::clicked, main, [main, strong]() { main->CoalOpenProperties(strong); });
	btns->addWidget(filters);
	btns->addWidget(props);
	btns->addStretch(1);
	grid->addLayout(btns, r++, 1);
	grid->setColumnStretch(1, 1);
	details->setVisible(false);
	v->addWidget(details);

	QObject::connect(arrow, &QToolButton::clicked, details, [arrow, details]() {
		details->setVisible(!details->isVisible());
		arrow->setArrowType(details->isVisible() ? Qt::DownArrow : Qt::RightArrow);
	});
	return row;
}
} // namespace

void OBSBasic::CoalSetupMixer()
{
	// Keep OBS's own mixer alive (other code talks to it) but show Coal's instead.
	QWidget *old = ui->mixerDock->widget();
	auto *holder = new QWidget(ui->mixerDock);
	auto *l = new QVBoxLayout(holder);
	l->setContentsMargins(0, 0, 0, 0);
	l->addWidget(new MixerPanel(this, holder));
	if (old) {
		old->setParent(holder);
		old->hide();
	}
	ui->mixerDock->setWidget(holder);
}

void OBSBasic::CoalShowAdvancedAudio(int tab)
{
	static QPointer<QDialog> open;
	if (open) {
		open->raise();
		open->activateWindow();
		if (auto *tabs = open->findChild<QTabWidget *>())
			tabs->setCurrentIndex(tab);
		return;
	}
	auto *dlg = new QDialog(this);
	open = dlg;
	dlg->setAttribute(Qt::WA_DeleteOnClose);
	dlg->setObjectName(QStringLiteral("coalAdvAudio"));
	dlg->setWindowTitle(QStringLiteral("Advanced Audio Settings"));
	dlg->setStyleSheet(QString::fromUtf8(kAdvStyle));
	dlg->resize(940, 560);
	auto *root = new QVBoxLayout(dlg);
	root->setContentsMargins(18, 14, 18, 14);
	auto *tabs = new QTabWidget(dlg);
	root->addWidget(tabs, 1);

	// Source settings
	auto *page = new QWidget(tabs);
	auto *pv = new QVBoxLayout(page);
	pv->setContentsMargins(0, 10, 0, 0);
	auto *area = new QScrollArea(page);
	area->setWidgetResizable(true);
	area->setFrameShape(QFrame::NoFrame);
	auto *inner = new QWidget(area);
	auto *list = new QVBoxLayout(inner);
	list->setContentsMargins(0, 0, 6, 0);
	list->setSpacing(6);
	const QList<OBSSource> sources = MixerSources(true);
	for (const OBSSource &s : sources)
		list->addWidget(AdvRow(this, s, inner));
	if (sources.isEmpty())
		list->addWidget(new QLabel(QStringLiteral("No audio sources yet."), inner));
	list->addStretch(1);
	area->setWidget(inner);
	pv->addWidget(area);
	auto *hint = new QLabel(QStringLiteral("Stream 1 = what viewers hear live, 2 = Twitch VOD. Rec. 3-6 are extra tracks in "
					       "your recordings (mic, game, music, chat) when split tracks are on."),
				page);
	hint->setWordWrap(true);
	hint->setObjectName(QStringLiteral("coalTrackLabel"));
	pv->addWidget(hint);
	tabs->addTab(page, QStringLiteral("Source Settings"));

	// Tracks (split audio)
	auto *tracksPage = new QWidget(tabs);
	auto *tv = new QVBoxLayout(tracksPage);
	tv->setContentsMargins(4, 12, 4, 4);
	auto *info = new QLabel(QStringLiteral("<b>Split audio tracks</b><br>Records voice, game, music and chat on their own "
					       "tracks so you can edit them apart, and keeps music off your Twitch VOD."),
				tracksPage);
	info->setWordWrap(true);
	tv->addWidget(info);
	auto *toggle = new QPushButton(tracksPage);
	toggle->setObjectName(QStringLiteral("coalInstallButton"));
	toggle->setMinimumHeight(38);
	auto refresh = [this, toggle]() {
		toggle->setText(CoalSplitAudioEnabled() ? QStringLiteral("Split tracks are ON  ·  click to turn off")
							: QStringLiteral("Turn on split tracks"));
	};
	connect(toggle, &QPushButton::clicked, dlg, [this, refresh, dlg]() {
		if (Active()) {
			OBSMessageBox::information(dlg, QStringLiteral("Audio tracks"),
						   QStringLiteral("Stop streaming and recording first, then change this."));
			return;
		}
		CoalSetSplitAudio(!CoalSplitAudioEnabled());
		refresh();
	});
	refresh();
	tv->addWidget(toggle);
	auto *merge = new QCheckBox(QStringLiteral("Merge everything into 1 track in recordings"), tracksPage);
	merge->setToolTip(QStringLiteral("Recordings get one track with all your audio mixed. Your stream and Twitch VOD don't change."));
	merge->setChecked(CoalSingleTrackRecording());
	connect(merge, &QCheckBox::toggled, dlg, [this, merge, dlg](bool on) {
		if (Active()) {
			OBSMessageBox::information(dlg, QStringLiteral("Audio tracks"),
						   QStringLiteral("Stop streaming and recording first, then change this."));
			QSignalBlocker b(merge);
			merge->setChecked(!on);
			return;
		}
		CoalSetSingleTrackRecording(on);
	});
	tv->addWidget(merge);
	auto *more = new QPushButton(QStringLiteral("Choose what each sound is (Music, Voice chat…)"), tracksPage);
	connect(more, &QPushButton::clicked, this, [this]() { CoalShowAudioTracks(); });
	tv->addWidget(more);
	tv->addStretch(1);
	tabs->addTab(tracksPage, QStringLiteral("Tracks"));

	tabs->setCurrentIndex(tab);
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
	connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::close);
	root->addWidget(buttons);
	dlg->show();
}

void OBSBasic::CoalOpenProperties(OBSSource source)
{
	OpenProperties(source);
}

void OBSBasic::CoalOpenFilters(OBSSource source, int mode)
{
	if (!source)
		return;
	if (mode < 0) // a layer with a picture gets its visual effects; a sound-only one its audio effects
		mode = (obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO) ? 1 : 2;
	OpenFilters(source);
	if (filters)
		filters->CoalSetMode(mode);
}

/* Gear on the Sources header: actions for the selected source. */
void OBSBasic::CoalSourcesGearMenu(QWidget *anchor)
{
	OBSSceneItem item = GetCurrentSceneItem();
	QMenu menu(this);
	if (!item) {
		auto *none = menu.addAction(QStringLiteral("Select a source first"));
		none->setEnabled(false);
	} else {
		OBSSource src = obs_sceneitem_get_source(item);
		menu.addAction(QStringLiteral("Settings"), this, [this, src]() { OpenProperties(src); });
		menu.addAction(QStringLiteral("Visual effects"), this, [this, src]() { CoalOpenFilters(OBSSource(src), 1); });
		if (obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO)
			menu.addAction(QStringLiteral("Audio effects"), this,
				       [this, src]() { CoalOpenFilters(OBSSource(src), 2); });
		menu.addAction(QStringLiteral("Edit transform"), this, [this]() { on_actionEditTransform_triggered(); });
		menu.addAction(QStringLiteral("Fit to screen"), this, [this]() { on_actionFitToScreen_triggered(); });
		menu.addAction(QStringLiteral("Rename"), this, [this]() { EditSceneItemName(); });
		menu.addSeparator();
		menu.addAction(QStringLiteral("Remove"), this, [this]() { on_actionRemoveSource_triggered(); });
	}
	menu.exec(anchor->mapToGlobal(QPoint(0, anchor->height())));
}
