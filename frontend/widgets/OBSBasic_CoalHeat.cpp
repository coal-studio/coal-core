/******************************************************************************
    Coal: Heat, the activity feed under the preview (Streamlabs-style).

    Follows, subs, gifted subs, bits, raids, Super Chats, members and tips, newest on top, each with the
    platform's mark and "Name just followed" text. Which events exist and how they read is decided by
    Coal Hub (its "heat" service); this open-source part only draws the list it's given:

      coal.heat {items: [...]}   the whole list (newest first)
      coal.heat {add: {...}}     one new event on top
      item: {id, platform: twitch|youtube|kick|coal, kind, user, text, amount, message, ms, test}

    It sits in the main window between the preview and the Scenes / Layers / Mixer row, with a grab bar
    above it (Heat against the preview) and one below (Heat against the bottom row). Square corners,
    Molten colors. Licensed under the GNU GPL v2 or later, like the rest of OBS Studio.
******************************************************************************/

#include "OBSBasic.hpp"

#include <algorithm>
#include <QDateTime>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QPixmap>
#include <QVBoxLayout>

QPixmap CoalPlatformLogo(const QString &platform, int size, qreal dpr);

void CoalHubAsk(const QString &svc, const QString &method, const QJsonObject &data,
		std::function<void(bool, const QJsonObject &, const QString &)> done); // OBSBasic_CoalHub.cpp

namespace {

constexpr int kRowH = 34;
constexpr int kDefaultHeight = 150;
constexpr int kMinHeight = 74;
const char *kSection = "Coal";
const char *kHeightKey = "HeatHeight";
const char *kShownKey = "HeatShown";

QFont HeatFont(int px, int weight)
{
	QFont f(QStringLiteral("CoalBody"));
	f.setPixelSize(px);
	f.setWeight(QFont::Weight(weight));
	return f;
}

/* The platform's mark, drawn so it stays sharp at any scale. */
void DrawPlatform(QPainter &g, const QRectF &r, const QString &p)
{
	{
		const QPixmap logo = CoalPlatformLogo(p, int(r.width() + 0.5), 2.0);
		if (!logo.isNull()) {
			g.save();
			g.setRenderHint(QPainter::SmoothPixmapTransform);
			g.drawPixmap(r, logo, QRectF(QPointF(0, 0), logo.size()));
			g.restore();
			return;
		}
	}
	g.save();
	g.setRenderHint(QPainter::Antialiasing);
	const qreal s = r.width();
	const qreal x = r.left(), y = r.top();
	if (p == "twitch") {
		QPainterPath b;
		b.moveTo(x + s * .12, y + s * .08);
		b.lineTo(x + s * .9, y + s * .08);
		b.lineTo(x + s * .9, y + s * .62);
		b.lineTo(x + s * .62, y + s * .62);
		b.lineTo(x + s * .38, y + s * .94);
		b.lineTo(x + s * .38, y + s * .62);
		b.lineTo(x + s * .12, y + s * .62);
		b.closeSubpath();
		g.fillPath(b, QColor("#9146FF"));
		g.setPen(QPen(Qt::white, s * .1, Qt::SolidLine, Qt::SquareCap));
		g.drawLine(QPointF(x + s * .44, y + s * .24), QPointF(x + s * .44, y + s * .42));
		g.drawLine(QPointF(x + s * .66, y + s * .24), QPointF(x + s * .66, y + s * .42));
	} else if (p == "youtube") {
		g.setPen(Qt::NoPen);
		g.setBrush(QColor("#FF0033"));
		g.drawRoundedRect(QRectF(x, y + s * .16, s, s * .68), s * .2, s * .2);
		QPainterPath t;
		t.moveTo(x + s * .41, y + s * .33);
		t.lineTo(x + s * .68, y + s * .5);
		t.lineTo(x + s * .41, y + s * .67);
		t.closeSubpath();
		g.fillPath(t, Qt::white);
	} else if (p == "kick") {
		g.fillRect(r, QColor("#53FC18"));
		QFont f = HeatFont(int(s * .8), QFont::Black);
		g.setFont(f);
		g.setPen(QColor("#0B0B0B"));
		g.drawText(r.adjusted(0, 1, 0, 0), Qt::AlignCenter, QStringLiteral("K"));
	} else {
		// Coal (tips): an ember diamond
		QPainterPath d;
		d.moveTo(x + s * .5, y + s * .04);
		d.lineTo(x + s * .94, y + s * .5);
		d.lineTo(x + s * .5, y + s * .96);
		d.lineTo(x + s * .06, y + s * .5);
		d.closeSubpath();
		g.fillPath(d, QColor("#F2600F"));
		g.fillRect(QRectF(x + s * .4, y + s * .4, s * .2, s * .2), QColor("#16120F"));
	}
	g.restore();
}

QString Ago(qint64 ms)
{
	const qint64 s = std::max<qint64>(0, (QDateTime::currentMSecsSinceEpoch() - ms) / 1000);
	if (s < 45)
		return QStringLiteral("now");
	if (s < 3600)
		return QStringLiteral("%1m").arg(std::max<qint64>(1, s / 60));
	if (s < 86400)
		return QStringLiteral("%1h").arg(s / 3600);
	return QStringLiteral("%1d").arg(s / 86400);
}

/* The list itself: painted rows, newest on top. */
class HeatList : public QWidget {
public:
	explicit HeatList(QWidget *parent) : QWidget(parent)
	{
		setMouseTracking(true);
		setAttribute(Qt::WA_Hover);
		flash.setInterval(33);
		connect(&flash, &QTimer::timeout, this, [this]() {
			bool any = false;
			const qint64 now = QDateTime::currentMSecsSinceEpoch();
			for (const QJsonValue &v : items)
				any = any || now - bornAt.value(v.toObject()["id"].toString(), 0) < 2200;
			if (!any)
				flash.stop();
			update();
		});
	}

