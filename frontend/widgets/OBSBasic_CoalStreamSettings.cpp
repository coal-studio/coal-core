/******************************************************************************
 * Coal: Settings -> Stream, top part.
 *
 * Shows the CoalStudio.gg account and every stream destination pulled from it
 * (Twitch, YouTube, Kick, TikTok LIVE, Custom RTMP): linked or not, which one
 * Go Live uses, which ones to also stream to, Connect / Reconnect / Unlink.
 * Connecting opens CoalStudio.gg in the browser already signed in; the list
 * refreshes on its own when the account changes or the window gets focus.
 * OBS's own service / server / key fields stay below for streaming by hand.
 ******************************************************************************/

#include <utility/CoalAccount.hpp>
#include <obs-frontend-api.h>

#include <QButtonGroup>
#include <QCheckBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QTimer>
#include <QUrl>
#include <QPixmap>
#include <QVBoxLayout>

QPixmap CoalPlatformLogo(const QString &platform, int size, qreal dpr);

namespace {

struct PlatformInfo {
	const char *id;
	const char *name;
	const char *color;
	const char *ink;
	bool oauth; // signs in with the platform (else: key pasted on CoalStudio.gg)
};

const PlatformInfo kPlatforms[] = {
	{"twitch", "Twitch", "#9146FF", "#FFFFFF", true},
	{"youtube", "YouTube", "#FF0000", "#FFFFFF", true},
	{"kick", "Kick", "#53FC18", "#0B0B0B", true},
	{"tiktok", "TikTok LIVE", "#111111", "#FFFFFF", false},
	{"custom", "Custom RTMP", "#3A332E", "#FFFFFF", false},
};

const char *kStyle = R"(
#coalDest { background: transparent; }
#coalDest QFrame#card { background: #171412; border: 1px solid #2A2420; }
#coalDest QFrame#row { background: #1B1715; border: 1px solid #262019; }
#coalDest QFrame#upsell { background: #1E120A; border: 1px solid #FF6A1A; }
#coalDest QLabel#h { color: #EDE6DE; font-size: 15px; font-weight: 700; }
#coalDest QLabel#name { color: #EDE6DE; font-weight: 700; }
#coalDest QLabel#sub { color: #9C9188; }
#coalDest QLabel#err { color: #FF8A8A; }
#coalDest QLabel#pill { color: #160B04; background: #FF6A1A; padding: 1px 8px; font-weight: 700; }
#coalDest QLabel#mainPill { color: #FF8A3D; border: 1px solid #4A2A14; padding: 0 6px; }
#coalDest QPushButton { padding: 5px 14px; min-height: 22px; border-radius: 0; }
#coalDest QPushButton#primary { background: #FF6A1A; color: #160B04; border: 0; font-weight: 700; }
#coalDest QPushButton#primary:hover { background: #FF8A3D; }
#coalDest QPushButton#danger { color: #FF8A8A; }
)";

QString Cap(const QString &s)
{
	return s.left(1).toUpper() + s.mid(1);
}

/* Opens a CoalStudio.gg page in the browser, already signed in as this Coal account. */
void OpenSigned(const QString &path)
{
	CoalAccount *a = CoalAccount::Get();
	if (!a->signedIn()) {
		QDesktopServices::openUrl(QUrl(a->apiBase() + path));
		return;
	}
	a->PostJson("/api/web-session", QJsonObject{{"next", path}}, [path](int status, const QJsonObject &o) {
		const QString url = status == 200 && o.contains("url") ? o["url"].toString()
								      : CoalAccount::Get()->apiBase() + path;
		QDesktopServices::openUrl(QUrl(url));
	});
}

QLabel *Lbl(const QString &text, const char *obj, QWidget *parent)
{
	auto *l = new QLabel(text, parent);
	l->setObjectName(obj);
	l->setWordWrap(true);
	return l;
}

QPushButton *Btn(const QString &text, const char *obj, QWidget *parent)
{
	auto *b = new QPushButton(text, parent);
	if (obj)
		b->setObjectName(obj);
	b->setCursor(Qt::PointingHandCursor);
	return b;
}

