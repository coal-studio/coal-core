/* See-through windows for Coal Hub (used by Coal HUD).
 *
 * What a HUD shows (which chats, viewer counts, fading, alerts, layouts) is decided by Coal Hub
 * (server/hub/services/hud.mjs), outside this open-source app. The app only offers a plain drawing
 * surface, coal.window:
 *  - Always on top and click-through: clicks go to the game underneath.
 *  - Private: on Windows 10 2004+ it's hidden from screen capture (SetWindowDisplayAffinity), so it never
 *    shows up on stream, even with Display Capture. It doesn't touch the game (no injection).
 *  - Edit mode lets you drag and resize it; the new geometry goes back to the Hub ("CoalWindow").
 *  - It draws the frame it's given: a row of pills (a dot or a small mark and text) and lines of colored
 *    text with a mark, each with its own opacity, newest at the bottom.
 *
 * coal.window {id, show, edit, close, geometry {x, y, w, h}, frame {bg, opacity, font, spacing, pills, lines, hint}}
 */

#include "OBSBasic.hpp"

#include <algorithm>
#include <climits>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QScreen>
#include <QTextDocument>
#include <QTimer>

#ifdef _WIN32
#include <windows.h>
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#endif

void CoalHubEmit(const QString &event, const QJsonObject &data);

namespace {

/* A small square mark: {bg, glyph: "bars" | "play" | "dot" | one letter, fg}. */
void DrawMark(QPainter &p, const QRectF &r, const QJsonObject &m)
{
	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(m["bg"].toString("#FF6A1A")));
	p.drawRoundedRect(r, r.height() * 0.25, r.height() * 0.25);
	const QColor fg(m["fg"].toString("#FFFFFF"));
	p.setPen(QPen(fg, 1.4));
	p.setBrush(Qt::NoBrush);
	const QPointF c = r.center();
	const qreal s = r.height() * 0.28;
	const QString glyph = m["glyph"].toString("dot");
	if (glyph == "play") {
		QPainterPath tri;
		tri.moveTo(c.x() - s * 0.7, c.y() - s);
		tri.lineTo(c.x() + s, c.y());
		tri.lineTo(c.x() - s * 0.7, c.y() + s);
		tri.closeSubpath();
		p.fillPath(tri, fg);
	} else if (glyph == "bars") {
		p.drawLine(QPointF(c.x() - s * 0.4, c.y() - s * 0.5), QPointF(c.x() - s * 0.4, c.y() + s * 0.2));
		p.drawLine(QPointF(c.x() + s * 0.4, c.y() - s * 0.5), QPointF(c.x() + s * 0.4, c.y() + s * 0.2));
	} else if (glyph.size() == 1) {
		QFont f = p.font();
		f.setBold(true);
		f.setPixelSize(int(r.height() * 0.7));
		p.setFont(f);
		p.drawText(r, Qt::AlignCenter, glyph);
	} else {
		p.setBrush(fg);
		p.drawEllipse(c, s * 0.5, s * 0.5);
	}
	p.restore();
}

class HubWindow : public QWidget {
public:
	explicit HubWindow(const QString &id) : QWidget(nullptr), id(id)
	{
		setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool | Qt::WindowDoesNotAcceptFocus |
			       Qt::WindowTransparentForInput);
		setAttribute(Qt::WA_TranslucentBackground);
		setAttribute(Qt::WA_ShowWithoutActivating);
		setAttribute(Qt::WA_NoSystemBackground);
		setWindowTitle(QStringLiteral("Coal HUD"));
		setMouseTracking(true);
		resize(380, 420);
#ifdef _WIN32
		topmost.setInterval(3000);
		connect(&topmost, &QTimer::timeout, this, [this]() {
			if (isVisible())
				SetWindowPos((HWND)winId(), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
		});
		topmost.start();
#endif
	}

	void SetGeometry(const QJsonObject &g)
	{
		QRect r(g.value("x").toInt(INT_MIN), g.value("y").toInt(INT_MIN), g.value("w").toInt(380), g.value("h").toInt(420));
		if (r.x() == INT_MIN || !OnSomeScreen(r)) {
			const QRect avail = QGuiApplication::primaryScreen()->availableGeometry();
			r.moveTopLeft(QPoint(avail.right() - r.width() - 24, avail.top() + 120));
		}
		if (!editing)
			setGeometry(r);
	}

	void SetFrame(const QJsonObject &f)
	{
		frame = f;
		update();
	}

	void SetEditing(bool on)
	{
		if (editing == on)
			return;
		editing = on;
		// Click-through comes off only while you're moving it.
		setWindowFlag(Qt::WindowTransparentForInput, !on);
		setWindowFlag(Qt::WindowDoesNotAcceptFocus, !on);
		if (shown)
			ShowNow();
		if (!on)
			Report(true);
		update();
	}

