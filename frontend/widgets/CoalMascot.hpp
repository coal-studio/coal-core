#pragma once

/* Coal, the assistant mascot. The real character art (front T-pose from the character sheet)
 * is cut into a rig: head, torso, upper arms, forearms (elbows) and legs, each with a joint. Every mood has a
 * pose the parts ease toward (arms at sides, waving, cheering, shrugging...), the whole body
 * breathes and bobs, the headset lights pulse, and the eyes are drawn on the face in the
 * sheet's style.
 * Bust mode shows head and shoulders for small spots. Moods:
 *   Idle      breathing bob, random blinks, eyes glance around
 *   Listening leans in, eyes wide
 *   Thinking  eyes become dashes, headset light pulses
 *   Talking   quicker bob while a reply types out
 *   Happy     ^ ^ eyes, a hop and ember sparks
 *   Oops      o o eyes and a little shake
 *   Wink      one eye winks (the "you're all set" moment)
 */

#include <QElapsedTimer>
#include <QPixmap>
#include <QTimer>
#include <QVector>
#include <QWidget>

class CoalMascot : public QWidget {
	Q_OBJECT

signals:
	void clicked();

public:
	enum class Mood { Idle, Listening, Thinking, Talking, Happy, Oops, Wink };

	explicit CoalMascot(QWidget *parent = nullptr);

	void setMood(Mood m);
	Mood mood() const { return currentMood; }
	/* Plays a mood for a while, then goes back to Idle. */
	void flash(Mood m, int ms = 1800);

	QSize sizeHint() const override { return QSize(120, 120); }
	/* Head and shoulders only (for small spots like the starter banner). */
	void setBust(bool on)
	{
		bust = on;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	struct Spark {
		float x, y, vx, vy, life;
	};
	void tick();

	Mood currentMood = Mood::Idle;
	QTimer frameTimer, moodTimer;
	QElapsedTimer clock;
	double moodStart = 0;
	double nextBlink = 2.5, blinkStart = -10;
	double nextGlance = 1.5;
	float glanceX = 0, glanceTarget = 0;
	QVector<Spark> sparks;
	QPixmap parts[8]; // head, torso, upperL, upperR, foreL, foreR, legL, legR
	double ang[8] = {0, 0, -72, 72, 15, -15, 0, 0}; // joint angles, eased toward each mood's pose
	double lastTick = 0;
	bool bust = false;
};