QLabel *Logo(const PlatformInfo &p, QWidget *parent)
{
	auto *l = new QLabel(QString(QChar(p.name[0])), parent);
	l->setFixedSize(34, 34);
	l->setAlignment(Qt::AlignCenter);
	const QPixmap mark = CoalPlatformLogo(QString::fromUtf8(p.id), 30, 2.0);
	if (!mark.isNull()) {
		l->setText(QString());
		l->setPixmap(mark);
		l->setStyleSheet(QStringLiteral("background:transparent;"));
		return l;
	}
	l->setStyleSheet(QString("background:%1;color:%2;font-weight:800;font-size:16px;").arg(p.color, p.ink));
	return l;
}

class DestinationsPanel : public QWidget {
public:
	explicit DestinationsPanel(QWidget *parent) : QWidget(parent)
	{
		setObjectName("coalDest");
		setStyleSheet(kStyle);
		root = new QVBoxLayout(this);
		root->setContentsMargins(0, 8, 0, 4);
		root->setSpacing(6);
		// Always get our full height: the advanced section below has its own scroll bar and gives way instead.
		setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
		connect(CoalAccount::Get(), &CoalAccount::accountChanged, this, [this]() { Rebuild(); });
		connect(CoalAccount::Get(), &CoalAccount::signedOut, this, [this]() { Rebuild(); });
		Rebuild();
	}

protected:
	/* Back from the browser after connecting something: pull the account again. */
	bool event(QEvent *e) override
	{
		if (e->type() == QEvent::WindowActivate && CoalAccount::Get()->signedIn() &&
		    lastRefresh.secsTo(QDateTime::currentDateTime()) > 3) {
			lastRefresh = QDateTime::currentDateTime();
			CoalAccount::Get()->Refresh();
		}
		return QWidget::event(e);
	}

private:
	QVBoxLayout *root = nullptr;
	QDateTime lastRefresh = QDateTime::currentDateTime();

	static void ClearLayout(QLayout *l)
	{
		while (QLayoutItem *it = l->takeAt(0)) {
			if (it->widget())
				it->widget()->deleteLater();
			else if (it->layout())
				ClearLayout(it->layout());
			delete it;
		}
	}
	void Clear()
	{
		ClearLayout(root);
		// Radio groups from the last build
		for (QButtonGroup *g : findChildren<QButtonGroup *>(Qt::FindDirectChildrenOnly))
			g->deleteLater();
	}

