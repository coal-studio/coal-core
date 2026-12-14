/* Coal "Go Live" window: set the stream title, Twitch category and tags, and the YouTube
 * description before going live, with a quick pre-flight check and options to record and arm
 * Clip It automatically. Opens when Go Live is pressed: where to stream (one platform or
 * multistream), a page per platform, then Go Live.
 *
 * Talks to CoalStudio.gg: GET /api/live/info (prefill), GET /api/live/categories?q= (Twitch search),
 * POST /api/live/update (save). If saving fails (for example Twitch needs to be reconnected for
 * the new permission), the window says so and offers to go live anyway.
 */

#include "OBSBasic.hpp"
#include <obs-frontend-api.h>
#include <utility/CoalAccount.hpp>
#include <qt-wrappers.hpp>

#include <QCheckBox>
#include <QStatusBar>
#include <QFrame>
#include <QStyle>
#include <QImage>
#include <QBuffer>
#include <QRadioButton>
#include <QButtonGroup>
#include <QFileDialog>
#include <QStackedWidget>
#include <functional>
#include <QCompleter>
#include <QGridLayout>
#include <QKeyEvent>
#include <QListView>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPixmap>
#include <QRegularExpression>
#include <QStandardItemModel>
#include <QToolButton>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QPixmap>
#include <QVBoxLayout>

QPixmap CoalPlatformLogo(const QString &platform, int size, qreal dpr);

namespace {

const char *kStyle = R"(
#coalGoLive { background: #16120F; }
#coalGoLive QLabel { color: #EDE6DE; }
#coalGoLiveTitle { font-family: "CoalDisplay"; font-size: 34px; letter-spacing: 2px; color: #F4EEE9; }
#coalGoLiveSub, #coalGoLiveHint { color: #9A918A; }
#coalGoLiveSection { color: #FF7A2E; font-weight: 700; letter-spacing: 2px; }
#coalGoLiveWarn { color: #F5C542; }
#coalGoLiveError { color: #FF6B6B; }
#coalGoLiveOk { color: #3FD07A; }
QLineEdit, QPlainTextEdit, QComboBox { background: #1E1915; border: 1px solid #3A322C; border-radius: 6px; padding: 6px 8px; color: #F4EEE9; }
QLineEdit:focus, QPlainTextEdit:focus { border-color: #FF7A2E; }
QListWidget { background: #1E1915; border: 1px solid #3A322C; border-radius: 6px; color: #F4EEE9; }
QListWidget::item { padding: 6px; }
QListWidget::item:selected, QListWidget::item:hover { background: #3A2418; }
#coalGoLiveLabel { color: #CFC6BF; font-weight: 700; }
#coalGoLiveCount { color: #6F6660; }
QLineEdit#coalCategory { padding-left: 4px; }
QListView#coalCategoryPopup { background: #1E1915; border: 1px solid #3A322C; color: #F4EEE9; font-size: 14px; outline: 0; }
QListView#coalCategoryPopup::item { padding: 6px 8px; }
QListView#coalCategoryPopup::item:selected, QListView#coalCategoryPopup::item:hover { background: #3A2418; }
#coalTagBox { background: #1E1915; border: 1px solid #3A322C; border-radius: 6px; }
#coalTagBox[focus="true"] { border-color: #FF7A2E; }
#coalTagBox QLineEdit { border: 0; background: transparent; padding: 4px 2px; min-width: 90px; }
QToolButton#coalTag { background: #9147FF; color: #FFFFFF; border: 0; border-radius: 4px; padding: 3px 8px; font-weight: 700; }
QToolButton#coalTag:hover { background: #A970FF; }
QToolButton#coalTagSuggest { background: transparent; color: #BFA8FF; border: 1px dashed #6E4BB8; border-radius: 4px; padding: 2px 7px; }
QToolButton#coalTagSuggest:hover { background: #2A1F40; }
QPushButton#coalGoLiveGo { background: #F26A14; color: #16120F; font-weight: 800; font-size: 15px; border: 0; border-radius: 6px;
	min-height: 40px; max-height: 40px; padding: 0 26px; }
QPushButton#coalGoLiveGo:hover { background: #FF7A2E; }
QPushButton#coalGoLiveGo:disabled { background: #5A3A24; color: #9A918A; }
)";

QLabel *Section(const QString &t, QWidget *p)
{
	auto *l = new QLabel(t.toUpper(), p);
	l->setObjectName(QStringLiteral("coalGoLiveSection"));
	return l;
}

QString PlatformName(const QString &p)
{
	if (p == "twitch")
		return QStringLiteral("Twitch");
	if (p == "youtube")
		return QStringLiteral("YouTube");
	if (p == "kick")
		return QStringLiteral("Kick");
	if (p == "cloud")
		return QStringLiteral("Coal Cloud");
	return p.isEmpty() ? p : p.left(1).toUpper() + p.mid(1);
}


/* A wrapping row layout for tag chips. */
class FlowLayout : public QLayout {
public:
	explicit FlowLayout(QWidget *parent, int spacing = 6) : QLayout(parent), gap(spacing) { setContentsMargins(6, 5, 6, 5); }
	~FlowLayout() override
	{
		while (QLayoutItem *i = takeAt(0))
			delete i;
	}
	void addItem(QLayoutItem *item) override { items.append(item); }
	int count() const override { return int(items.size()); }
	QLayoutItem *itemAt(int i) const override { return items.value(i); }
	QLayoutItem *takeAt(int i) override { return i >= 0 && i < items.size() ? items.takeAt(i) : nullptr; }
	Qt::Orientations expandingDirections() const override { return {}; }
	bool hasHeightForWidth() const override { return true; }
	int heightForWidth(int w) const override { return Arrange(QRect(0, 0, w, 0), true); }
	void setGeometry(const QRect &r) override
	{
		QLayout::setGeometry(r);
		Arrange(r, false);
	}
	QSize sizeHint() const override { return minimumSize(); }
	QSize minimumSize() const override
	{
		QSize s;
		for (QLayoutItem *i : items)
			s = s.expandedTo(i->minimumSize());
		const QMargins m = contentsMargins();
		return s + QSize(m.left() + m.right(), m.top() + m.bottom());
	}

private:
	int Arrange(const QRect &rect, bool test) const
	{
		const QMargins m = contentsMargins();
		const QRect r = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
		int x = r.x(), y = r.y(), line = 0;
		for (QLayoutItem *i : items) {
			const QSize sz = i->sizeHint();
			if (x + sz.width() > r.right() + 1 && line > 0) {
				x = r.x();
				y += line + gap;
				line = 0;
			}
			if (!test)
				i->setGeometry(QRect(QPoint(x, y), sz));
			x += sz.width() + gap;
			line = std::max(line, sz.height());
		}
		return y + line - rect.y() + m.bottom();
	}
	QList<QLayoutItem *> items;
	int gap;
};

/* Makes a widget with a FlowLayout as tall as its wrapped rows (grid layouts don't ask on their own). */
void FitFlowHeight(QWidget *w)
{
	if (auto *f = dynamic_cast<FlowLayout *>(w->layout())) {
		const int h = f->heightForWidth(std::max(50, w->width()));
		if (w->minimumHeight() != h || w->maximumHeight() != h)
			w->setFixedHeight(h);
	}
}
class FitFilter : public QObject {
public:
	using QObject::QObject;
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest || e->type() == QEvent::Show)
			QTimer::singleShot(0, static_cast<QWidget *>(o), [w = static_cast<QWidget *>(o)]() { FitFlowHeight(w); });
		return false;
	}
};

/* Twitch tag rules: letters and numbers only, up to 25 characters, up to 10 tags. */
QString CleanTag(QString t)
{
	t.remove(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}]")));
	return t.left(25);
}

