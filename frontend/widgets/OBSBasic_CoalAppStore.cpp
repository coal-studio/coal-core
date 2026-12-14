/* Coal App Store page (left navigation > App Store): a native marketplace for apps that add features
 * to Coal. Browse (featured, categories, Official by Coal, Community), Installed, Updates, search, and
 * a page per app with screenshots, what it does, permissions, install / on-off / update / uninstall and
 * the app's own settings. Everything here and on CoalStudio.gg > App Store is the same list
 * (utility/CoalApps.cpp).
 */

#include "OBSBasic.hpp"
#include <utility/CoalAccount.hpp>
#include <utility/CoalApps.hpp>
#include "CoalFlowLayout.hpp"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialog>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace {

const char *kStoreStyle = R"(
#coalStore { background: #16120F; }
#coalStore QLabel { color: #EDE6DE; }
#coalStore QScrollArea { background: transparent; border: 0; }
#coalStore QScrollArea > QWidget > QWidget { background: transparent; }
QLabel#asTitle { font-family: "CoalDisplay"; font-size: 40px; color: #F4EEE9; letter-spacing: 1px; }
QLabel#asSub, QLabel#asMuted { color: #9C9188; }
QLabel#asSection { font-family: "CoalDisplay"; font-size: 28px; color: #F4EEE9; letter-spacing: .5px; }
QPushButton#asTab { background: #171412; border: 1px solid #2E2925; color: #BDB2A8; font-weight: 700; padding: 8px 16px; border-radius: 0; }
QPushButton#asTab:hover { color: #EDE6DE; border-color: #4A3A2E; }
QPushButton#asTab:checked { background: #FF6A1A; color: #160B04; border-color: #FF6A1A; }
QPushButton#asChip { background: #0E0D0C; border: 1px solid #2E2925; color: #EDE6DE; font-weight: 700; padding: 7px 14px; border-radius: 0; }
QPushButton#asChip:hover { border-color: #4A3A2E; }
QPushButton#asChip:checked { border-color: #FF6A1A; color: #FFB27A; }
QLineEdit#asSearch { background: #0E0D0C; border: 1px solid #3A332D; color: #EDE6DE; padding: 7px 10px; min-width: 240px; }
QLineEdit#asSearch:focus { border-color: #FF6A1A; }
QFrame#asCard { background: #171412; border: 1px solid #2A2420; }
QFrame#asCard:hover { border-color: #FF6A1A; }
QLabel#asCardName { font-weight: 800; font-size: 15px; }
QLabel#asBadge { font-size: 10px; font-weight: 800; padding: 1px 6px; }
QFrame#asPanel { background: #171412; border: 1px solid #2A2420; }
QLabel#asPanelTitle { font-family: "CoalDisplay"; font-size: 24px; color: #F4EEE9; }
QPushButton#asPrimary { background: #FF6A1A; color: #160B04; border: 0; font-weight: 800; padding: 9px 20px; border-radius: 0; }
QPushButton#asPrimary:hover { background: #FF8A3D; }
QPushButton#asPrimary:disabled { background: #5A3A24; color: #9A918A; }
QPushButton#asGhost { background: #241E19; border: 1px solid #3A322C; color: #EDE6DE; font-weight: 700; padding: 8px 16px; border-radius: 0; }
QPushButton#asGhost:hover { border-color: #FF6A1A; }
#coalStore QCheckBox { color: #EDE6DE; spacing: 8px; }
#coalStore QComboBox, #coalStore QSpinBox, #coalStore QDoubleSpinBox, #coalStore QLineEdit, #coalStore QPlainTextEdit {
  background: #0E0D0C; border: 1px solid #3A332D; color: #EDE6DE; padding: 5px 8px; border-radius: 0; }