	void SetItems(const QJsonArray &a)
	{
		items = a;
		Relayout();
	}
	void Add(const QJsonObject &o)
	{
		items.prepend(o);
		while (items.size() > 100)
			items.removeLast();
		bornAt.insert(o["id"].toString(), QDateTime::currentMSecsSinceEpoch());
		flash.start();
		Relayout();
	}
	int Count() const { return items.size(); }
	std::function<void()> onTest;

protected:
	void leaveEvent(QEvent *) override
	{
		hover = -1;
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		const int h = items.isEmpty() ? -1 : int(e->position().y()) / kRowH;
		if (h != hover) {
			hover = h;
			const QJsonObject o = h >= 0 && h < items.size() ? items[h].toObject() : QJsonObject();
			setToolTip(o["message"].toString());
			update();
		}
	}

	void paintEvent(QPaintEvent *ev) override
	{
		QPainter p(this);
		p.fillRect(rect(), QColor("#120E0C"));
		if (items.isEmpty()) {
			p.setFont(HeatFont(14, QFont::DemiBold));
			p.setPen(QColor("#6E655E"));
			p.drawText(rect().adjusted(16, 0, -16, 0), Qt::AlignCenter | Qt::TextWordWrap,
				   QStringLiteral("Follows, subs, raids, Super Chats and tips show up here as they happen."));
			return;
		}
		const qint64 now = QDateTime::currentMSecsSinceEpoch();
		const int first = std::max(0, ev->rect().top() / kRowH);
		const int last = std::min<int>(items.size() - 1, ev->rect().bottom() / kRowH);
		for (int i = first; i <= last; ++i) {
			const QJsonObject o = items[i].toObject();
			const QRect r(0, i * kRowH, width(), kRowH);
			// fresh events glow for a moment, then settle
			const qint64 age = now - bornAt.value(o["id"].toString(), 0);
			if (age < 2200) {
				QColor glow("#F2600F");
				glow.setAlphaF(0.30 * (1.0 - age / 2200.0));
				p.fillRect(r, glow);
			} else if (i == hover) {
				p.fillRect(r, QColor("#1F1814"));
			}
			p.fillRect(QRect(0, r.bottom(), width(), 1), QColor("#1E1916"));
			if (i == 0)
				p.fillRect(QRect(0, r.top(), 3, r.height()), QColor("#F2600F"));

			int x = 14;
			DrawPlatform(p, QRectF(x, r.top() + (kRowH - 16) / 2.0, 16, 16), o["platform"].toString());
			x += 26;

			// right side first: time, then the amount chip
			int right = width() - 12;
			p.setFont(HeatFont(12, QFont::DemiBold));
			p.setPen(QColor("#6E655E"));
			const QString ago = Ago(qint64(o["ms"].toDouble()));
			const int agoW = p.fontMetrics().horizontalAdvance(ago);
			p.drawText(QRect(right - agoW, r.top(), agoW, kRowH), Qt::AlignVCenter | Qt::AlignRight, ago);
			right -= agoW + 12;
			const QString amount = o["amount"].toString();
			if (!amount.isEmpty()) {
				p.setFont(HeatFont(13, QFont::Bold));
				const int w = p.fontMetrics().horizontalAdvance(amount) + 16;
				const QRect chip(right - w, r.top() + 7, w, kRowH - 14);
				p.fillRect(chip, QColor("#2A170C"));
				p.setPen(QColor("#F2600F"));
				p.drawRect(chip.adjusted(0, 0, -1, -1));
				p.setPen(QColor("#FFB27A"));
				p.drawText(chip, Qt::AlignCenter, amount);
				right = chip.left() - 10;
			}
			if (o["test"].toBool()) {
				p.setFont(HeatFont(10, QFont::Bold));
				const QString t = QStringLiteral("TEST");
				const int w = p.fontMetrics().horizontalAdvance(t) + 10;
				const QRect tag(right - w, r.top() + 10, w, kRowH - 20);
				p.fillRect(tag, QColor("#2A2420"));
				p.setPen(QColor("#9A918A"));
				p.drawText(tag, Qt::AlignCenter, t);
				right = tag.left() - 10;
			}

			// "Name just followed"
			const QString name = o["user"].toString();
			const QString text = o["text"].toString();
			p.setFont(HeatFont(15, QFont::Bold));
			const QFontMetrics nm = p.fontMetrics();
			const QString nameE = nm.elidedText(name, Qt::ElideRight, std::max(40, (right - x) / 2));
			p.setPen(QColor("#F4EEE9"));
			p.drawText(QRect(x, r.top(), right - x, kRowH), Qt::AlignVCenter | Qt::AlignLeft, nameE);
			x += nm.horizontalAdvance(nameE) + 6;
			p.setFont(HeatFont(14, QFont::DemiBold));
			p.setPen(QColor("#BDB2A8"));
			QString rest = text;
			const QString msg = o["message"].toString();
			if (!msg.isEmpty())
				rest += QStringLiteral(" · “%1”").arg(msg);
			p.drawText(QRect(x, r.top(), std::max(0, right - x), kRowH), Qt::AlignVCenter | Qt::AlignLeft,
				   p.fontMetrics().elidedText(rest, Qt::ElideRight, std::max(0, right - x)));
		}
	}

private:
	void Relayout()
	{
		setMinimumHeight(std::max(1, int(items.size())) * kRowH);
		setMaximumHeight(items.isEmpty() ? QWIDGETSIZE_MAX : int(items.size()) * kRowH);
		updateGeometry();
		update();
	}