/* Tags as purple chips with an x, plus an inline box to type more (Enter, comma or space adds). */
class TagBox : public QWidget {
public:
	explicit TagBox(QWidget *parent) : QWidget(parent)
	{
		setObjectName(QStringLiteral("coalTagBox"));
		setAttribute(Qt::WA_StyledBackground);
		flow = new FlowLayout(this);
		input = new QLineEdit(this);
		input->setPlaceholderText(QStringLiteral("Add a tag, press Enter"));
		input->setMaxLength(40);
		installEventFilter(new FitFilter(this));
		flow->addWidget(input);
		input->installEventFilter(this);
		connect(input, &QLineEdit::textEdited, this, [this](const QString &t) {
			// A comma finishes the tag being typed (spaces are just removed: Twitch tags can't have them).
			if (t.endsWith(',')) {
				Add(t);
				input->clear();
			}
		});
		setCursor(Qt::IBeamCursor);
	}
	QStringList tags() const { return list; }
	void setTags(const QStringList &t)
	{
		for (QToolButton *c : chips)
			c->deleteLater();
		chips.clear();
		list.clear();
		for (const QString &x : t)
			Add(x);
	}
	bool Add(const QString &raw)
	{
		const QString t = CleanTag(raw);
		if (t.isEmpty())
			return false;
		for (const QString &x : list)
			if (x.compare(t, Qt::CaseInsensitive) == 0)
				return false;
		if (list.size() >= 10) {
			input->setPlaceholderText(QStringLiteral("10 tags max"));
			return false;
		}
		list << t;
		auto *chip = new QToolButton(this);
		chip->setObjectName(QStringLiteral("coalTag"));
		chip->setText(t + QStringLiteral("  ×"));
		chip->setToolTip(QStringLiteral("Remove"));
		chip->setCursor(Qt::PointingHandCursor);
		connect(chip, &QToolButton::clicked, this, [this, chip, t]() {
			list.removeAll(t);
			chips.removeAll(chip);
			chip->deleteLater();
			input->setPlaceholderText(QStringLiteral("Add a tag, press Enter"));
			if (onChange)
				onChange();
		});
		// keep the text box last
		flow->removeWidget(input);
		flow->addWidget(chip);
		flow->addWidget(input);
		chips << chip;
		if (onChange)
			onChange();
		return true;
	}
	std::function<void()> onChange;

protected:
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (o == input && e->type() == QEvent::KeyPress) {
			auto *k = static_cast<QKeyEvent *>(e);
			if (k->key() == Qt::Key_Return || k->key() == Qt::Key_Enter || k->key() == Qt::Key_Tab) {
				if (!input->text().trimmed().isEmpty()) {
					Add(input->text());
					input->clear();
					return true;
				}
				return k->key() != Qt::Key_Tab; // Enter on an empty box does nothing (doesn't press Go Live)
			}
			if (k->key() == Qt::Key_Backspace && input->text().isEmpty() && !chips.isEmpty()) {
				chips.last()->click();
				return true;
			}
		}
		if (o == input && (e->type() == QEvent::FocusIn || e->type() == QEvent::FocusOut)) {
			setProperty("focus", e->type() == QEvent::FocusIn);
			style()->unpolish(this);
			style()->polish(this);
			if (e->type() == QEvent::FocusOut && !input->text().trimmed().isEmpty()) {
				Add(input->text());
				input->clear();
			}
		}
		return QWidget::eventFilter(o, e);
	}
	void mousePressEvent(QMouseEvent *) override { input->setFocus(); }

private:
	FlowLayout *flow;
	QLineEdit *input;
	QList<QToolButton *> chips;
	QStringList list;
};

/* Runs a callback when the field is clicked. */
class ClickToBrowse : public QObject {
public:
	ClickToBrowse(QObject *parent, std::function<void()> cb) : QObject(parent), cb(std::move(cb)) {}

protected:
	bool eventFilter(QObject *, QEvent *e) override
	{
		if (e->type() == QEvent::MouseButtonPress)
			cb();
		return false;
	}

private:
	std::function<void()> cb;
};

/* Box art for categories, fetched once and kept. */
QNetworkAccessManager *ArtNet()
{
	static QNetworkAccessManager *n = new QNetworkAccessManager();
	return n;
}
QHash<QString, QPixmap> &ArtCache()
{
	static QHash<QString, QPixmap> c;
	return c;
}
void LoadArt(const QString &url, QObject *ctx, std::function<void(const QPixmap &)> done)
{
	if (url.isEmpty())
		return;
	if (ArtCache().contains(url)) {
		done(ArtCache().value(url));
		return;
	}
	QNetworkReply *r = ArtNet()->get(QNetworkRequest(QUrl(url)));
	QObject::connect(r, &QNetworkReply::finished, ctx, [r, url, done]() {
		r->deleteLater();
		QPixmap px;
		if (r->error() == QNetworkReply::NoError && px.loadFromData(r->readAll())) {
			ArtCache().insert(url, px);
			done(px);
		}
	});
}

/* Twitch tag ideas from the game's name: "Grand Theft Auto VI" -> GTA, GTAVI, GTA6. */
QStringList TagIdeasForGame(const QString &game)
{
	QStringList out;
	const QString g = game.toLower();
	static const QList<QPair<QString, QStringList>> known = {
		{"grand theft auto", {"GTA", "GTARP", "RP", "Roleplay"}},
		{"just chatting", {"JustChatting", "Chill", "Chatting"}},
		{"valorant", {"Valorant", "FPS", "Competitive"}},
		{"counter-strike", {"CS2", "FPS", "Competitive"}},
		{"fortnite", {"Fortnite", "BattleRoyale"}},
		{"call of duty", {"CallOfDuty", "COD", "FPS"}},
		{"minecraft", {"Minecraft", "Survival"}},
		{"apex legends", {"Apex", "BattleRoyale", "FPS"}},
		{"league of legends", {"LeagueOfLegends", "LoL", "MOBA"}},
		{"rocket league", {"RocketLeague", "Competitive"}},
		{"rust", {"Rust", "Survival"}},
		{"phasmophobia", {"Horror", "Phasmophobia"}},
		{"lethal company", {"LethalCompany", "Horror", "Coop"}},
	};
	for (const auto &k : known)
		if (g.contains(k.first))
			out << k.second;
	// Acronym of the words (skip short words): "Grand Theft Auto VI" -> GTAVI
	QString acro;
	for (const QString &w : game.split(QRegularExpression(QStringLiteral("[\\s:\\-]+")), Qt::SkipEmptyParts))
		if (w.size() > 2 || w == w.toUpper())
			acro += w.size() > 2 ? w.left(1).toUpper() : w.toUpper();
	if (acro.size() >= 2 && acro.size() <= 8 && !out.contains(acro))
		out << acro;
	const QString whole = CleanTag(game);
	if (whole.size() >= 3 && whole.size() <= 25 && !out.contains(whole, Qt::CaseInsensitive))
		out << whole;
	return out;
}

/* Opens a CoalStudio.gg page already signed in (falls back to the plain page). */
void OpenSite(const QString &path)
{
	CoalAccount *a = CoalAccount::Get();
	a->PostJson("/api/web-session", QJsonObject{{"next", path}}, [path](int status, const QJsonObject &o) {
		const QString url = status == 200 && o.contains("url") ? o["url"].toString() : CoalAccount::Get()->apiBase() + path;
		QDesktopServices::openUrl(QUrl(url));
	});
}

