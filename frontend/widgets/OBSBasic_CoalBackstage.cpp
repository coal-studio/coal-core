/* Coal Backstage: Coal's take on Studio Mode.
 *
 * Turn Backstage on and the editor shows two pictures: Backstage (left, private) where you switch
 * scenes, move sources and change effects, and Live (right) which is what viewers see. Nothing you do
 * Backstage reaches viewers until you press "Send to Live", which plays the transition you picked.
 * It's OBS's Preview/Program mode underneath, so hotkeys, the T-bar and plugins keep working.
 */

#include "OBSBasic.hpp"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

/* Coal ships with the transitions people expect: Fade and Cut come with OBS, and Slide and Swipe
   (built into OBS but normally added by hand) are added once per scene collection. */
void OBSBasic::CoalEnsureTransitions()
{
	struct Want {
		const char *id, *name;
	};
	for (const Want &w : {Want{"slide_transition", "Slide"}, Want{"swipe_transition", "Swipe"}}) {
		bool have = false;
		for (auto &[uuid, tr] : transitions)
			have |= strcmp(obs_source_get_unversioned_id(tr), w.id) == 0;
		if (have || FindTransition(w.name))
			continue;
		OBSSourceAutoRelease tr = obs_source_create_private(w.id, w.name, nullptr);
		if (!tr)
			continue;
		InitTransition(tr);
		const std::string uuid = obs_source_get_uuid(tr);
		transitions.insert({uuid, OBSSource(tr.Get())});
		transitionNameToUuids.insert({w.name, uuid});
		transitionUuids.push_back(uuid);
		emit TransitionAdded(QString::fromUtf8(w.name), QString::fromStdString(uuid));
	}
}

/* Transition style + length, shown under Send to Live. Kept in step with the Transitions dock. */
QWidget *OBSBasic::CoalMakeTransitionControls(QWidget *parent)
{
	auto *box = new QWidget(parent);
	box->setObjectName(QStringLiteral("coalTransitionPicker"));
	auto *l = new QVBoxLayout(box);
	l->setContentsMargins(0, 2, 0, 0);
	l->setSpacing(4);
	auto *label = new QLabel(QStringLiteral("TRANSITION"), box);
	label->setObjectName(QStringLiteral("coalFieldLabel"));
	l->addWidget(label);
	auto *style = new QComboBox(box);
	style->setToolTip(QStringLiteral("How Backstage changes over to Live"));
	l->addWidget(style);
	auto *row = new QHBoxLayout();
	auto *len = new QSpinBox(box);
	len->setRange(50, 20000);
	len->setSingleStep(50);
	len->setSuffix(QStringLiteral(" ms"));
	len->setToolTip(QStringLiteral("How long the transition takes"));
	row->addWidget(len, 1);
	l->addLayout(row);

	auto fill = [this, style]() {
		const QSignalBlocker block(style);
		style->clear();
		OBSSource cur = GetCurrentTransition();
		for (const std::string &uuid : transitionUuids) {
			auto it = transitions.find(uuid);
			if (it == transitions.end())
				continue;
			style->addItem(QString::fromUtf8(obs_source_get_name(it->second)), QString::fromStdString(uuid));
			if (it->second.Get() == cur.Get())
				style->setCurrentIndex(style->count() - 1);
		}
	};
	fill();
	len->setValue(GetTransitionDuration());

	connect(style, &QComboBox::activated, this,
		[this, style](int i) { UpdateCurrentTransition(style->itemData(i).toString().toStdString(), true); });
	connect(len, &QSpinBox::valueChanged, this, [this](int v) { SetTransitionDuration(v); });
	connect(this, &OBSBasic::TransitionAdded, style, fill);
	connect(this, &OBSBasic::TransitionRemoved, style, fill);
	connect(this, &OBSBasic::TransitionRenamed, style, fill);
	connect(this, &OBSBasic::CurrentTransitionChanged, style, fill);
	connect(this, &OBSBasic::TransitionDurationChanged, len, [len](const int &v) {
		const QSignalBlocker block(len);
		len->setValue(v);
	});
	return box;
}

/* The Backstage on/off button sits with Clip It and Record. */
void OBSBasic::CoalSetupBackstage(QGridLayout *grid)
{
	auto *btn = new QPushButton(QStringLiteral("Backstage"), this);
	btn->setObjectName(QStringLiteral("coalBackstageButton"));
	btn->setCheckable(true);
	btn->setCursor(Qt::PointingHandCursor);
	btn->setIcon(QIcon(QStringLiteral(":/res/images/coal/backstage.svg")));
	btn->setIconSize(QSize(20, 20));
	btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	btn->setToolTip(QStringLiteral("Backstage: get the next scene ready in private, then press Send to Live"));
	btn->setChecked(IsPreviewProgramMode());
	connect(btn, &QPushButton::clicked, this, [this](bool on) { SetPreviewProgramMode(on); });
	connect(this, &OBSBasic::PreviewProgramModeChanged, btn, [btn](bool on) {
		const QSignalBlocker block(btn);
		btn->setChecked(on);
	});
	grid->addWidget(btn, 0, 0);
}