	void Rebuild()
	{
		Clear();
		CoalAccount *a = CoalAccount::Get();
		const bool live = obs_frontend_streaming_active();

		/* ---- account ---- */
		auto *card = new QFrame(this);
		card->setObjectName("card");
		auto *cl = new QHBoxLayout(card);
		cl->setContentsMargins(12, 8, 12, 8);
		cl->setSpacing(12);
		if (!a->signedIn()) {
			auto *col = new QVBoxLayout;
			col->addWidget(Lbl(QStringLiteral("CoalStudio.gg account"), "h", card));
			col->addWidget(Lbl(QStringLiteral("Log in and Coal pulls your linked platforms and stream keys from "
							  "CoalStudio.gg, so Go Live just works."),
					   "sub", card));
			cl->addLayout(col, 1);
			auto *login = Btn(QStringLiteral("Log in"), "primary", card);
			connect(login, &QPushButton::clicked, this, [this]() { CoalAccount::Get()->EnsureSignedIn(window()); });
			cl->addWidget(login);
			root->addWidget(card);
			AddManualNote();
			return;
		}
		const QString name = a->displayName().isEmpty() ? QStringLiteral("My account") : a->displayName();
		auto *avatar = new QLabel(name.left(1).toUpper(), card);
		avatar->setFixedSize(38, 38);
		avatar->setAlignment(Qt::AlignCenter);
		avatar->setStyleSheet("background:#FF6A1A;color:#160B04;font-weight:800;font-size:18px;");
		cl->addWidget(avatar);
		auto *col = new QVBoxLayout;
		col->setSpacing(2);
		auto *top = new QHBoxLayout;
		top->addWidget(Lbl(name, "name", card));
		top->addWidget(Lbl(a->planLabel(), "pill", card));
		top->addStretch(1);
		col->addLayout(top);
		const QJsonObject m = a->membership();
		const QString status = m["status"].toString();
		const QString tierName = a->plan() == QLatin1String("inferno") ? QStringLiteral("Inferno")
					 : a->plan() == QLatin1String("ember")  ? QStringLiteral("Ember")
										: QStringLiteral("Spark");
		auto day = [](const QJsonValue &v) {
			return QDateTime::fromSecsSinceEpoch(v.toInteger()).toString(QStringLiteral("MMM d, yyyy"));
		};
		QString planLine;
		const char *planStyle = "sub";
		if (status == QLatin1String("trialing"))
			planLine = QStringLiteral("%1 free trial · ends %2, then it renews unless you cancel").arg(tierName, day(m["trial_end"]));
		else if (status == QLatin1String("past_due")) {
			planLine = QStringLiteral("%1 · your last payment didn't go through. Update your card to keep it.").arg(tierName);
			planStyle = "err";
		} else if (status == QLatin1String("active") && m["cancel_at_period_end"].toBool())
			planLine = QStringLiteral("%1 · cancelled, you keep it until %2").arg(tierName, day(m["period_end"]));
		else if (status == QLatin1String("active"))
			planLine = QStringLiteral("%1 %2 · renews %3")
					   .arg(tierName, m["interval"].toString() == QLatin1String("year") ? QStringLiteral("yearly") : QStringLiteral("monthly"),
						day(m["period_end"]));
		else if (a->isPro())
			planLine = QStringLiteral("%1 · included with your account").arg(tierName);
		else
			planLine = QStringLiteral("Spark (free) · 5 AI clips per stream, watermarked shorts");
		col->addWidget(Lbl(planLine, planStyle, card));
		card->setToolTip(QStringLiteral("Stream keys come from the platforms linked to your CoalStudio.gg account."));
		cl->addLayout(col, 1);
		auto *planBtn = Btn(a->isPro() ? QStringLiteral("Manage plan") : QStringLiteral("See plans"), nullptr, card);
		connect(planBtn, &QPushButton::clicked, this, []() { OpenSigned("/pro"); });
		cl->addWidget(planBtn);
		auto *refresh = Btn(QStringLiteral("Refresh"), nullptr, card);
		refresh->setToolTip(QStringLiteral("Pull your linked platforms from CoalStudio.gg again"));
		connect(refresh, &QPushButton::clicked, this, []() { CoalAccount::Get()->Refresh(); });
		cl->addWidget(refresh);
		auto *manage = Btn(QStringLiteral("Manage account"), nullptr, card);
		connect(manage, &QPushButton::clicked, this, []() { OpenSigned("/account"); });
		cl->addWidget(manage);
		root->addWidget(card);

		/* ---- what the next plan adds (or a payment problem) ---- */
		{
			QString text, button = QStringLiteral("Upgrade");
			if (status == QLatin1String("past_due")) {
				text = QStringLiteral("Your last payment didn't go through. Fix it to keep %1.").arg(tierName);
				button = QStringLiteral("Fix payment");
			} else if (a->plan() == QLatin1String("spark") && m["billing"].toBool())
				text = QStringLiteral("Unlimited AI clips, no watermark and every premium theme with Ember. Try it free for 7 days.");
			else if (a->plan() == QLatin1String("spark"))
				text = QStringLiteral("Unlimited AI clips, no watermark and every premium theme come with Ember.");
			else if (a->plan() == QLatin1String("ember"))
				text = QStringLiteral("Go live everywhere with one upload: Coal Cloud multistream comes with Inferno.");
			if (!text.isEmpty()) {
				if (a->plan() == QLatin1String("spark") && m["billing"].toBool() && status.isEmpty())
					button = QStringLiteral("Try Ember free");
				auto *up = new QFrame(this);
				up->setObjectName("upsell");
				auto *ul = new QHBoxLayout(up);
				ul->setContentsMargins(12, 5, 12, 5);
				ul->addWidget(Lbl(text, "name", up), 1);
				auto *ub = Btn(button, "primary", up);
				connect(ub, &QPushButton::clicked, this, []() { OpenSigned("/pro"); });
				ul->addWidget(ub);
				root->addWidget(up);
			}
		}

		/* ---- destinations ---- */
		root->addWidget(Lbl(QStringLiteral("Stream destinations"), "h", this));
		const auto targets = a->streamTargets();
		const QString goLive = a->effectivePlatform();
		const QStringList also = a->alsoStreamTo();
		auto *group = new QButtonGroup(this);
		QList<QPushButton *> addMore;
		const bool paid = true; // multistream from this PC is free on every plan
		for (const PlatformInfo &p : kPlatforms) {
			const CoalStreamTarget *t = nullptr;
			for (const auto &x : targets)
				if (x.platform == QLatin1String(p.id)) {
					t = &x;
					break;
				}
			auto *row = new QFrame(this);
			row->setObjectName("row");
			auto *rl = new QHBoxLayout(row);
			rl->setContentsMargins(8, 5, 8, 5);
			rl->setSpacing(10);
			row->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
			rl->addWidget(Logo(p, row));
			auto *info = new QVBoxLayout;
			info->setSpacing(1);
			auto *nameRow = new QHBoxLayout;
			nameRow->addWidget(Lbl(QString::fromUtf8(p.name), "name", row));
			if (t && t->isMain)
				nameRow->addWidget(Lbl(QStringLiteral("Main sign-in"), "mainPill", row));
			nameRow->addStretch(1);
			info->addLayout(nameRow);
			const QString platform = QString::fromUtf8(p.id);
			const QString connectPath = p.oauth ? QString("/auth/%1?mode=connect").arg(platform) : QStringLiteral("/account");
			if (!t) {
				// Not linked: one small button in the "Add more" strip below instead of a whole row.
				delete info;
				row->deleteLater();
				auto *b = Btn(QStringLiteral("+ %1").arg(QString::fromUtf8(p.name)), nullptr, this);
				b->setToolTip(p.oauth ? QStringLiteral("Opens CoalStudio.gg to sign in with %1").arg(p.name)
						      : QStringLiteral("Opens CoalStudio.gg to paste your %1 stream key once").arg(p.name));
				connect(b, &QPushButton::clicked, this, [connectPath]() { OpenSigned(connectPath); });
				addMore << b;
				continue;
			} else {
				if (t->key.isEmpty())
					info->addWidget(Lbl(t->error == QLatin1String("reconnect")
								    ? QStringLiteral("%1 · sign in again to let Coal read your stream key").arg(t->label)
								    : QStringLiteral("%1 · no stream key yet%2").arg(t->label, t->error.isEmpty() || t->error == QLatin1String("unavailable") ? QString() : " · " + t->error),
							    "err", row));
				else
					info->addWidget(Lbl(QStringLiteral("Linked as %1").arg(t->label), "sub", row));
				rl->addLayout(info, 1);
				if (!t->key.isEmpty()) {
					auto *radio = new QRadioButton(QStringLiteral("Go Live here"), row);
					radio->setChecked(goLive == platform);
					radio->setEnabled(!live);
					group->addButton(radio);
					connect(radio, &QRadioButton::toggled, this, [platform](bool on) {
						if (!on)
							return;
						CoalAccount *acc = CoalAccount::Get();
						acc->setChosenPlatform(platform);
						QStringList l = acc->alsoStreamTo();
						l.removeAll(platform);
						acc->setAlsoStreamTo(l); // also redraws the list
					});
					rl->addWidget(radio);
					auto *box = new QCheckBox(paid ? QStringLiteral("Also stream") : QStringLiteral("Also stream (Ember)"), row);
					box->setChecked(paid && goLive != platform && also.contains(platform));
					box->setEnabled(paid && !live && goLive != platform);
					box->setToolTip(paid ? QStringLiteral("Go live here too, at the same time")
							     : QStringLiteral("Streaming to more than one place at once comes with Ember and Inferno"));
					connect(box, &QCheckBox::toggled, this, [platform](bool on) {
						QStringList l = CoalAccount::Get()->alsoStreamTo();
						l.removeAll(platform);
						if (on)
							l << platform;
						CoalAccount::Get()->setAlsoStreamTo(l);
					});
					rl->addWidget(box);
				} else {
					auto *re = Btn(p.oauth ? QStringLiteral("Reconnect") : QStringLiteral("Fix key"), "primary", row);
					connect(re, &QPushButton::clicked, this, [connectPath]() { OpenSigned(connectPath); });
					rl->addWidget(re);
				}
				auto *un = Btn(QStringLiteral("Unlink"), "danger", row);
				un->setEnabled(!t->isMain && !live);
				un->setToolTip(t->isMain ? QStringLiteral("This is how you log in. Make another platform your main sign-in on CoalStudio.gg first.")
							 : QStringLiteral("Remove %1 from your Coal account").arg(p.name));
				const int id = t->id;
				const QString pname = QString::fromUtf8(p.name);
				connect(un, &QPushButton::clicked, this, [this, id, pname]() { Unlink(id, pname); });
				rl->addWidget(un);
			}
			root->addWidget(row);
		}

		if (!addMore.isEmpty()) {
			auto *more = new QHBoxLayout;
			more->setSpacing(6);
			more->addWidget(Lbl(QStringLiteral("Add more:"), "sub", this));
			for (auto *b : addMore)
				more->addWidget(b);
			more->addStretch(1);
			root->addLayout(more);
		}

		/* ---- multistream: free; Coal Cloud is an Inferno feature ---- */
		if (!paid) {
			auto *ms = new QHBoxLayout;
			ms->addWidget(Lbl(QStringLiteral("Go live on Twitch, YouTube and Kick at the same time with Ember or Inferno."), "sub", this), 1);
			auto *see = Btn(QStringLiteral("See plans"), nullptr, this);
			connect(see, &QPushButton::clicked, this, []() { OpenSigned("/pro"); });
			ms->addWidget(see);
			root->addLayout(ms);
			if (live)
				root->addWidget(Lbl(QStringLiteral("You're live: stop the stream to change destinations."), "err", this));
			AddManualNote();
			return;
		}
		const bool inferno = a->plan() == QLatin1String("inferno");
		auto *cloudRow = new QHBoxLayout;
		auto *cloud = new QCheckBox(QStringLiteral("Use Coal Cloud: upload once, Coal copies it everywhere"), this);
		cloud->setChecked(inferno && a->useCloud());
		cloud->setEnabled(inferno && a->cloudAvailable() && !live);
		connect(cloud, &QCheckBox::toggled, this, [](bool on) { CoalAccount::Get()->setUseCloud(on); });
		cloudRow->addWidget(cloud, 1);
		if (!inferno) {
			cloudRow->addWidget(Lbl(QStringLiteral("Inferno"), "mainPill", this));
			cloud->setToolTip(QStringLiteral("Coal Cloud multistream comes with Inferno"));
		} else if (!a->cloudAvailable())
			cloud->setToolTip(QStringLiteral("Coal Cloud is switching on soon. Until then each extra stream uploads from your PC."));
		root->addLayout(cloudRow);
		if (!a->useCloud() && !also.isEmpty())
			root->addWidget(Lbl(QStringLiteral("Without Coal Cloud your PC uploads each extra stream, so you need the upload speed for all of them."),
					    "sub", this));
		if (live)
			root->addWidget(Lbl(QStringLiteral("You're live: stop the stream to change destinations."), "err", this));
		AddManualNote();
	}

