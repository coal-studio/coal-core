#include "CoalMascot.hpp"

#include <QMouseEvent>

#include <QPainter>
#include <QPainterPath>
#include <QRandomGenerator>
#include <QtMath>

namespace {
const QColor kOrange(0xF2, 0x6B, 0x0F);
const QColor kOrangeLight(0xFF, 0x9A, 0x5C);

double rnd(double a, double b)
{
	return a + QRandomGenerator::global()->generateDouble() * (b - a);
}

} // namespace

CoalMascot::CoalMascot(QWidget *parent) : QWidget(parent)
{
	setAttribute(Qt::WA_TranslucentBackground);
	setMinimumSize(48, 48);
	clock.start();
	frameTimer.setInterval(16);
	connect(&frameTimer, &QTimer::timeout, this, [this]() { tick(); });
	frameTimer.start();
	moodTimer.setSingleShot(true);
	connect(&moodTimer, &QTimer::timeout, this, [this]() { setMood(Mood::Idle); });
}

void CoalMascot::setMood(Mood m)
{
	moodTimer.stop();
	currentMood = m;
	moodStart = clock.elapsed() / 1000.0;
	if (m == Mood::Happy)
		for (int i = 0; i < 14; i++)
			sparks.push_back({float(rnd(55, 145)), float(rnd(70, 140)), float(rnd(-25, 25)),
					  float(rnd(-90, -45)), float(rnd(0.6, 1.1))});
	update();
}

void CoalMascot::flash(Mood m, int ms)
{
	setMood(m);
	moodTimer.start(ms);
}

void CoalMascot::tick()
{
	if (!isVisible())
		return;
	const double t = clock.elapsed() / 1000.0;
	const double dt = qMin(0.05, t - lastTick);
	lastTick = t;

	if (t > nextBlink) {
		blinkStart = t;
		nextBlink = t + rnd(2.2, 5.5);
	}
	if (t > nextGlance) {
		glanceTarget = currentMood == Mood::Idle ? float(rnd(-4, 4)) : 0.0f;
		nextGlance = t + rnd(1.2, 3.5);
	}
	glanceX += (glanceTarget - glanceX) * float(qMin(1.0, dt * 6));

	for (Spark &s : sparks) {
		s.x += s.vx * dt;
		s.y += s.vy * dt;
		s.vy += 30 * dt;
		s.life -= dt;
	}
	sparks.erase(std::remove_if(sparks.begin(), sparks.end(), [](const Spark &s) { return s.life <= 0; }),
		     sparks.end());
	update();
}