#coalStore QComboBox:focus, #coalStore QSpinBox:focus, #coalStore QLineEdit:focus, #coalStore QPlainTextEdit:focus { border-color: #FF6A1A; }
#coalStore QComboBox QAbstractItemView { background: #171412; color: #EDE6DE; selection-background-color: #FF6A1A; selection-color: #160B04; }
#coalStore QSlider::groove:horizontal { height: 4px; background: #3A332D; }
#coalStore QSlider::sub-page:horizontal { background: #FF6A1A; }
#coalStore QSlider::handle:horizontal { background: #FF8A3D; width: 14px; margin: -6px 0; border-radius: 7px; }
#coalStore QListWidget { background: #0E0D0C; border: 1px solid #2A2420; color: #EDE6DE; }
#coalStore QListWidget::item { padding: 4px 6px; border-bottom: 1px solid #1F1B18; }
#coalStore QListWidget::item:selected { background: #2A1C12; color: #FFB27A; }
QLabel#asField { color: #BDB2A8; font-weight: 700; }
QLabel#asNote { color: #9C9188; font-size: 12px; }
QCheckBox#asSwitch { color: #EDE6DE; font-weight: 700; spacing: 8px; }
QCheckBox#asSwitch::indicator { width: 40px; height: 22px; border-radius: 11px; background: #3A332D; image: url(none); }
QCheckBox#asSwitch::indicator:checked { background: #FF6A1A; }
)";

QPixmap Rounded(const QPixmap &src, const QSize &size, int radius, bool cover = true)
{
	const qreal dpr = 2.0;
	QPixmap out(size * dpr);
	out.setDevicePixelRatio(dpr);
	out.fill(Qt::transparent);
	QPainter p(&out);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	QPainterPath clip;
	clip.addRoundedRect(QRectF(QPointF(0, 0), QSizeF(size)), radius, radius);
	p.setClipPath(clip);
	const QPixmap s = src.scaled(size * dpr, cover ? Qt::KeepAspectRatioByExpanding : Qt::KeepAspectRatio, Qt::SmoothTransformation);
	p.drawPixmap(QRectF(QPointF(0, 0), QSizeF(size)), s, QRectF((s.width() - size.width() * dpr) / 2, (s.height() - size.height() * dpr) / 2, size.width() * dpr, size.height() * dpr));
	return out;
}

/* A label that shows a picture from CoalStudio.gg (with a dark placeholder while it loads). */
QLabel *Picture(const QString &url, const QSize &size, int radius, QWidget *parent)
{
	auto *l = new QLabel(parent);
	l->setFixedSize(size);
	l->setStyleSheet(QStringLiteral("background:#0E0C0A;border-radius:%1px;").arg(radius));
	QPointer<QLabel> ref(l);
	CoalApps::Get()->LoadImage(url, l, [ref, size, radius](const QPixmap &px) {
		if (ref) {
			ref->setStyleSheet(QString());
			ref->setPixmap(Rounded(px, size, radius));
		}
	});
	return l;
}

class Clickable : public QObject {
public:
	Clickable(QWidget *w, std::function<void()> cb) : QObject(w), cb(std::move(cb))
	{
		w->installEventFilter(this);
		w->setCursor(Qt::PointingHandCursor);
	}

protected:
	bool eventFilter(QObject *, QEvent *e) override
	{
		if (e->type() == QEvent::MouseButtonRelease && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton) {
			cb();
			return true;
		}
		return false;
	}

private:
	std::function<void()> cb;
};

QLabel *Badge(const CoalAppInfo &a, QWidget *parent)
{
	QString text, style;
	const CoalApps::Local local = CoalApps::Get()->LocalState(a.slug);
	if (a.installed && local == CoalApps::Local::Downloading)
		text = "DOWNLOADING", style = "background:#3A2A08;color:#FFB27A;";
	else if (a.installed && local == CoalApps::Local::Failed)
		text = "RETRY", style = "background:#3A1410;color:#FF8A7A;";
	else if (a.update)
		text = "UPDATE", style = "background:#3A2A08;color:#FFD34D;";
	else if (a.installed && a.enabled)
		text = "ON", style = "background:#16301F;color:#7BD8A3;";
	else if (a.installed)
		text = "OFF", style = "background:#2A2420;color:#9C9188;";
	else if (a.tier == "premium")
		text = "EMBER", style = "background:#2A1F40;color:#C9B5FF;";
	if (text.isEmpty())
		return nullptr;
	auto *b = new QLabel(text, parent);
	b->setObjectName(QStringLiteral("asBadge"));
	b->setStyleSheet(style);
	return b;
}