const char *kStepStyle = R"(
QFrame#coalDest { background: #1E1915; border: 1px solid #3A322C; border-radius: 8px; }
QFrame#coalDest[on="true"] { border-color: #FF7A2E; background: #24170F; }
QFrame#coalDest[off="true"] { background: #191512; }
QPushButton#coalMode { background: #1E1915; border: 1px solid #3A322C; border-radius: 8px; color: #CFC6BF; padding: 8px 16px; font-weight: 700; text-align: left; }
QPushButton#coalMode:checked { border-color: #FF7A2E; color: #F4EEE9; background: #2A1A10; }
QPushButton#coalMode:disabled { color: #6F6660; background: #191512; }
QLabel#coalLogo { border-radius: 6px; font-weight: 800; font-size: 16px; }
QLabel#coalThumb { background: #0E0C0A; border: 1px dashed #3A322C; border-radius: 6px; color: #6F6660; }
QPushButton#coalSoft { background: #241E19; border: 1px solid #3A322C; border-radius: 6px; color: #EDE6DE; padding: 6px 14px; }
QPushButton#coalSoft:hover { border-color: #FF7A2E; }
QLabel#coalStep { color: #6F6660; }
QPushButton#coalFoot { background: #241E19; border: 1px solid #3A322C; border-radius: 6px; color: #EDE6DE; font-weight: 700; font-size: 15px;
	min-height: 40px; max-height: 40px; padding: 0 22px; }
QPushButton#coalFoot:hover { border-color: #FF7A2E; }
)";

struct PlatformLook {
	const char *id, *name, *color, *ink;
};
const PlatformLook kLooks[] = {
	{"twitch", "Twitch", "#9146FF", "#FFFFFF"},   {"youtube", "YouTube", "#FF0000", "#FFFFFF"}, {"kick", "Kick", "#53FC18", "#0B0B0B"},
	{"tiktok", "TikTok LIVE", "#111111", "#FFFFFF"}, {"custom", "Custom RTMP", "#3A332E", "#FFFFFF"},
};

/* Go Live, step by step:
   1. Where: one platform, or Multistream with every platform you want ticked.
   2. One page per platform that has settings: Twitch (title, category, tags), YouTube (title,
      description, thumbnail), Kick (where to set the title).
   3. Ready: options, a pre-flight check, Go Live. */
class GoLiveDialog : public QDialog {
public:
	explicit GoLiveDialog(OBSBasic *main) : QDialog(main), main(main)
	{
		setObjectName(QStringLiteral("coalGoLive"));
		setWindowTitle(QStringLiteral("Go Live"));
		setStyleSheet(QString::fromUtf8(kStyle) + QString::fromUtf8(kStepStyle));
		setMinimumWidth(760);
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(26, 18, 26, 18);
		root->setSpacing(10);

		auto *head = new QHBoxLayout();
		auto *title = new QLabel(QStringLiteral("GO LIVE"), this);
		title->setObjectName(QStringLiteral("coalGoLiveTitle"));
		head->addWidget(title);
		head->addStretch(1);
		stepLabel = new QLabel(this);
		stepLabel->setObjectName(QStringLiteral("coalStep"));
		head->addWidget(stepLabel, 0, Qt::AlignBottom);
		root->addLayout(head);
		sub = new QLabel(this);
		sub->setObjectName(QStringLiteral("coalGoLiveSub"));
		root->addWidget(sub);

		stack = new QStackedWidget(this);
		root->addWidget(stack, 1);
		BuildWhere();
		BuildTwitch();
		BuildYouTube();
		BuildKick();
		BuildReady();

		status = new QLabel(this);
		status->setWordWrap(true);
		status->hide();
		root->addWidget(status);

		auto *buttons = new QHBoxLayout();
		back = new QPushButton(QStringLiteral("Back"), this);
		back->setObjectName(QStringLiteral("coalSoft"));
		buttons->addWidget(back);
		buttons->addStretch(1);
		auto *cancel = new QPushButton(QStringLiteral("Cancel"), this);
		cancel->setObjectName(QStringLiteral("coalFoot"));
		back->setObjectName(QStringLiteral("coalFoot"));
		next = new QPushButton(QStringLiteral("Next"), this);
		next->setObjectName(QStringLiteral("coalGoLiveGo"));
		// Enter in a text box must never move on or start the stream by accident.
		next->setAutoDefault(false);
		cancel->setAutoDefault(false);
		back->setAutoDefault(false);
		buttons->addWidget(cancel);
		buttons->addWidget(next);
		root->addLayout(buttons);
		connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
		connect(back, &QPushButton::clicked, this, [this]() { Go(step - 1); });
		connect(next, &QPushButton::clicked, this, [this]() { Next(); });

		Load();
		Go(0);
	}

private:
	/* ---------------- step 1: where ---------------- */
	void BuildWhere()
	{
		CoalAccount *a = CoalAccount::Get();
		paid = true; // multistream is free on every plan
		wherePage = new QWidget(stack);
		auto *l = new QVBoxLayout(wherePage);
		l->setContentsMargins(0, 6, 0, 0);
		l->setSpacing(8);
		l->addWidget(Section(QStringLiteral("Where do you want to stream?"), wherePage));

		auto *modes = new QHBoxLayout();
		single = new QPushButton(QStringLiteral("●  One platform\nGo live on one place"), wherePage);
		multi = new QPushButton(QStringLiteral("◆  Multistream\nGo live on several at once"), wherePage);
		for (QPushButton *b : {single, multi}) {
			b->setObjectName(QStringLiteral("coalMode"));
			b->setCheckable(true);
			b->setAutoDefault(false);
			b->setCursor(Qt::PointingHandCursor);
			b->setMinimumHeight(62); // two lines of text plus padding; Qt doesn't size multi-line buttons itself
			b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
			modes->addWidget(b, 1);
		}
		auto *modeGroup = new QButtonGroup(wherePage);
		modeGroup->setExclusive(true);
		modeGroup->addButton(single);
		modeGroup->addButton(multi);
		l->addLayout(modes);
		if (!paid) {
			multi->setEnabled(false);
			multi->setToolTip(QStringLiteral("Multistreaming comes with Ember and Inferno"));
			auto *up = new QLabel(QStringLiteral("Upgrade to <b>Ember</b> to multistream. <a style='color:#FF7A2E' href='plans'>See plans</a>"), wherePage);
			up->setObjectName(QStringLiteral("coalGoLiveHint"));
			connect(up, &QLabel::linkActivated, this, [](const QString &) { OpenSite("/pro"); });
			l->addWidget(up);
		}

		radioGroup = new QButtonGroup(wherePage);
		radioGroup->setExclusive(true);
		const QString main = a->effectivePlatform();
		const QStringList also = a->alsoStreamTo();
		int usable = 0;
		for (const PlatformLook &p : kLooks) {
			const CoalStreamTarget *t = nullptr;
			const auto targets = a->streamTargets();
			for (const auto &x : targets)
				if (x.platform == QLatin1String(p.id)) {
					rowTargets[QString::fromUtf8(p.id)] = x;
					t = &rowTargets[QString::fromUtf8(p.id)];
					break;
				}
			if (!t)
				continue;
			const QString id = QString::fromUtf8(p.id);
			auto *row = new QFrame(wherePage);
			row->setObjectName(QStringLiteral("coalDest"));
			auto *rl = new QHBoxLayout(row);
			rl->setContentsMargins(12, 8, 12, 8);
			rl->setSpacing(12);
			row->setMinimumHeight(56);
			auto *radio = new QRadioButton(row);
			auto *box = new QCheckBox(row);
			radio->setCursor(Qt::PointingHandCursor);
			box->setCursor(Qt::PointingHandCursor);
			radioGroup->addButton(radio);
			rl->addWidget(radio);
			rl->addWidget(box);
			auto *logo = new QLabel(QString(QChar(p.name[0])), row);
			logo->setObjectName(QStringLiteral("coalLogo"));
			logo->setFixedSize(34, 34);
			logo->setAlignment(Qt::AlignCenter);
			const QPixmap mark = CoalPlatformLogo(id, 30, 2.0);
			if (!mark.isNull()) {
				logo->setText(QString());
				logo->setPixmap(mark);
				logo->setStyleSheet(QStringLiteral("background:transparent;"));
			} else {
				logo->setStyleSheet(QString("background:%1;color:%2;").arg(p.color, p.ink));
			}
			rl->addWidget(logo);
			auto *info = new QVBoxLayout();
			info->setSpacing(0);
			auto *name = new QLabel(QStringLiteral("<b>%1</b>").arg(p.name), row);
			info->addWidget(name);
			const bool ok = !t->key.isEmpty();
			auto *sub2 = new QLabel(ok ? QStringLiteral("Linked as %1").arg(t->label)
						   : QStringLiteral("No stream key yet · fix it on CoalStudio.gg"),
						row);
			sub2->setObjectName(ok ? QStringLiteral("coalGoLiveHint") : QStringLiteral("coalGoLiveWarn"));
			info->addWidget(sub2);
			rl->addLayout(info, 1);
			if (!ok) {
				auto *fix = new QPushButton(QStringLiteral("Fix"), row);
				fix->setObjectName(QStringLiteral("coalSoft"));
				fix->setAutoDefault(false);
				connect(fix, &QPushButton::clicked, this, []() { OpenSite("/account"); });
				rl->addWidget(fix);
				radio->setEnabled(false);
				box->setEnabled(false);
				row->setProperty("off", true);
			} else {
				usable++;
				radio->setChecked(id == main);
				box->setChecked(id == main || (paid && also.contains(id)));
			}
			// Clicking anywhere on the card picks it.
			row->installEventFilter(new ClickToBrowse(row, [this, radio, box]() {
				if (multi->isChecked())
					box->setChecked(box->isEnabled() ? !box->isChecked() : box->isChecked());
				else if (radio->isEnabled())
					radio->setChecked(true);
			}));
			connect(radio, &QRadioButton::toggled, this, [this]() { MarkRows(); });
			connect(box, &QCheckBox::toggled, this, [this]() { MarkRows(); });
			rows << Row{id, row, radio, box};
			l->addWidget(row);
		}
		if (rows.isEmpty()) {
			auto *none = new QLabel(QStringLiteral("You haven't linked a platform yet. Connect Twitch, YouTube or Kick on CoalStudio.gg first."), wherePage);
			none->setWordWrap(true);
			none->setObjectName(QStringLiteral("coalGoLiveWarn"));
			l->addWidget(none);
			auto *link = new QPushButton(QStringLiteral("Connect a platform"), wherePage);
			link->setObjectName(QStringLiteral("coalSoft"));
			connect(link, &QPushButton::clicked, this, []() { OpenSite("/account"); });
			l->addWidget(link, 0, Qt::AlignLeft);
		}
		if (!radioGroup->checkedButton())
			for (const Row &r : rows)
				if (r.radio->isEnabled()) {
					r.radio->setChecked(true);
					r.box->setChecked(true);
					break;
				}

		// Coal Cloud: one upload, copied to every platform (Inferno).
		cloud = new QCheckBox(QStringLiteral("Use Coal Cloud: upload once, Coal copies it everywhere (saves your upload speed)"), wherePage);
		const bool inferno = a->plan() == QLatin1String("inferno");
		cloud->setChecked(inferno && a->useCloud());
		cloud->setEnabled(inferno && a->cloudAvailable());
		if (!inferno)
			cloud->setText(cloud->text() + QStringLiteral(" · Inferno"));
		l->addWidget(cloud);
		l->addStretch(1);

		const bool startMulti = paid && !also.isEmpty();
		(startMulti ? multi : single)->setChecked(true);
		connect(single, &QPushButton::toggled, this, [this]() { MarkRows(); });
		MarkRows();
		(void)usable;
		stack->addWidget(wherePage);
	}