void CoalMascot::paintEvent(QPaintEvent *)
{
	static const char *names[8] = {"head", "torso", "upperL", "upperR", "foreL", "foreR", "legL", "legR"};
	if (parts[0].isNull())
		for (int i = 0; i < 8; i++)
			parts[i] = QPixmap(QStringLiteral(":/res/images/coal/mascot_%1.png").arg(names[i]));
	enum { Head, Torso, UpperL, UpperR, ForeL, ForeR, LegL, LegR };
	// Joints, in the art's 350x410 units (the part images are stored at 2x): neck, waist,
	// shoulders, elbows (forearms bend there), hips.
	static const QPointF pivot[8] = {{175, 184}, {175, 292}, {134, 202}, {216, 202},
					 {90, 200.7}, {260, 201.3}, {143, 285}, {207, 285}};

	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	const double t = clock.elapsed() / 1000.0;
	const double since = t - moodStart;

	// ---- the pose for this mood (degrees; Qt rotates clockwise) ----
	// Idle: arms relaxed at his sides with a soft elbow bend, swaying with his breathing.
	double target[8] = {qSin(t * 1.3) * 1.5, 0, -72 + qSin(t * 2.0) * 3, 72 - qSin(t * 2.0 + 0.6) * 3,
			    15 + qSin(t * 2.0) * 3, -15 - qSin(t * 2.0 + 0.6) * 3, 0, 0};
	bool frontL = false, frontR = false; // raised arms are drawn in front of the head
	double bob = qSin(t * 2.0) * 2.5, breathe = qSin(t * 2.0) * 0.012, dx = 0, lean = 0;
	switch (currentMood) {
	case Mood::Listening:
		lean = -3;
		target[Head] = -7;
		target[UpperL] = -66;
		target[UpperR] = 66;
		target[ForeL] = 22;
		target[ForeR] = -22;
		break;
	case Mood::Thinking:
		target[Head] = 7 + qSin(t * 1.5) * 2;
		target[UpperL] = -74;
		target[UpperR] = 74;
		target[ForeL] = 10;
		target[ForeR] = -10;
		break;
	case Mood::Talking:
		bob = qSin(t * 9.0) * 2.0;
		target[Head] = qSin(t * 4.5) * 3;
		target[UpperL] = -62 + qSin(t * 5.0) * 10; // talking with his hands
		target[UpperR] = 62 - qSin(t * 5.0 + 1.7) * 10;
		target[ForeL] = 30 + qSin(t * 5.0 + 0.8) * 18;
		target[ForeR] = -30 - qSin(t * 5.0 + 2.5) * 18;
		break;
	case Mood::Happy:
		frontL = frontR = true; // cheering: elbows bent, hands up by his head
		target[UpperL] = 20 + qSin(t * 12.0) * 8;
		target[UpperR] = -20 - qSin(t * 12.0) * 8;
		target[ForeL] = 70;
		target[ForeR] = -70;
		target[Head] = qSin(t * 6.0) * 4;
		target[LegL] = qSin(t * 12.0) * 6;
		target[LegR] = -qSin(t * 12.0) * 6;
		if (since < 1.2)
			bob -= qAbs(qSin(since * 7.0)) * 16.0 * (1.0 - since / 1.2);
		break;
	case Mood::Oops:
		target[UpperL] = -25; // shrug, palms out
		target[UpperR] = 25;
		target[ForeL] = -40;
		target[ForeR] = 40;
		target[Head] = -6;
		if (since < 0.6)
			dx = qSin(since * 45.0) * 5.0 * (1.0 - since / 0.6);
		break;
	case Mood::Wink:
		frontR = true; // waving hello from the elbow
		target[UpperR] = -20;
		target[ForeR] = -55 + qSin(t * 11.0) * 16;
		target[Head] = 5;
		break;
	default:
		break;
	}
	for (int i = 0; i < 8; i++)
		ang[i] += (target[i] - ang[i]) * 0.22;

	// Fit: full body, or head and shoulders.
	const QRectF src = bust ? QRectF(40, 0, 270, 240) : QRectF(0, 0, 350, 410);
	const double pad = bust ? 0.06 : 0.1;
	const double scale = qMin(width() / src.width(), height() / (src.height() * (1 + pad)));
	p.translate((width() - src.width() * scale) / 2, height() - src.height() * scale);
	p.scale(scale, scale);
	p.translate(-src.left(), -src.top());
	if (bust)
		p.setClipRect(src.adjusted(-20, -40, 20, 0));

	// Sparks rise behind him when he's happy.
	for (const Spark &s : sparks) {
		QColor c = s.life > 0.5 ? kOrangeLight : kOrange;
		c.setAlphaF(qBound(0.0, double(s.life), 1.0));
		p.setPen(Qt::NoPen);
		p.setBrush(c);
		p.drawEllipse(QPointF(s.x * 1.75, s.y * 1.6), 3.5, 3.5);
	}

	const double k = parts[0].width() / 350.0;
	auto blit = [&](int i) { p.drawPixmap(QRectF(0, 0, 350, 410), parts[i], QRectF(0, 0, 350 * k, 410 * k)); };
	auto around = [&](int joint) {
		p.translate(pivot[joint]);
		p.rotate(ang[joint]);
		p.translate(-pivot[joint]);
	};
	auto drawPart = [&](int i) {
		p.save();
		around(i);
		blit(i);
		p.restore();
	};
	// An arm: the forearm bends at the elbow (inside the shoulder's rotation), the upper arm
	// covers the elbow joint.
	auto drawArm = [&](int upper, int fore) {
		p.save();
		around(upper);
		p.save();
		around(fore);
		blit(fore);
		p.restore();
		blit(upper);
		p.restore();
	};

	// Whole body: lean from the feet, bob, breathe.
	p.save();
	const QPointF feet(175, 400);
	p.translate(feet.x() + dx, feet.y());
	p.rotate(lean);
	p.scale(1.0 - breathe * 0.5, 1.0 + breathe);
	p.translate(-feet.x(), -feet.y() + bob);

	drawPart(LegL);
	drawPart(LegR);
	if (!frontL)
		drawArm(UpperL, ForeL); // behind the torso's rounded shoulders
	if (!frontR)
		drawArm(UpperR, ForeR);
	drawPart(Torso);

	// Head, with its own tilt; the face details move with it.
	p.save();
	p.translate(pivot[Head]);
	p.rotate(ang[Head]);
	p.translate(-pivot[Head]);
	p.drawPixmap(QRectF(0, 0, 350, 410), parts[Head], QRectF(0, 0, 350 * k, 410 * k));
	// ---- headset lights pulse while thinking ----
	if (currentMood == Mood::Thinking) {
		const double pulse = 0.5 + 0.5 * qSin(t * 5.0);
		for (QPointF c : {QPointF(75, 120), QPointF(272, 120)}) {
			QRadialGradient g(c, 26);
			QColor a = kOrangeLight;
			a.setAlphaF(0.55 * pulse);
			g.setColorAt(0, a);
			a.setAlphaF(0);
			g.setColorAt(1, a);
			p.setPen(Qt::NoPen);
			p.setBrush(g);
			p.drawEllipse(c, 26, 26);
		}
	}

	// ---- eyes, in the sheet's style ----
	const double blinkT = t - blinkStart;
	double open = 1.0;
	if (blinkT >= 0 && blinkT < 0.16)
		open = 0.1 + 0.9 * qAbs(blinkT - 0.08) / 0.08;
	const double ey = 132, lx = 140.5 + glanceX, rx = 205.5 + glanceX;
	QLinearGradient eg(0, ey - 15, 0, ey + 15);
	eg.setColorAt(0, QColor(0xFA, 0xFA, 0xFA));
	eg.setColorAt(1, QColor(0xD6, 0xD6, 0xD6));

	auto slanted = [&](double cx, bool left, double grow) {
		// Determined eye: rounded, the inner corner lower than the outer one (like the sheet).
		const double s = left ? 1 : -1, w = 17 * grow, h = 12.5 * grow * open;
		QPainterPath e;
		e.moveTo(cx - s * w, ey - h * 0.95);
		e.quadTo(cx - s * w * 0.2, ey - h * 0.65, cx + s * w, ey - h * 0.05);
		e.quadTo(cx + s * w * 1.02, ey + h, cx + s * w * 0.55, ey + h);
		e.lineTo(cx - s * w * 0.7, ey + h);
		e.quadTo(cx - s * w * 1.08, ey + h * 0.95, cx - s * w, ey - h * 0.95);
		p.setPen(Qt::NoPen);
		p.setBrush(eg);
		p.drawPath(e);
	};
	auto stroke = [&](double w) {
		p.setPen(QPen(QColor(0xF2, 0xF2, 0xF2), w, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.setBrush(Qt::NoBrush);
	};

	switch (currentMood) {
	case Mood::Thinking:
		stroke(8);
		p.drawLine(QPointF(lx - 13, ey), QPointF(lx + 13, ey));
		p.drawLine(QPointF(rx - 13, ey), QPointF(rx + 13, ey));
		break;
	case Mood::Happy:
		stroke(7);
		for (double cx : {lx, rx}) {
			QPainterPath a;
			a.moveTo(cx - 13, ey + 6);
			a.lineTo(cx, ey - 7);
			a.lineTo(cx + 13, ey + 6);
			p.drawPath(a);
		}
		break;
	case Mood::Oops:
		stroke(6.5);
		p.drawEllipse(QPointF(lx, ey), 10, 10 * open);
		p.drawEllipse(QPointF(rx, ey), 10, 10 * open);
		break;
	case Mood::Wink: {
		slanted(lx, true, 1.0);
		stroke(6.5);
		QPainterPath c;
		c.moveTo(rx + 13, ey - 9);
		c.lineTo(rx - 6, ey);
		c.lineTo(rx + 13, ey + 9);
		p.drawPath(c);
		break;
	}
	case Mood::Listening:
		slanted(lx, true, 1.12);
		slanted(rx, false, 1.12);
		break;
	default:
		slanted(lx, true, 1.0);
		slanted(rx, false, 1.0);
		break;
	}
	p.restore(); // head
	if (frontL)
		drawArm(UpperL, ForeL);
	if (frontR)
		drawArm(UpperR, ForeR);
	p.restore(); // body
}

void CoalMascot::mouseReleaseEvent(QMouseEvent *e)
{
	if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint()))
		emit clicked();
	QWidget::mouseReleaseEvent(e);
}