class AppStorePage : public QWidget {
public:
	explicit AppStorePage(QWidget *parent) : QWidget(parent)
	{
		setObjectName(QStringLiteral("coalStore"));
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(QString::fromUtf8(kStoreStyle));
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(0, 0, 0, 0);
		pages = new QStackedWidget(this);
		root->addWidget(pages);

		// ---- browse ----
		browseScroll = new QScrollArea(pages);
		browseScroll->setWidgetResizable(true);
		browseScroll->setFrameShape(QFrame::NoFrame);
		browse = new QWidget();
		browseScroll->setWidget(browse);
		auto *bl = new QVBoxLayout(browse);
		bl->setContentsMargins(28, 20, 28, 28);
		bl->setSpacing(10);

		auto *title = new QLabel(QStringLiteral("APP STORE"), browse);
		title->setObjectName(QStringLiteral("asTitle"));
		bl->addWidget(title);
		auto *sub = new QLabel(QStringLiteral("Apps that add new powers to Coal. Install one here and it downloads straight away; install one on "
						      "CoalStudio.gg and Coal downloads it the next time it opens."),
				       browse);
		sub->setObjectName(QStringLiteral("asSub"));
		sub->setWordWrap(true);
		bl->addWidget(sub);

		auto *tabs = new QHBoxLayout();
		tabs->setSpacing(6);
		for (const char *t : {"App Store", "Installed", "Updates"}) {
			auto *b = new QPushButton(QString::fromUtf8(t), browse);
			b->setObjectName(QStringLiteral("asTab"));
			b->setCheckable(true);
			b->setCursor(Qt::PointingHandCursor);
			tabs->addWidget(b);
			tabButtons << b;
			const int idx = tabButtons.size() - 1;
			connect(b, &QPushButton::clicked, this, [this, idx]() {
				tab = idx;
				Render();
			});
		}
		tabs->addStretch(1);
		search = new QLineEdit(browse);
		search->setObjectName(QStringLiteral("asSearch"));
		search->setPlaceholderText(QStringLiteral("Search apps"));
		search->setClearButtonEnabled(true);
		tabs->addWidget(search);
		bl->addLayout(tabs);
		connect(search, &QLineEdit::textChanged, this, [this]() { Render(); });

		sectionTitle = new QLabel(browse);
		sectionTitle->setObjectName(QStringLiteral("asSection"));
		bl->addWidget(sectionTitle);
		officialHost = new QWidget(browse);
		officialFlow = new CoalFlowLayout(officialHost, 12);
		bl->addWidget(officialHost);
		emptyNote = new QLabel(browse);
		emptyNote->setObjectName(QStringLiteral("asMuted"));
		emptyNote->setWordWrap(true);
		bl->addWidget(emptyNote);

		communityTitle = new QLabel(QStringLiteral("COMMUNITY"), browse);
		communityTitle->setObjectName(QStringLiteral("asSection"));
		bl->addSpacing(6);
		bl->addWidget(communityTitle);
		communityHost = new QWidget(browse);
		communityFlow = new CoalFlowLayout(communityHost, 12);
		bl->addWidget(communityHost);
		communityNote = new QLabel(QStringLiteral("Apps from other developers are coming soon. Want to build one? Tell us on CoalStudio.gg > Support."), browse);
		communityNote->setObjectName(QStringLiteral("asMuted"));
		bl->addWidget(communityNote);
		bl->addStretch(1);
		pages->addWidget(browseScroll);

		// ---- detail ----
		detailScroll = new QScrollArea(pages);
		detailScroll->setWidgetResizable(true);
		detailScroll->setFrameShape(QFrame::NoFrame);
		pages->addWidget(detailScroll);

		connect(CoalApps::Get(), &CoalApps::changed, this, [this]() {
			Render();
			if (pages->currentWidget() == detailScroll && !detailSlug.isEmpty())
				ShowDetail(detailSlug, true);
		});
		CoalApps::Get()->Refresh();
		Render();
	}