	QJsonArray items;
	QHash<QString, qint64> bornAt;
	QTimer flash;
	int hover = -1;
};

/* The whole panel: a slim header (HEAT, how many, Test and Clear) over the list. */
class HeatPanel : public QWidget {
public:
	explicit HeatPanel(QWidget *parent) : QWidget(parent)
	{
		setObjectName(QStringLiteral("coalHeat"));
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(QStringLiteral(
			"#coalHeat { background: #120E0C; border: 1px solid #2A221D; }"
			"#coalHeatHead { background: #16120F; border-bottom: 1px solid #2A221D; }"
			"#coalHeatTitle { color: #F4EEE9; font-family: CoalDisplay; font-size: 20px; letter-spacing: 1px; }"
			"#coalHeatCount { color: #6E655E; font-family: CoalBody; font-size: 13px; font-weight: 600; }"
			"#coalHeat QPushButton { background: #1F1814; color: #D9D0C9; border: 1px solid #3A2E26; border-radius: 0px;"
			" padding: 3px 12px; font-family: CoalBody; font-size: 12px; font-weight: 700; letter-spacing: 1px; }"
			"#coalHeat QPushButton:hover { border-color: #F2600F; color: #FFFFFF; }"
			"#coalHeat QScrollArea { background: #120E0C; border: 0; }"
			"#coalHeat QScrollBar:vertical { background: #120E0C; width: 8px; margin: 0; }"
			"#coalHeat QScrollBar::handle:vertical { background: #3A2E26; min-height: 24px; border-radius: 0px; }"
			"#coalHeat QScrollBar::handle:vertical:hover { background: #F2600F; }"
			"#coalHeat QScrollBar::add-line:vertical, #coalHeat QScrollBar::sub-line:vertical { height: 0; }"));
		auto *v = new QVBoxLayout(this);
		v->setContentsMargins(0, 0, 0, 0);
		v->setSpacing(0);

		auto *head = new QWidget(this);
		head->setObjectName(QStringLiteral("coalHeatHead"));
		head->setAttribute(Qt::WA_StyledBackground);
		head->setFixedHeight(32);
		auto *h = new QHBoxLayout(head);
		h->setContentsMargins(10, 0, 8, 0);
		h->setSpacing(8);
		auto *flame = new QLabel(head);
		flame->setPixmap(Flame(16));
		h->addWidget(flame);
		auto *title = new QLabel(QStringLiteral("HEAT"), head);
		title->setObjectName(QStringLiteral("coalHeatTitle"));
		h->addWidget(title);
		count = new QLabel(head);
		count->setObjectName(QStringLiteral("coalHeatCount"));
		h->addWidget(count);
		h->addStretch(1);
		auto *test = new QPushButton(QStringLiteral("TEST"), head);
		test->setToolTip(QStringLiteral("Add a few sample events to see how Heat looks"));
		test->setCursor(Qt::PointingHandCursor);
		auto *clear = new QPushButton(QStringLiteral("CLEAR"), head);
		clear->setToolTip(QStringLiteral("Empty the feed"));
		clear->setCursor(Qt::PointingHandCursor);
		h->addWidget(test);
		h->addWidget(clear);
		v->addWidget(head);

		list = new HeatList(this);
		auto *scroll = new QScrollArea(this);
		scroll->setWidget(list);
		scroll->setWidgetResizable(true);
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		scroll->setFrameShape(QFrame::NoFrame);
		v->addWidget(scroll, 1);

		connect(test, &QPushButton::clicked, this, []() { CoalHubAsk("heat", "test", QJsonObject{{"count", 3}}, [](bool, const QJsonObject &, const QString &) {}); });
		connect(clear, &QPushButton::clicked, this, []() { CoalHubAsk("heat", "clear", {}, [](bool, const QJsonObject &, const QString &) {}); });

		// "2m ago" keeps moving
		tick.setInterval(30000);
		connect(&tick, &QTimer::timeout, list, [this]() { list->update(); });
		tick.start();
		UpdateCount();
	}