	void MarkRows()
	{
		if (!cloud)
			return; // still building the page
		const bool m = multi->isChecked();
		cloud->setVisible(m);
		for (const Row &r : rows) {
			r.radio->setVisible(!m);
			r.box->setVisible(m);
			const bool on = m ? r.box->isChecked() : r.radio->isChecked();
			r.frame->setProperty("on", on && r.radio->isEnabled());
			r.frame->style()->unpolish(r.frame);
			r.frame->style()->polish(r.frame);
		}
	}

	QStringList Picked() const
	{
		QStringList out;
		const bool m = multi->isChecked();
		for (const Row &r : rows)
			if (r.radio->isEnabled() && (m ? r.box->isChecked() : r.radio->isChecked()))
				out << r.id;
		return out;
	}

	/* ---------------- step 2: one page per platform ---------------- */
	QLabel *FieldLabel(const QString &t, QWidget *p)
	{
		auto *l = new QLabel(t, p);
		l->setObjectName(QStringLiteral("coalGoLiveLabel"));
		return l;
	}

	QLineEdit *TitleField(QWidget *page, QVBoxLayout *l, const QString &label, int max, QLabel **countOut)
	{
		auto *h = new QHBoxLayout();
		h->addWidget(FieldLabel(label, page));
		h->addStretch(1);
		auto *count = new QLabel(page);
		count->setObjectName(QStringLiteral("coalGoLiveCount"));
		h->addWidget(count);
		l->addLayout(h);
		auto *e = new QLineEdit(page);
		e->setMaxLength(max);
		e->setPlaceholderText(QStringLiteral("What are you streaming today?"));
		e->setText(QString::fromUtf8(config_get_string(App()->GetUserConfig(), "CoalGoLive", "LastTitle")).left(max));
		l->addWidget(e);
		auto upd = [e, count, max]() { count->setText(QString("%1/%2").arg(e->text().size()).arg(max)); };
		connect(e, &QLineEdit::textChanged, this, upd);
		upd();
		if (countOut)
			*countOut = count;
		return e;
	}