	void SetShown(bool on)
	{
		shown = on;
		if (on)
			ShowNow();
		else
			hide();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		p.setRenderHint(QPainter::TextAntialiasing);
		const int fontPx = std::clamp(frame.value("font").toInt(15), 8, 48);
		const int gap = std::clamp(frame.value("spacing").toInt(6), 0, 40);
		const qreal textAlpha = std::clamp(frame.value("opacity").toDouble(0.92), 0.0, 1.0);
		const int bgAlpha = std::clamp(frame.value("bg").toInt(90), 0, 255);
		const QRectF r = rect().adjusted(0.5, 0.5, -0.5, -0.5);
		if (bgAlpha > 0) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(12, 10, 9, bgAlpha));
			p.drawRoundedRect(r, 10, 10);
		}
		if (editing) {
			p.setBrush(QColor(12, 10, 9, 150));
			p.setPen(QPen(QColor(0xFF, 0x6A, 0x1A), 2, Qt::DashLine));
			p.drawRoundedRect(r.adjusted(1, 1, -1, -1), 10, 10);
		}

		QFont f = font();
		f.setPixelSize(fontPx);
		QFont smallFont = f;
		smallFont.setPixelSize(qMax(10, fontPx - 3));
		smallFont.setBold(true);
		p.setOpacity(textAlpha);

		// Pills along the top.
		qreal x = 12, y = 10;
		const qreal hh = smallFont.pixelSize() + 10;
		const QJsonArray pills = frame.value("pills").toArray();
		for (const QJsonValue &pv : pills) {
			const QJsonObject pill = pv.toObject();
			const QString text = pill["text"].toString();
			const bool mark = pill.contains("mark");
			p.setFont(smallFont);
			const qreal tw = QFontMetricsF(smallFont).horizontalAdvance(text);
			const qreal w = tw + (mark ? 30 : 22);
			if (x + w > width() - 8) {
				x = 12;
				y += hh + 4;
			}
			const QRectF pr(x, y, w, hh);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(20, 16, 14, 210));
			p.drawRoundedRect(pr, hh / 2, hh / 2);
			if (mark) {
				DrawMark(p, QRectF(x + 6, y + (hh - 14) / 2, 14, 14), pill["mark"].toObject());
			} else {
				p.setBrush(QColor(pill["dot"].toString("#6B635C")));
				p.drawEllipse(QPointF(x + 11, y + hh / 2), 4, 4);
			}
			p.setPen(QColor(0xF4, 0xEE, 0xE9));
			p.drawText(QRectF(x + (mark ? 24 : 18), y, tw + 4, hh), Qt::AlignVCenter, text);
			x += w + 6;
		}
		const qreal top = pills.isEmpty() ? 10 : y + hh + 8;

		// Lines, newest at the bottom.
		const QJsonArray lines = frame.value("lines").toArray();
		qreal bottom = height() - 10;
		const qreal wrapW = width() - 24 - 22;
		for (int i = lines.size() - 1; i >= 0; i--) {
			const QJsonObject l = lines[i].toObject();
			QString html;
			for (const QJsonValue &sv : l["segs"].toArray()) {
				const QJsonObject sg = sv.toObject();
				const QColor c(sg["c"].toString("#F4EEE9"));
				html += QString("<span style='color:%1;%2'>%3</span>")
						.arg(c.isValid() ? c.name() : QStringLiteral("#F4EEE9"), sg["b"].toBool() ? QStringLiteral("font-weight:700") : QString(),
						     sg["t"].toString().toHtmlEscaped());
			}
			QTextDocument doc;
			doc.setDefaultFont(f);
			doc.setDocumentMargin(0);
			doc.setTextWidth(wrapW);
			doc.setHtml(html);
			const qreal h = doc.size().height();
			if (bottom - h < top)
				break;
			p.setOpacity(textAlpha * std::clamp(l["alpha"].toDouble(1.0), 0.0, 1.0));
			if (l["event"].toBool()) {
				p.setPen(Qt::NoPen);
				p.setBrush(QColor(0xFF, 0x6A, 0x1A, 46));
				p.drawRoundedRect(QRectF(8, bottom - h - 3, width() - 16, h + 6), 6, 6);
			}
			DrawMark(p, QRectF(12, bottom - h + (fontPx * 1.3 - 14) / 2, 14, 14), l["mark"].toObject());
			p.save();
			p.translate(QPointF(12 + 20, bottom - h));
			doc.drawContents(&p);
			p.restore();
			bottom -= h + gap;
		}
		p.setOpacity(1);
		if (editing) {
			p.setFont(smallFont);
			p.setPen(QColor(0xFF, 0xB2, 0x7A));
			p.drawText(rect().adjusted(10, 0, -10, -8), Qt::AlignBottom | Qt::AlignHCenter,
				   QStringLiteral("Drag to move · drag the corner to resize · double-click when done"));
			p.setBrush(QColor(0xFF, 0x6A, 0x1A));
			p.setPen(Qt::NoPen);
			QPainterPath grip;
			grip.moveTo(width() - 4, height() - 18);
			grip.lineTo(width() - 4, height() - 4);
			grip.lineTo(width() - 18, height() - 4);
			grip.closeSubpath();
			p.drawPath(grip);
		} else if (!frame.value("hint").toString().isEmpty()) {
			p.setFont(smallFont);
			p.setPen(QColor(0x9C, 0x91, 0x88));
			p.drawText(rect(), Qt::AlignCenter, frame.value("hint").toString());
		}
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		if (!editing)
			return;
		pressPos = e->globalPosition().toPoint();
		startGeo = geometry();
		resizing = e->position().x() > width() - 22 && e->position().y() > height() - 22;
	}

	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!editing)
			return;
		const bool corner = e->position().x() > width() - 22 && e->position().y() > height() - 22;
		setCursor(resizing || corner ? Qt::SizeFDiagCursor : Qt::SizeAllCursor);
		if (!(e->buttons() & Qt::LeftButton))
			return;
		const QPoint d = e->globalPosition().toPoint() - pressPos;
		if (resizing)
			resize(qMax(220, startGeo.width() + d.x()), qMax(140, startGeo.height() + d.y()));
		else
			move(startGeo.topLeft() + d);
	}

	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (editing)
			Report(false);
		resizing = false;
	}

	void mouseDoubleClickEvent(QMouseEvent *) override
	{
		if (editing)
			SetEditing(false);
	}