	void SetItems(const QJsonArray &a)
	{
		list->SetItems(a);
		UpdateCount();
	}
	void Add(const QJsonObject &o)
	{
		list->Add(o);
		UpdateCount();
	}

private:
	static QPixmap Flame(int size)
	{
		const qreal dpr = 2.0;
		QPixmap px(int(size * dpr), int(size * dpr));
		px.setDevicePixelRatio(dpr);
		px.fill(Qt::transparent);
		QPainter g(&px);
		g.setRenderHint(QPainter::Antialiasing);
		QPainterPath f;
		const qreal s = size;
		f.moveTo(s * .5, s * .02);
		f.cubicTo(s * .62, s * .3, s * .92, s * .42, s * .88, s * .7);
		f.cubicTo(s * .84, s * .92, s * .66, s * .99, s * .5, s * .99);
		f.cubicTo(s * .3, s * .99, s * .12, s * .86, s * .12, s * .64);
		f.cubicTo(s * .12, s * .46, s * .26, s * .36, s * .32, s * .24);
		f.cubicTo(s * .38, s * .38, s * .44, s * .42, s * .5, s * .44);
		f.cubicTo(s * .46, s * .3, s * .46, s * .16, s * .5, s * .02);
		g.fillPath(f, QColor("#F2600F"));
		QPainterPath c;
		c.addEllipse(QPointF(s * .5, s * .74), s * .16, s * .2);
		g.fillPath(c, QColor("#FFB27A"));
		return px;
	}
	void UpdateCount()
	{
		const int n = list->Count();
		count->setText(n ? QStringLiteral("· %1 event%2").arg(n).arg(n == 1 ? "" : "s") : QString());
	}