	void BuildTwitch()
	{
		twitchPage = new QWidget(stack);
		auto *l = new QVBoxLayout(twitchPage);
		l->setContentsMargins(0, 6, 0, 0);
		l->setSpacing(6);
		l->addWidget(Section(QStringLiteral("Twitch"), twitchPage));
		twTitle = TitleField(twitchPage, l, QStringLiteral("Stream title"), 140, nullptr);

		auto *tg = new QGridLayout();
		tg->setHorizontalSpacing(16);
		tg->setVerticalSpacing(4);
		tg->addWidget(FieldLabel(QStringLiteral("Category <span style='color:#FF7A2E'>*</span>"), twitchPage), 0, 0);
		auto *tagHead = new QHBoxLayout();
		tagHead->addWidget(FieldLabel(QStringLiteral("Tags"), twitchPage));
		tagHead->addStretch(1);
		tagCount = new QLabel(QStringLiteral("0/10"), twitchPage);
		tagCount->setObjectName(QStringLiteral("coalGoLiveCount"));
		tagHead->addWidget(tagCount);
		tg->addLayout(tagHead, 0, 1);

		categoryEdit = new QLineEdit(twitchPage);
		categoryEdit->setObjectName(QStringLiteral("coalCategory"));
		categoryEdit->setPlaceholderText(QStringLiteral("Search all Twitch games and categories…"));
		categoryEdit->setClearButtonEnabled(true);
		categoryEdit->setMinimumHeight(36);
		artAction = categoryEdit->addAction(QIcon(), QLineEdit::LeadingPosition);
		artAction->setVisible(false);
		categoryModel = new QStandardItemModel(this);
		completer = new QCompleter(categoryModel, this);
		completer->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
		completer->setCaseSensitivity(Qt::CaseInsensitive);
		completer->setMaxVisibleItems(8);
		auto *popup = new QListView();
		popup->setObjectName(QStringLiteral("coalCategoryPopup"));
		popup->setIconSize(QSize(30, 40));
		popup->setStyleSheet(QString::fromUtf8(kStyle));
		popup->setUniformItemSizes(true);
		completer->setPopup(popup);
		completer->setWidget(categoryEdit);
		tg->addWidget(categoryEdit, 1, 0, Qt::AlignTop);
		catHint = new QLabel(twitchPage);
		catHint->setObjectName(QStringLiteral("coalGoLiveHint"));
		catHint->setWordWrap(true);
		tg->addWidget(catHint, 2, 0, Qt::AlignTop);

		tagBox = new TagBox(twitchPage);
		tagBox->setMinimumHeight(36);
		tg->addWidget(tagBox, 1, 1);
		suggestRow = new QWidget(twitchPage);
		suggestFlow = new FlowLayout(suggestRow, 5);
		suggestFlow->setContentsMargins(0, 2, 0, 0);
		suggestRow->installEventFilter(new FitFilter(suggestRow));
		tg->addWidget(suggestRow, 2, 1, Qt::AlignTop);
		tg->setColumnStretch(0, 1);
		tg->setColumnStretch(1, 1);
		tagBox->onChange = [this]() {
			tagCount->setText(QString("%1/10").arg(tagBox->tags().size()));
			RefreshSuggestions();
		};
		l->addLayout(tg);
		tagBox->setTags(QString::fromUtf8(config_get_string(App()->GetUserConfig(), "CoalGoLive", "LastTags")).split(',', Qt::SkipEmptyParts));
		RefreshSuggestions();

		notifyLink = new QLabel(twitchPage);
		notifyLink->setObjectName(QStringLiteral("coalGoLiveHint"));
		notifyLink->setWordWrap(true);
		notifyLink->setOpenExternalLinks(true);
		notifyLink->hide();
		l->addWidget(notifyLink);
		twNote = new QLabel(QStringLiteral("Loading your Twitch info…"), twitchPage);
		twNote->setObjectName(QStringLiteral("coalGoLiveHint"));
		twNote->setWordWrap(true);
		l->addWidget(twNote);
		l->addStretch(1);

		searchTimer.setSingleShot(true);
		searchTimer.setInterval(220);
		connect(&searchTimer, &QTimer::timeout, this, [this]() { Search(); });
		connect(categoryEdit, &QLineEdit::textEdited, this, [this](const QString &) {
			categoryId.clear();
			categoryName.clear();
			artAction->setVisible(false);
			catHint->clear();
			searchTimer.start();
		});
		connect(categoryEdit, &QLineEdit::textChanged, this, [this](const QString &t) {
			if (!t.isEmpty())
				return;
			categoryId.clear();
			categoryName.clear();
			artAction->setVisible(false);
			searchTimer.start();
		});
		categoryEdit->installEventFilter(new ClickToBrowse(categoryEdit, [this]() {
			if (categoryEdit->text().trimmed().isEmpty())
				searchTimer.start();
		}));
		connect(categoryEdit, &QLineEdit::returnPressed, this, [this]() {
			if (categoryId.isEmpty() && categoryModel->rowCount() > 0)
				PickCategory(categoryModel->index(0, 0));
		});
		connect(completer, qOverload<const QModelIndex &>(&QCompleter::activated), this,
			[this](const QModelIndex &i) { PickCategory(i); });
		stack->addWidget(twitchPage);
	}

	void BuildYouTube()
	{
		ytPage = new QWidget(stack);
		auto *l = new QVBoxLayout(ytPage);
		l->setContentsMargins(0, 6, 0, 0);
		l->setSpacing(6);
		l->addWidget(Section(QStringLiteral("YouTube"), ytPage));
		ytTitle = TitleField(ytPage, l, QStringLiteral("Title"), 100, nullptr);
		l->addWidget(FieldLabel(QStringLiteral("Description"), ytPage));
		descEdit = new QPlainTextEdit(ytPage);
		descEdit->setPlaceholderText(QStringLiteral("Tell YouTube viewers what this stream is about"));
		descEdit->setFixedHeight(90);
		l->addWidget(descEdit);

		l->addWidget(FieldLabel(QStringLiteral("Thumbnail"), ytPage));
		auto *th = new QHBoxLayout();
		thumb = new QLabel(QStringLiteral("No thumbnail\n(YouTube uses a frame\nfrom your stream)"), ytPage);
		thumb->setObjectName(QStringLiteral("coalThumb"));
		thumb->setAlignment(Qt::AlignCenter);
		thumb->setFixedSize(224, 126);
		th->addWidget(thumb);
		auto *tcol = new QVBoxLayout();
		auto *pick = new QPushButton(QStringLiteral("Upload thumbnail…"), ytPage);
		pick->setObjectName(QStringLiteral("coalSoft"));
		pick->setAutoDefault(false);
		clearThumb = new QPushButton(QStringLiteral("Remove"), ytPage);
		clearThumb->setObjectName(QStringLiteral("coalSoft"));
		clearThumb->setAutoDefault(false);
		clearThumb->hide();
		auto *thint = new QLabel(QStringLiteral("JPG or PNG, 1280×720 looks best, under 2 MB. YouTube only allows custom thumbnails on verified channels."), ytPage);
		thint->setObjectName(QStringLiteral("coalGoLiveHint"));
		thint->setWordWrap(true);
		tcol->addWidget(pick, 0, Qt::AlignLeft);
		tcol->addWidget(clearThumb, 0, Qt::AlignLeft);
		tcol->addWidget(thint);
		tcol->addStretch(1);
		th->addLayout(tcol, 1);
		l->addLayout(th);
		connect(pick, &QPushButton::clicked, this, [this]() { PickThumbnail(); });
		connect(clearThumb, &QPushButton::clicked, this, [this]() {
			thumbBytes.clear();
			thumb->setPixmap(QPixmap());
			thumb->setText(QStringLiteral("No thumbnail\n(YouTube uses a frame\nfrom your stream)"));
			clearThumb->hide();
		});
		ytNote = new QLabel(QStringLiteral("Loading your YouTube info…"), ytPage);
		ytNote->setObjectName(QStringLiteral("coalGoLiveHint"));
		ytNote->setWordWrap(true);
		l->addWidget(ytNote);
		l->addStretch(1);
		stack->addWidget(ytPage);
	}