private:
	static bool OnSomeScreen(const QRect &g)
	{
		for (QScreen *s : QGuiApplication::screens())
			if (s->availableGeometry().intersects(g.adjusted(40, 40, -40, -40)))
				return true;
		return false;
	}

	void ShowNow()
	{
		show();
#ifdef _WIN32
		HWND h = (HWND)winId();
		// Hidden from OBS Display Capture, Discord screen share and screenshots (Windows 10 2004 and newer).
		if (!SetWindowDisplayAffinity(h, WDA_EXCLUDEFROMCAPTURE))
			SetWindowDisplayAffinity(h, WDA_MONITOR);
		SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
#endif
		if (editing) {
			raise();
			activateWindow();
		}
	}

	void Report(bool editDone)
	{
		const QRect g = geometry();
		QJsonObject o{{"id", id}, {"geometry", QJsonObject{{"x", g.x()}, {"y", g.y()}, {"w", g.width()}, {"h", g.height()}}}};
		if (editDone)
			o["editDone"] = true;
		CoalHubEmit(QStringLiteral("CoalWindow"), o);
	}

	QString id;
	QJsonObject frame;
	QTimer topmost;
	bool editing = false, shown = false, resizing = false;
	QPoint pressPos;
	QRect startGeo;
};

QHash<QString, QPointer<HubWindow>> &Windows()
{
	static QHash<QString, QPointer<HubWindow>> w;
	return w;
}

} // namespace

bool CoalHudHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply)
{
	if (req != "coal.window")
		return false;
	const QString id = d["id"].toString(QStringLiteral("hud"));
	QPointer<HubWindow> &w = Windows()[id];
	if (d["close"].toBool()) {
		delete w.data();
		Windows().remove(id);
		reply(true, {});
		return true;
	}
	if (!w)
		w = new HubWindow(id);
	if (d.contains("geometry"))
		w->SetGeometry(d["geometry"].toObject());
	if (d.contains("frame"))
		w->SetFrame(d["frame"].toObject());
	if (d.contains("edit"))
		w->SetEditing(d["edit"].toBool());
	if (d.contains("show"))
		w->SetShown(d["show"].toBool());
	const QRect g = w->geometry();
	reply(true, QJsonObject{{"geometry", QJsonObject{{"x", g.x()}, {"y", g.y()}, {"w", g.width()}, {"h", g.height()}}}});
	return true;
}

/* Coal HUD is an App Store app run by Coal Hub; its settings page is the Hub's "app-coal-hud". */
void CoalRegisterHubApp(const QString &slug); // OBSBasic_CoalHub.cpp

void CoalRegisterHud()
{
	CoalRegisterHubApp(QStringLiteral("coal-hud"));
}

/* When Coal closes, the windows go with it. */
void CoalCloseHubWindows()
{
	for (auto &w : Windows())
		delete w.data();
	Windows().clear();
}