	/* Back to the store list, or straight to one app's page. */
	void Open(const QString &slug)
	{
		if (slug.isEmpty() || !CoalApps::Get()->find(slug)) {
			detailSlug.clear();
			tab = 0;
			Render();
			pages->setCurrentWidget(browseScroll);
		} else {
			ShowDetail(slug);
		}
	}

private:
	QFrame *Card(const CoalAppInfo &a, QWidget *host)
	{
		const int width = 262;
		auto *card = new QFrame(host);
		card->setObjectName(QStringLiteral("asCard"));
		card->setFixedWidth(width);
		auto *l = new QVBoxLayout(card);
		l->setContentsMargins(0, 0, 0, 10);
		l->setSpacing(8);
		const QSize bs(width - 2, (width - 2) * 9 / 16);
		l->addWidget(Picture(a.banner, bs, 0, card));
		auto *row = new QHBoxLayout();
		row->setContentsMargins(10, 0, 10, 0);
		row->setSpacing(10);
		row->addWidget(Picture(a.icon, QSize(40, 40), 9, card));
		auto *col = new QVBoxLayout();
		col->setSpacing(1);
		auto *nameRow = new QHBoxLayout();
		nameRow->setSpacing(6);
		auto *name = new QLabel(a.name, card);
		name->setObjectName(QStringLiteral("asCardName"));
		nameRow->addWidget(name);
		if (QLabel *b = Badge(a, card))
			nameRow->addWidget(b);
		nameRow->addStretch(1);
		col->addLayout(nameRow);
		auto *dev = new QLabel(a.official ? QStringLiteral("Official · Coal") : QStringLiteral("by %1").arg(a.developer), card);
		dev->setObjectName(QStringLiteral("asMuted"));
		col->addWidget(dev);
		row->addLayout(col, 1);
		l->addLayout(row);
		const QString slug = a.slug;
		new Clickable(card, [this, slug]() { ShowDetail(slug); });
		card->setToolTip(a.tagline);
		return card;
	}

	void Render()
	{
		CoalApps *apps = CoalApps::Get();
		for (int i = 0; i < tabButtons.size(); i++)
			tabButtons[i]->setChecked(i == tab);
		int nInstalled = 0, nUpdates = 0;
		for (const CoalAppInfo &a : apps->apps()) {
			nInstalled += a.installed;
			nUpdates += a.update;
		}
		tabButtons[1]->setText(QStringLiteral("Installed  %1").arg(nInstalled));
		tabButtons[2]->setText(nUpdates ? QStringLiteral("Updates  %1").arg(nUpdates) : QStringLiteral("Updates"));
		const QString q = search->text().trimmed().toLower();
		const bool storeHome = tab == 0 && q.isEmpty();
		officialFlow->Clear();
		communityFlow->Clear();
		int nOfficial = 0, nCommunity = 0;
		for (const CoalAppInfo &a : apps->apps()) {
			if (tab == 1 && !a.installed)
				continue;
			if (tab == 2 && !a.update)
				continue;
			if (!q.isEmpty() && !(a.name + " " + a.tagline + " " + a.category + " " + a.description).toLower().contains(q))
				continue;
			// Store home: Official and Community. Installed / Updates / search: one list.
			if (storeHome && !a.official) {
				communityFlow->addWidget(Card(a, communityHost));
				nCommunity++;
			} else {
				officialFlow->addWidget(Card(a, officialHost));
				nOfficial++;
			}
		}
		sectionTitle->setText(tab == 1 ? QStringLiteral("INSTALLED") : tab == 2 ? QStringLiteral("UPDATES")
								 : !q.isEmpty()    ? QStringLiteral("RESULTS")
										   : QStringLiteral("OFFICIAL BY COAL"));
		QString empty;
		if (!apps->loaded())
			empty = CoalAccount::Get()->signedIn() ? QStringLiteral("Loading the App Store…")
							       : QStringLiteral("Log in to Coal to see the App Store.");
		else if (nOfficial == 0)
			empty = tab == 1 ? QStringLiteral("No apps yet. Pick one from the App Store.")
				: tab == 2 ? QStringLiteral("Everything's up to date.")
					   : QStringLiteral("No apps match that.");
		emptyNote->setText(empty);
		emptyNote->setVisible(!empty.isEmpty());
		officialHost->setVisible(nOfficial > 0);
		communityTitle->setVisible(storeHome);
		communityHost->setVisible(storeHome && nCommunity > 0);
		communityNote->setVisible(storeHome && nCommunity == 0);
	}

	/* ---------------- one app ---------------- */
	QFrame *Panel(const QString &title, QWidget *parent, QVBoxLayout **body)
	{
		auto *p = new QFrame(parent);
		p->setObjectName(QStringLiteral("asPanel"));
		auto *l = new QVBoxLayout(p);
		l->setContentsMargins(18, 14, 18, 16);
		l->setSpacing(8);
		if (!title.isEmpty()) {
			auto *t = new QLabel(title.toUpper(), p);
			t->setObjectName(QStringLiteral("asPanelTitle"));
			l->addWidget(t);
		}
		*body = l;
		return p;
	}