	void PickThumbnail()
	{
		const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("Pick a thumbnail"), QString(),
							       QStringLiteral("Images (*.png *.jpg *.jpeg)"));
		if (f.isEmpty())
			return;
		QImage img(f);
		if (img.isNull()) {
			ytNote->setText(QStringLiteral("That file isn't a picture Coal can read. Try a JPG or PNG."));
			return;
		}
		// YouTube wants 16:9 and under 2 MB: crop to 16:9, scale to 1280x720 and save as JPEG.
		const double want = 16.0 / 9.0;
		QRect r = img.rect();
		if (double(r.width()) / r.height() > want)
			r.setWidth(int(r.height() * want)), r.moveLeft((img.width() - r.width()) / 2);
		else
			r.setHeight(int(r.width() / want)), r.moveTop((img.height() - r.height()) / 2);
		img = img.copy(r).scaled(1280, 720, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		QByteArray bytes;
		QBuffer buf(&bytes);
		buf.open(QIODevice::WriteOnly);
		for (int q = 90; q >= 50; q -= 10) {
			bytes.clear();
			buf.seek(0);
			img.save(&buf, "JPG", q);
			if (bytes.size() < 1900 * 1024)
				break;
		}
		thumbBytes = bytes;
		thumb->setPixmap(QPixmap::fromImage(img.scaled(thumb->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
		clearThumb->show();
	}

	void BuildKick()
	{
		kickPage = new QWidget(stack);
		auto *l = new QVBoxLayout(kickPage);
		l->setContentsMargins(0, 6, 0, 0);
		l->setSpacing(8);
		l->addWidget(Section(QStringLiteral("Kick"), kickPage));
		auto *t = new QLabel(QStringLiteral("Kick doesn't let apps change your title or category yet. Set them on your Kick dashboard "
						   "before you go live; Coal streams to Kick with your key either way."),
				     kickPage);
		t->setWordWrap(true);
		l->addWidget(t);
		auto *open = new QPushButton(QStringLiteral("Open my Kick dashboard"), kickPage);
		open->setObjectName(QStringLiteral("coalSoft"));
		open->setAutoDefault(false);
		connect(open, &QPushButton::clicked, this, []() { QDesktopServices::openUrl(QUrl(QStringLiteral("https://dashboard.kick.com/stream"))); });
		l->addWidget(open, 0, Qt::AlignLeft);
		l->addStretch(1);
		stack->addWidget(kickPage);
	}

	/* ---------------- step 3: ready ---------------- */
	void BuildReady()
	{
		readyPage = new QWidget(stack);
		auto *l = new QVBoxLayout(readyPage);
		l->setContentsMargins(0, 6, 0, 0);
		l->setSpacing(8);
		l->addWidget(Section(QStringLiteral("Ready"), readyPage));
		summary = new QLabel(readyPage);
		summary->setWordWrap(true);
		l->addWidget(summary);
		auto *opts = new QHBoxLayout();
		quality = new QComboBox(readyPage);
		const QStringList ids{"smooth", "balanced", "high", "max"};
		const QStringList names{"Smooth (720p30)", "Balanced (720p60)", "High (1080p60)", "Max (1080p60, 8 Mbps)"};
		for (int i = 0; i < ids.size(); i++)
			quality->addItem(names[i], ids[i]);
		const QString cur = main->CoalCurrentQualityPreset();
		if (cur.isEmpty())
			quality->insertItem(0, QStringLiteral("Custom (your settings)"), QString());
		quality->setCurrentIndex(qMax(0, quality->findData(cur.isEmpty() ? QString() : cur)));
		opts->addWidget(new QLabel(QStringLiteral("Quality"), readyPage));
		opts->addWidget(quality, 1);
		l->addLayout(opts);
		record = new QCheckBox(QStringLiteral("Also record to my PC"), readyPage);
		record->setChecked(config_get_bool(App()->GetUserConfig(), "CoalGoLive", "AutoRecord"));
		l->addWidget(record);
		clipIt = new QCheckBox(QStringLiteral("Turn on Clip It (save the last 60 seconds any time)"), readyPage);
		clipIt->setChecked(config_get_bool(App()->GetUserConfig(), "CoalGoLive", "AutoClipIt"));
		l->addWidget(clipIt);
		testStream = new QCheckBox(QStringLiteral("Test stream: really goes to Twitch, but private (no viewers, no follower notification)"), readyPage);
		testStream->setToolTip(QStringLiteral("Uses Twitch's bandwidth test mode. Watch its health on inspector.twitch.tv. Your title isn't changed."));
		l->addWidget(testStream);
		checks = new QLabel(readyPage);
		checks->setObjectName(QStringLiteral("coalGoLiveWarn"));
		checks->setWordWrap(true);
		l->addWidget(checks);
		l->addStretch(1);
		stack->addWidget(readyPage);
	}

	void RunChecks()
	{
		QStringList warn;
		bool anyMic = false, micMuted = false;
		for (int ch = 1; ch <= 6; ch++) {
			OBSSourceAutoRelease s = obs_get_output_source(ch);
			if (s && QString::fromUtf8(obs_source_get_unversioned_id(s)).contains("input_capture")) {
				anyMic = true;
				micMuted = micMuted || obs_source_muted(s);
			}
		}
		OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
		struct Ctx {
			bool mic = false, muted = false;
		} c;
		obs_scene_enum_items(
			obs_scene_from_source(scene),
			[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
				obs_source_t *s = obs_sceneitem_get_source(it);
				if (QString::fromUtf8(obs_source_get_unversioned_id(s)).contains("input_capture")) {
					auto *c = static_cast<Ctx *>(p);
					c->mic = true;
					c->muted = c->muted || obs_source_muted(s);
				}
				return true;
			},
			&c);
		anyMic = anyMic || c.mic;
		micMuted = micMuted || c.muted;
		if (!anyMic)
			warn << QStringLiteral("No mic found. Viewers won't hear you (add one in Sources or Settings > Audio).");
		else if (micMuted)
			warn << QStringLiteral("Your mic is muted.");
		const QString sceneName = QString::fromUtf8(obs_source_get_name(scene)).toLower();
		if (sceneName.contains("ending") || sceneName.contains("right back"))
			warn << QStringLiteral("You're on the \"%1\" scene.").arg(obs_source_get_name(scene));
		if (picked.isEmpty())
			warn << QStringLiteral("Pick where to stream first.");
		checks->setText(warn.isEmpty() ? QString() : QStringLiteral("⚠  ") + warn.join(QStringLiteral("\n⚠  ")));
		checks->setVisible(!warn.isEmpty());
	}

	/* ---------------- moving between steps ---------------- */
	void Next()
	{
		if (step == 0) {
			picked = Picked();
			if (picked.isEmpty()) {
				Status(QStringLiteral("Pick at least one place to stream."), true);
				return;
			}
			status->hide();
			ApplyDestinations();
			pages = {wherePage};
			for (const QString &p : picked) {
				if (p == "twitch")
					pages << twitchPage;
				else if (p == "youtube")
					pages << ytPage;
				else if (p == "kick")
					pages << kickPage;
			}
			pages << readyPage;
			Go(1);
			return;
		}
		if (stack->currentWidget() == twitchPage && hasTwitch && categoryId.isEmpty() && !categoryEdit->text().trimmed().isEmpty()) {
			catHint->setText(QStringLiteral("Pick your game from the list (or clear the box to keep your current one)."));
			categoryEdit->setFocus();
			if (categoryModel->rowCount() > 0)
				completer->complete();
			return;
		}
		if (step + 1 < pages.size()) {
			Go(step + 1);
			return;
		}
		Submit();
	}

	void Go(int to)
	{
		if (to < 0)
			return;
		if (pages.isEmpty())
			pages = {wherePage};
		to = qMin(to, int(pages.size()) - 1);
		step = to;
		stack->setCurrentWidget(pages[to]);
		back->setVisible(to > 0);
		const bool last = pages[to] == readyPage;
		next->setText(last ? (forceGo ? QStringLiteral("Go Live anyway") : QStringLiteral("Go Live")) : QStringLiteral("Next"));
		QStringList names;
		for (const QString &p : picked)
			names << PlatformName(p);
		if (to == 0) {
			sub->setText(QStringLiteral("Pick where you're going live."));
			stepLabel->setText(QString());
		} else {
			sub->setText(QStringLiteral("Streaming to %1").arg(names.join(QStringLiteral(" + "))));
			stepLabel->setText(QStringLiteral("Step %1 of %2").arg(to + 1).arg(pages.size()));
		}
		if (last) {
			const bool twitchOnly = picked.size() == 1 && picked.first() == "twitch";
			testStream->setVisible(twitchOnly);
			if (!twitchOnly)
				testStream->setChecked(false);
			summary->setText(QStringLiteral("You're going live on <b>%1</b>%2.")
						 .arg(names.join(QStringLiteral("</b> + <b>")),
						      picked.size() > 1 && CoalAccount::Get()->useCloud() ? QStringLiteral(" through Coal Cloud") : QString()));
			RunChecks();
		}
		stack->setFixedHeight(pages[to]->sizeHint().height());
		adjustSize();
	}

	void ApplyDestinations()
	{
		CoalAccount *a = CoalAccount::Get();
		if (a->effectivePlatform() != picked.first())
			a->setChosenPlatform(picked.first());
		const QStringList rest = multi->isChecked() ? picked.mid(1) : QStringList();
		if (rest != a->alsoStreamTo())
			a->setAlsoStreamTo(rest);
		if (multi->isChecked() && cloud->isEnabled() && cloud->isChecked() != a->useCloud())
			a->setUseCloud(cloud->isChecked());
	}

	void Status(const QString &t, bool error)
	{
		status->setObjectName(error ? QStringLiteral("coalGoLiveError") : QStringLiteral("coalGoLiveOk"));
		status->setStyleSheet(QString());
		status->setText(t);
		status->show();
	}

	/* ---------------- info from the platforms ---------------- */
	void Load()
	{
		QPointer<GoLiveDialog> self(this);
		CoalAccount::Get()->FetchJson("/api/live/info", [self](const QJsonObject &o) {
			if (self)
				self->Prefill(o);
		});
	}

	void Prefill(const QJsonObject &o)
	{
		const QJsonObject tw = o["twitch"].toObject();
		const QJsonObject yt = o["youtube"].toObject();
		hasTwitch = o.contains("twitch") && !tw.contains("error");
		hasYouTube = o.contains("youtube") && !yt.contains("error");
		if (hasTwitch) {
			if (!tw["title"].toString().isEmpty())
				twTitle->setText(tw["title"].toString());
			const QJsonObject cat = tw["category"].toObject();
			if (!cat.isEmpty() && !cat["id"].toString().isEmpty())
				SetCategory(cat["id"].toString(), cat["name"].toString(), cat["box_art"].toString());
			QStringList tags;
			for (const QJsonValue &t : tw["tags"].toArray())
				tags << t.toString();
			if (!tags.isEmpty())
				tagBox->setTags(tags);
			notifyLink->setText(QStringLiteral("Twitch sends followers a go-live notification by itself. To change its "
							   "text, <a style='color:#FF7A2E' href='https://dashboard.twitch.tv/u/%1/stream-manager'>"
							   "edit it in your Twitch Stream Manager</a>.")
						    .arg(tw["login"].toString()));
			notifyLink->show();
			twNote->hide();
		} else {
			categoryEdit->setEnabled(false);
			twTitle->setEnabled(false);
			twNote->setText(tw["error"].toString() == "reauth"
						? QStringLiteral("Reconnect Twitch on CoalStudio.gg (My Account) once, so Coal can change your title, category and tags.")
						: QStringLiteral("Sign in with Twitch on CoalStudio.gg so Coal can change your title, category and tags. You can still go live."));
		}
		if (hasYouTube) {
			if (!yt["title"].toString().isEmpty())
				ytTitle->setText(yt["title"].toString());
			descEdit->setPlainText(yt["description"].toString());
			ytNote->hide();
		} else {
			ytTitle->setEnabled(false);
			descEdit->setEnabled(false);
			ytNote->setText(yt["error"].toString() == "reauth"
						? QStringLiteral("Reconnect YouTube on CoalStudio.gg so Coal can set your title, description and thumbnail.")
						: QStringLiteral("Sign in with YouTube on CoalStudio.gg so Coal can set your title, description and thumbnail. You can still go live."));
		}
		if (stack->currentWidget())
			stack->setFixedHeight(stack->currentWidget()->sizeHint().height());
		adjustSize();
	}

	void Search()
	{
		const QString q = categoryEdit->text().trimmed();
		const int seq = ++searchSeq;
		QPointer<GoLiveDialog> self(this);
		CoalAccount::Get()->FetchJson("/api/live/categories?q=" + QString::fromUtf8(QUrl::toPercentEncoding(q)),
					      [self, seq](const QJsonObject &o) {
						      if (!self || seq != self->searchSeq || !self->categoryId.isEmpty())
							      return;
						      self->ShowResults(o["categories"].toArray(), self->categoryEdit->text().trimmed().isEmpty());
					      });
	}

	void ShowResults(const QJsonArray &arr, bool popular = false)
	{
		categoryModel->clear();
		for (const QJsonValue &v : arr) {
			const QJsonObject c = v.toObject();
			auto *it = new QStandardItem(c["name"].toString());
			it->setData(c["id"].toString(), Qt::UserRole);
			it->setData(c["box_art"].toString(), Qt::UserRole + 1);
			it->setSizeHint(QSize(0, 48));
			categoryModel->appendRow(it);
			QPointer<QStandardItemModel> model(categoryModel);
			const QString id = c["id"].toString();
			LoadArt(c["box_art"].toString(), this, [model, id](const QPixmap &px) {
				if (!model)
					return;
				for (int r = 0; r < model->rowCount(); r++)
					if (model->item(r)->data(Qt::UserRole).toString() == id)
						model->item(r)->setIcon(QIcon(px));
			});
		}
		if (categoryModel->rowCount() == 0) {
			completer->popup()->hide();
			if (!popular)
				catHint->setText(QStringLiteral("No Twitch category called that. Try a shorter name."));
			return;
		}
		catHint->setText(popular ? QStringLiteral("Popular on Twitch right now. Type to search every game and category.") : QString());
		completer->complete();
	}

	void PickCategory(const QModelIndex &i)
	{
		if (!i.isValid())
			return;
		SetCategory(i.data(Qt::UserRole).toString(), i.data(Qt::DisplayRole).toString(), i.data(Qt::UserRole + 1).toString());
		completer->popup()->hide();
	}

	void SetCategory(const QString &id, const QString &name, const QString &art)
	{
		categoryId = id;
		categoryName = name;
		categoryEdit->setText(name);
		categoryEdit->setCursorPosition(0);
		catHint->clear();
		artAction->setVisible(false);
		QPointer<QAction> act(artAction);
		LoadArt(art, this, [act](const QPixmap &px) {
			if (act) {
				act->setIcon(QIcon(px));
				act->setVisible(true);
			}
		});
		RefreshSuggestions();
	}

	void RefreshSuggestions()
	{
		while (QLayoutItem *it = suggestFlow->takeAt(0)) {
			delete it->widget();
			delete it;
		}
		QStringList ideas = TagIdeasForGame(categoryName);
		for (const QString &t : QString::fromUtf8(config_get_string(App()->GetUserConfig(), "CoalGoLive", "RecentTags")).split(',', Qt::SkipEmptyParts))
			ideas << t;
		ideas << QStringLiteral("English") << QStringLiteral("Chill") << QStringLiteral("Funny") << QStringLiteral("Interactive");
		QStringList shown;
		for (const QString &raw : ideas) {
			const QString t = CleanTag(raw);
			if (t.isEmpty() || shown.contains(t, Qt::CaseInsensitive) || tagBox->tags().contains(t, Qt::CaseInsensitive))
				continue;
			shown << t;
			if (shown.size() > 6)
				break;
			auto *b = new QToolButton(suggestRow);
			b->setObjectName(QStringLiteral("coalTagSuggest"));
			b->setText(QStringLiteral("+ ") + t);
			b->setCursor(Qt::PointingHandCursor);
			connect(b, &QToolButton::clicked, this, [this, t]() { tagBox->Add(t); });
			suggestFlow->addWidget(b);
		}
		suggestRow->setVisible(!shown.isEmpty() && tagBox->tags().size() < 10);
		FitFlowHeight(suggestRow);
		FitFlowHeight(tagBox);
	}

	/* ---------------- go live ---------------- */
	void Submit()
	{
		config_t *cfg = App()->GetUserConfig();
		const QString lastTitle = picked.contains("twitch") ? twTitle->text().trimmed() : ytTitle->text().trimmed();
		config_set_string(cfg, "CoalGoLive", "LastTitle", lastTitle.toUtf8().constData());
		config_set_bool(cfg, "CoalGoLive", "AutoRecord", record->isChecked());
		config_set_string(cfg, "CoalGoLive", "LastTags", tagBox->tags().join(',').toUtf8().constData());
		{
			QStringList recent = tagBox->tags();
			for (const QString &t : QString::fromUtf8(config_get_string(cfg, "CoalGoLive", "RecentTags")).split(',', Qt::SkipEmptyParts))
				if (!recent.contains(t, Qt::CaseInsensitive))
					recent << t;
			config_set_string(cfg, "CoalGoLive", "RecentTags", recent.mid(0, 12).join(',').toUtf8().constData());
		}
		config_set_bool(cfg, "CoalGoLive", "AutoClipIt", clipIt->isChecked());
		const QString q = quality->currentData().toString();
		if (!q.isEmpty() && q != main->CoalCurrentQualityPreset())
			main->CoalApplyQualityPreset(q);

		const bool test = testStream->isVisible() && testStream->isChecked();
		CoalAccount::Get()->setTestStream(test);
		const bool doTwitch = hasTwitch && picked.contains("twitch");
		const bool doYouTube = hasYouTube && picked.contains("youtube");
		if (test || forceGo || (!doTwitch && !doYouTube)) {
			accept();
			return;
		}
		QJsonObject body{{"title", lastTitle}};
		if (doTwitch) {
			QJsonArray tags;
			for (const QString &t : tagBox->tags())
				tags << t;
			QJsonObject tw{{"tags", tags}, {"title", twTitle->text().trimmed()}};
			if (!categoryId.isEmpty())
				tw["category_id"] = categoryId;
			body["twitch"] = tw;
		}
		if (doYouTube)
			body["youtube"] = QJsonObject{{"title", ytTitle->text().trimmed()}, {"description", descEdit->toPlainText()}};
		next->setEnabled(false);
		next->setText(QStringLiteral("Saving…"));
		QPointer<GoLiveDialog> self(this);
		const bool sendThumb = doYouTube && !thumbBytes.isEmpty();
		CoalAccount::Get()->PostJson("/api/live/update", body, [self, sendThumb](int status, const QJsonObject &o) {
			if (!self)
				return;
			QStringList errors;
			for (const QString &p : {QStringLiteral("twitch"), QStringLiteral("youtube")}) {
				const QJsonObject r = o[p].toObject();
				if (r.contains("error"))
					errors << QString("%1: %2").arg(PlatformName(p),
									r["error"].toString() == "reauth"
										? QStringLiteral("reconnect it on CoalStudio.gg (My Account) to allow this")
										: r["detail"].toString(r["error"].toString()));
			}
			if (status != 200)
				errors << QStringLiteral("Couldn't reach CoalStudio.gg");
			if (!sendThumb) {
				self->Finish(errors);
				return;
			}
			self->next->setText(QStringLiteral("Uploading thumbnail…"));
			CoalAccount::Get()->PostBytes("/api/live/youtube-thumbnail", self->thumbBytes, QStringLiteral("image/jpeg"),
						      [self, errors](int st, const QJsonObject &r) mutable {
							      if (!self)
								      return;
							      if (st != 200 || r.contains("error"))
								      errors << QStringLiteral("YouTube thumbnail: ") +
										r["detail"].toString(st == 413 ? QStringLiteral("the picture is too big")
													   : QStringLiteral("didn't upload"));
							      self->Finish(errors);
						      });
		});
	}

	void Finish(const QStringList &errors)
	{
		if (errors.isEmpty()) {
			accept();
			return;
		}
		Status(QStringLiteral("Not everything was updated. ") + errors.join("  ·  "), true);
		forceGo = true;
		next->setEnabled(true);
		next->setText(QStringLiteral("Go Live anyway"));
		adjustSize();
	}

	struct Row {
		QString id;
		QFrame *frame;
		QRadioButton *radio;
		QCheckBox *box;
	};

	OBSBasic *main;
	QStackedWidget *stack;
	QWidget *wherePage, *twitchPage, *ytPage, *kickPage, *readyPage;
	QList<QWidget *> pages;
	int step = 0;
	QLabel *sub, *stepLabel, *status, *summary, *checks, *notifyLink, *twNote, *ytNote, *thumb, *catHint, *tagCount;
	QPushButton *back, *next, *single, *multi, *clearThumb;
	QButtonGroup *radioGroup;
	QCheckBox *cloud = nullptr, *record = nullptr, *clipIt = nullptr, *testStream = nullptr;
	QList<Row> rows;
	QHash<QString, CoalStreamTarget> rowTargets;
	QStringList picked;
	bool paid = false;
	QLineEdit *twTitle, *ytTitle, *categoryEdit;
	QWidget *suggestRow;
	FlowLayout *suggestFlow;
	TagBox *tagBox;
	QAction *artAction;
	QStandardItemModel *categoryModel;
	QCompleter *completer;
	QPlainTextEdit *descEdit;
	QByteArray thumbBytes;
	int searchSeq = 0;
	QString categoryName, categoryId;
	QComboBox *quality;
	QTimer searchTimer;
	bool hasTwitch = false, hasYouTube = false, forceGo = false;
};
} // namespace

/* Go Live button: show the window first (unless turned off), then start streaming. Ending a
   stream goes straight through. */
void OBSBasic::CoalGoLiveClicked()
{
	blog(LOG_INFO, "[Coal] Go Live pressed (streaming=%d, window=%d)", StreamingActive() ? 1 : 0,
	     config_get_bool(App()->GetUserConfig(), "CoalGoLive", "ShowWindow") ? 1 : 0);
	if (StreamingActive()) {
		StreamActionTriggered();
		return;
	}
	GoLiveDialog dlg(this);
	if (dlg.exec() != QDialog::Accepted)
		return;
	StreamActionTriggered();
}

/* After the stream starts: record and arm Clip It if the Go Live window asked for it. */
void OBSBasic::CoalSetupGoLive()
{
	config_set_default_bool(App()->GetUserConfig(), "CoalGoLive", "ShowWindow", true);
	// A test stream lasts one stream: the next one is a real one again.
	connect(this, &OBSBasic::StreamingStopped, this, []() { CoalAccount::Get()->setTestStream(false); });
	connect(this, &OBSBasic::StreamingStarted, this, [this]() {
		if (CoalAccount::Get()->testStream())
			statusBar()->showMessage(QStringLiteral("Test stream: Twitch keeps it private (no viewers, no notifications). "
								"Check it on inspector.twitch.tv."),
						 60000);
		config_t *cfg = App()->GetUserConfig();
		if (config_get_bool(cfg, "CoalGoLive", "AutoRecord") && !obs_frontend_recording_active())
			StartRecording();
		if (config_get_bool(cfg, "CoalGoLive", "AutoClipIt") && outputHandler && outputHandler->replayBuffer &&
		    !outputHandler->ReplayBufferActive())
			StartReplayBuffer();
	});
}