	void AddManualNote()
	{
		auto *line = new QFrame(this);
		line->setFrameShape(QFrame::HLine);
		line->setStyleSheet("color:#2A2420;");
		root->addWidget(line);
		root->addWidget(Lbl(QStringLiteral("Stream key by hand (advanced)"), "h", this));
		root->addWidget(Lbl(QStringLiteral("Coal fills these in from the destination you Go Live on. Change them only to stream "
						   "somewhere Coal doesn't know."),
				    "sub", this));
	}

	void Unlink(int id, const QString &name)
	{
		if (QMessageBox::question(window(), QStringLiteral("Unlink %1?").arg(name),
					  QStringLiteral("Remove %1 from your Coal account? You can connect it again any time.").arg(name)) !=
		    QMessageBox::Yes)
			return;
		QPointer<DestinationsPanel> self(this);
		CoalAccount::Get()->PostJson("/api/connections/unlink", QJsonObject{{"id", id}},
					     [self, name](int status, const QJsonObject &o) {
						     if (!self)
							     return;
						     if (status != 200 || !o["ok"].toBool()) {
							     QMessageBox::warning(self->window(), QStringLiteral("Couldn't unlink %1").arg(name),
										  o["error"].toString(status == 0 ? QStringLiteral("Couldn't reach CoalStudio.gg.")
														  : QStringLiteral("Try again on CoalStudio.gg (My Account).")));
							     return;
						     }
						     CoalAccount::Get()->Refresh();
					     });
	}
};

} // namespace

/* Called from OBSBasicSettings::InitStreamPage(): puts the panel at the top of the Stream page. */
void CoalAddDestinationsPanel(QWidget *streamPage)
{
	if (!streamPage)
		return;
	auto *layout = qobject_cast<QBoxLayout *>(streamPage->layout());
	if (!layout)
		return;
	layout->insertWidget(0, new DestinationsPanel(streamPage));
}