	void ShowDetail(const QString &slug, bool keepScroll = false)
	{
		const CoalAppInfo *found = CoalApps::Get()->find(slug);
		if (!found)
			return;
		const CoalAppInfo a = *found;
		detailSlug = slug;
		const int scrollY = keepScroll ? detailScroll->verticalScrollBar()->value() : 0;
		QWidget *old = detailScroll->takeWidget();
		if (old)
			old->deleteLater();
		auto *page = new QWidget();
		auto *l = new QVBoxLayout(page);
		const int vw = detailScroll->viewport()->width();
		l->setContentsMargins(36, 18, qMax(36, vw - 1180 - 36), 36); // keep the page a readable width on wide screens
		l->setSpacing(14);

		auto *back = new QPushButton(QStringLiteral("‹  App Store"), page);
		back->setObjectName(QStringLiteral("asGhost"));
		back->setCursor(Qt::PointingHandCursor);
		connect(back, &QPushButton::clicked, this, [this]() {
			detailSlug.clear();
			pages->setCurrentWidget(browseScroll);
		});
		l->addWidget(back, 0, Qt::AlignLeft);

		const int heroW = qBound(600, vw - 72, 1180);
		l->addWidget(Picture(a.banner, QSize(heroW, qMin(heroW * 9 / 21, 380)), 0, page));

		// header: icon, name, actions
		auto *head = new QHBoxLayout();
		head->setSpacing(16);
		head->addWidget(Picture(a.icon, QSize(88, 88), 20, page));
		auto *nameCol = new QVBoxLayout();
		nameCol->setSpacing(2);
		auto *name = new QLabel(a.name.toUpper(), page);
		name->setObjectName(QStringLiteral("asTitle"));
		nameCol->addWidget(name);
		auto *dev = new QLabel(QStringLiteral("%1 · %2 · version %3")
					       .arg(a.official ? QStringLiteral("Official · Coal") : QStringLiteral("by ") + a.developer, a.category, a.version),
				       page);
		dev->setObjectName(QStringLiteral("asMuted"));
		nameCol->addWidget(dev);
		head->addLayout(nameCol, 1);
		message = new QLabel(page);
		message->setObjectName(QStringLiteral("asMuted"));
		auto busy = [this](QPushButton *b, const QString &t) {
			b->setEnabled(false);
			b->setText(t);
		};
		const QString aslug = a.slug;
		auto act = [this, aslug](const QString &action) {
			CoalApps::Get()->Act(aslug, action, [self = QPointer<AppStorePage>(this)](bool ok, const QString &msg) {
				if (self && !ok && self->message)
					self->message->setText(msg);
			});
		};
		if (!a.entitled) {
			auto *b = new QPushButton(QStringLiteral("Get Ember to use it"), page);
			b->setObjectName(QStringLiteral("asPrimary"));
			connect(b, &QPushButton::clicked, this, []() { QDesktopServices::openUrl(QUrl(CoalAccount::Get()->apiBase() + "/pro")); });
			head->addWidget(b);
		} else if (!a.installed) {
			auto *b = new QPushButton(QStringLiteral("+  Install"), page);
			b->setObjectName(QStringLiteral("asPrimary"));
			b->setCursor(Qt::PointingHandCursor);
			connect(b, &QPushButton::clicked, this, [b, busy, act]() {
				busy(b, QStringLiteral("Installing…"));
				act(QStringLiteral("install"));
			});
			head->addWidget(b);
		} else {
			if (a.update) {
				auto *u = new QPushButton(QStringLiteral("Update to %1").arg(a.version), page);
				u->setObjectName(QStringLiteral("asPrimary"));
				connect(u, &QPushButton::clicked, this, [u, busy, act]() {
					busy(u, QStringLiteral("Updating…"));
					act(QStringLiteral("update"));
				});
				head->addWidget(u);
			}
			auto *sw = new QCheckBox(a.enabled ? QStringLiteral("On") : QStringLiteral("Off"), page);
			sw->setObjectName(QStringLiteral("asSwitch"));
			sw->setChecked(a.enabled);
			sw->setCursor(Qt::PointingHandCursor);
			connect(sw, &QCheckBox::toggled, this, [sw, act](bool on) {
				sw->setText(on ? QStringLiteral("On") : QStringLiteral("Off"));
				act(on ? QStringLiteral("enable") : QStringLiteral("disable"));
			});
			head->addWidget(sw);
			auto *un = new QPushButton(QStringLiteral("Uninstall"), page);
			un->setObjectName(QStringLiteral("asGhost"));
			connect(un, &QPushButton::clicked, this, [this, un, busy, act, a]() {
				if (QMessageBox::question(window(), QStringLiteral("Uninstall %1?").arg(a.name),
							  QStringLiteral("%1 switches off here and on CoalStudio.gg. You can install it again any time.").arg(a.name)) !=
				    QMessageBox::Yes)
					return;
				busy(un, QStringLiteral("Removing…"));
				act(QStringLiteral("uninstall"));
			});
			head->addWidget(un);
		}
		l->addLayout(head);
		const CoalApps::Local local = CoalApps::Get()->LocalState(a.slug);
		QString status = a.tagline;
		if (a.installed) {
			if (local == CoalApps::Local::Downloading)
				status = QStringLiteral("Downloading to this PC… %1%").arg(CoalApps::Get()->DownloadPercent(a.slug));
			else if (local == CoalApps::Local::Failed)
				status = QStringLiteral("Couldn't download it: %1").arg(CoalApps::Get()->DownloadError(a.slug));
			else if (local != CoalApps::Local::Ready)
				status = QStringLiteral("Installed on your account. Downloading to this PC…");
			else
				status = a.enabled ? QStringLiteral("Downloaded to this PC (version %1) and on. It runs while Coal is open.").arg(a.installedVersion)
						   : QStringLiteral("Downloaded to this PC but switched off. It uses nothing while it's off.");
		}
		message->setText(status);
		auto *msgRow = new QHBoxLayout();
		msgRow->addWidget(message, 1);
		if (a.installed && local == CoalApps::Local::Failed) {
			auto *retry = new QPushButton(QStringLiteral("Try again"), page);
			retry->setObjectName(QStringLiteral("asGhost"));
			connect(retry, &QPushButton::clicked, this, [aslug]() { CoalApps::Get()->RetryDownload(aslug); });
			msgRow->addWidget(retry);
		}
		l->addLayout(msgRow);

		auto *cols = new QHBoxLayout();
		cols->setSpacing(18);
		auto *left = new QVBoxLayout();
		left->setSpacing(14);
		auto *right = new QVBoxLayout();
		right->setSpacing(14);
		QVBoxLayout *body;

		// the app's own settings, while it's installed
		if (a.installed) {
			if (CoalAppModule *m = CoalApps::Get()->Module(a.slug)) {
				QFrame *p = Panel(QStringLiteral("Settings"), page, &body);
				if (!a.enabled) {
					auto *n = new QLabel(QStringLiteral("Switch it on to use it. Your settings are kept."), p);
					n->setObjectName(QStringLiteral("asMuted"));
					body->addWidget(n);
				}
				body->addWidget(m->CreateSettings(p));
				left->addWidget(p);
			}
		}
		{
			QFrame *p = Panel(QStringLiteral("About"), page, &body);
			auto *t = new QLabel(a.description, p);
			t->setWordWrap(true);
			t->setStyleSheet(QStringLiteral("font-size:14px;"));
			body->addWidget(t);
			left->addWidget(p);
		}
		{
			QFrame *p = Panel(QStringLiteral("Screenshots"), page, &body);
			auto *row = new QGridLayout();
			row->setSpacing(10);
			QStringList shots{a.banner};
			shots << a.screenshots;
			const int sw = qMax(220, (heroW * 62 / 100 - 60) / 2);
			for (int i = 0; i < shots.size(); i++) {
				QLabel *pic = Picture(shots[i], QSize(sw, sw * 9 / 16), 0, p);
				const QString url = shots[i];
				new Clickable(pic, [this, url]() { Zoom(url); });
				row->addWidget(pic, i / 2, i % 2);
			}
			body->addLayout(row);
			left->addWidget(p);
		}
		{
			QFrame *p = Panel(QStringLiteral("What it does"), page, &body);
			for (const QString &f : a.features) {
				auto *t = new QLabel(QStringLiteral("<span style='color:#FF8A3D'>✓</span>&nbsp;&nbsp;") + f.toHtmlEscaped(), p);
				t->setWordWrap(true);
				body->addWidget(t);
			}
			left->addWidget(p);
		}
		left->addStretch(1);
		{
			QFrame *p = Panel(QStringLiteral("Details"), page, &body);
			auto row = [&](const QString &k, const QString &v) {
				auto *h = new QHBoxLayout();
				auto *kl = new QLabel(k, p);
				kl->setObjectName(QStringLiteral("asMuted"));
				h->addWidget(kl);
				h->addStretch(1);
				h->addWidget(new QLabel(QStringLiteral("<b>%1</b>").arg(v.toHtmlEscaped()), p));
				body->addLayout(h);
			};
			row(QStringLiteral("Version"), a.version);
			if (a.installed)
				row(QStringLiteral("You have"), a.installedVersion);
			row(QStringLiteral("Developer"), a.official ? QStringLiteral("Coal") : a.developer);
			row(QStringLiteral("Price"), a.tier == "premium" ? QStringLiteral("With Ember") : QStringLiteral("Free"));
			right->addWidget(p);
		}
		{
			QFrame *p = Panel(QStringLiteral("Permissions"), page, &body);
			for (const QString &f : a.permissions) {
				auto *t = new QLabel(QStringLiteral("•&nbsp;&nbsp;") + f.toHtmlEscaped(), p);
				t->setWordWrap(true);
				body->addWidget(t);
			}
			right->addWidget(p);
		}
		if (!a.changelog.isEmpty()) {
			QFrame *p = Panel(QStringLiteral("What's new"), page, &body);
			auto *t = new QLabel(a.changelog, p);
			t->setWordWrap(true);
			t->setObjectName(QStringLiteral("asMuted"));
			body->addWidget(t);
			right->addWidget(p);
		}
		right->addStretch(1);
		cols->addLayout(left, 62);
		cols->addLayout(right, 38);
		l->addLayout(cols);
		l->addStretch(1);

		detailScroll->setWidget(page);
		pages->setCurrentWidget(detailScroll);
		QTimer::singleShot(0, this, [this, scrollY]() { detailScroll->verticalScrollBar()->setValue(scrollY); });
	}