	HeatList *list;
	QLabel *count;
	QTimer tick;
};

QPointer<HeatPanel> &Panel()
{
	static QPointer<HeatPanel> p;
	return p;
}

} // namespace

/* Grab bar above or below Heat. Above: Heat against the preview. Below: Heat against the bottom row
   (the docks get shorter and Heat taller by the same amount, so the preview stays put). */
class CoalHeatGrip : public QWidget {
public:
	CoalHeatGrip(QMainWindow *main, QWidget *heat, QList<QDockWidget *> docks, bool below, QWidget *parent)
		: QWidget(parent),
		  main(main),
		  heat(heat),
		  docks(docks),
		  below(below)
	{
		setObjectName(QStringLiteral("coalPreviewGrip"));
		setFixedHeight(10);
		setCursor(Qt::SizeVerCursor);
		setAttribute(Qt::WA_Hover);
		setToolTip(below ? QStringLiteral("Drag to resize Heat and the panels below")
				 : QStringLiteral("Drag to resize Heat and the preview"));
		frameTimer.setSingleShot(true);
		frameTimer.setTimerType(Qt::PreciseTimer);
		frameTimer.setInterval(16);
		connect(&frameTimer, &QTimer::timeout, this, [this]() { Apply(); });
	}

protected:
	void enterEvent(QEnterEvent *) override { update(); }
	void leaveEvent(QEvent *) override { update(); }
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		const bool hot = underMouse() || dragging;
		const int cy = height() / 2;
		if (hot) {
			QColor line(0xF2, 0x60, 0x0F);
			line.setAlphaF(dragging ? 0.9 : 0.55);
			p.fillRect(QRect(0, cy - 1, width(), 2), line);
		}
		p.fillRect(QRect(width() / 2 - 22, cy - 2, 44, 4), hot ? QColor(0xF2, 0x60, 0x0F) : QColor(0x4A, 0x3B, 0x30));
	}
	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton || !heat || !heat->isVisible())
			return;
		dragging = true;
		startY = e->globalPosition().y();
		startHeat = heat->height();
		startDock = !docks.isEmpty() && docks.first()->isVisible() && !docks.first()->isFloating() ? docks.first()->height() : -1;
		update();
	}
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!dragging)
			return;
		dy = int(e->globalPosition().y() - startY);
		if (!frameTimer.isActive())
			frameTimer.start();
	}
	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (dragging) {
			frameTimer.stop();
			Apply();
			config_set_int(App()->GetUserConfig(), kSection, kHeightKey, heat->height());
		}
		dragging = false;
		update();
	}