	void Zoom(const QString &url)
	{
		auto *d = new QDialog(window());
		d->setAttribute(Qt::WA_DeleteOnClose);
		d->setWindowTitle(QStringLiteral("Screenshot"));
		d->setStyleSheet(QStringLiteral("background:#000;"));
		auto *l = new QVBoxLayout(d);
		l->setContentsMargins(0, 0, 0, 0);
		const QSize s(1280, 720);
		QLabel *pic = Picture(url, s, 0, d);
		l->addWidget(pic);
		new Clickable(pic, [d]() { d->close(); });
		d->show();
	}

	QStackedWidget *pages;
	QScrollArea *browseScroll, *detailScroll;
	QWidget *browse, *officialHost, *communityHost;
	CoalFlowLayout *officialFlow, *communityFlow;
	QLabel *sectionTitle, *emptyNote, *communityTitle, *communityNote;
	QPointer<QLabel> message;
	QLineEdit *search;
	QList<QPushButton *> tabButtons;
	int tab = 0;
	QString detailSlug;
};

} // namespace

static QPointer<AppStorePage> gStorePage;

QWidget *CoalCreateAppStorePage(QWidget *parent)
{
	gStorePage = new AppStorePage(parent);
	return gStorePage;
}

/* Coaly: open the App Store (and one app's page). */
void CoalAppStoreOpen(const QString &slug)
{
	OBSBasic *main = OBSBasic::Get();
	if (!main)
		return;
	main->CoalOpenPage(QStringLiteral("apps"));
	if (gStorePage)
		gStorePage->Open(slug);
}

/* Official apps. The Coal Captions source type is registered right away (before the scene collection
   loads, so saved caption sources come back); the modules register once Coal has finished starting, and
   CoalApps starts the ones that are installed and on. */
void CoalRegisterCaptionsSource();
void CoalRegisterHud();
void CoalRegisterGuard();
void CoalRegisterCaptions();

void OBSBasic::CoalSetupApps()
{
	blog(LOG_INFO, "[Coal] App Store: registering the captions source");
	CoalRegisterCaptionsSource();
	QTimer::singleShot(0, this, []() {
		blog(LOG_INFO, "[Coal] App Store: HUD");
		CoalRegisterHud();
		blog(LOG_INFO, "[Coal] App Store: Guard");
		CoalRegisterGuard();
		blog(LOG_INFO, "[Coal] App Store: Captions");
		CoalRegisterCaptions();
		blog(LOG_INFO, "[Coal] App Store: ready");
	});
}

void OBSBasic::CoalStopApps()
{
	CoalApps::Get()->StopAll();
}