private:
	void Apply()
	{
		const int maxHeat = std::max(kMinHeight, main->height() - 420);
		if (!below) {
			// moving the bar up makes Heat taller and the preview shorter
			heat->setFixedHeight(std::clamp(startHeat - dy, kMinHeight, maxHeat));
			return;
		}
		if (startDock < 0) {
			heat->setFixedHeight(std::clamp(startHeat + dy, kMinHeight, maxHeat));
			return;
		}
		// moving the bar down makes Heat taller and the bottom row shorter by the same amount
		int d = dy;
		d = std::max(d, kMinHeight - startHeat); // Heat can't go below its minimum
		d = std::min(d, startDock - 80);          // the bottom row keeps at least 80 px
		d = std::min(d, maxHeat - startHeat);
		heat->setFixedHeight(startHeat + d);
		QList<int> sizes;
		for (int i = 0; i < docks.size(); ++i)
			sizes << startDock - d;
		main->resizeDocks(docks, sizes, Qt::Vertical);
	}

	QMainWindow *main;
	QPointer<QWidget> heat;
	QList<QDockWidget *> docks;
	bool below;
	bool dragging = false;
	qreal startY = 0;
	int startHeat = 0, startDock = 0, dy = 0;
	QTimer frameTimer;
};

/* Puts Heat into the central column right under the preview, with a grab bar on each side, and a
   checkable "Heat (activity feed)" in the Docks menu. previewGrip is the plain grab bar that's used
   instead while Heat is hidden. Returns the panel. */
QWidget *CoalSetupHeat(QMainWindow *main, QVBoxLayout *central, QWidget *preview, QWidget *previewGrip, QList<QDockWidget *> docks,
		       QMenu *menu)
{
	auto *panel = new HeatPanel(central->parentWidget());
	Panel() = panel;
	config_set_default_int(App()->GetUserConfig(), kSection, kHeightKey, kDefaultHeight);
	config_set_default_bool(App()->GetUserConfig(), kSection, kShownKey, true);
	panel->setFixedHeight(std::max<int>(kMinHeight, (int)config_get_int(App()->GetUserConfig(), kSection, kHeightKey)));
	auto *above = new CoalHeatGrip(main, panel, docks, false, central->parentWidget());
	auto *under = new CoalHeatGrip(main, panel, docks, true, central->parentWidget());
	const int at = central->indexOf(preview) + 1;
	central->insertWidget(at, above);
	central->insertWidget(at + 1, panel);
	central->insertWidget(at + 2, under);

	const bool shown = config_get_bool(App()->GetUserConfig(), kSection, kShownKey);
	// With Heat hidden, the plain preview grab bar is back (preview against the bottom row).
	QPointer<QWidget> plain = previewGrip;
	auto show = [panel, above, under, plain](bool on) {
		panel->setVisible(on);
		above->setVisible(on);
		under->setVisible(on);
		if (plain)
			plain->setVisible(!on);
		config_set_bool(App()->GetUserConfig(), kSection, kShownKey, on);
	};
	show(shown);
	if (menu) {
		QAction *a = menu->addAction(QStringLiteral("Heat (activity feed)"));
		a->setCheckable(true);
		a->setChecked(shown);
		QObject::connect(a, &QAction::toggled, panel, show);
	}
	// The Hub may have started first: ask for what it already has.
	QTimer::singleShot(4000, panel, []() {
		CoalHubAsk("heat", "list", {}, [](bool ok, const QJsonObject &d, const QString &) {
			if (ok && Panel())
				Panel()->SetItems(d["items"].toArray());
		});
	});
	return panel;
}

/* coal.heat from Coal Hub. */
bool CoalHeatHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply)
{
	if (req != "coal.heat")
		return false;
	if (Panel()) {
		if (d.contains("items"))
			Panel()->SetItems(d["items"].toArray());
		if (d.contains("add"))
			Panel()->Add(d["add"].toObject());
	}
	reply(true, QJsonObject{{"shown", Panel() && Panel()->isVisible()}});
	return true;
}
