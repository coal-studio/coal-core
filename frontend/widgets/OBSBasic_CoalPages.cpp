/* Coal pages: the left navigation switches between full-window pages inside Coal (no new windows).
 *  - Editor: the normal scenes/sources/preview layout (the page host is hidden).
 *  - Clips: My Clips (clips saved on this PC, OBSBasic_CoalMyClips.cpp). "Find clips with AI" opens
 *    the website's AI Clips page inside it, with a Back button.
 *  - Alerts: the CoalStudio.gg page, embedded with Coal's built-in browser and signed in with a
 *    one-time link from the app (POST /api/web-session), shown without the website's top bar.
 *  - Overlays: the theme library, embedded as a page.
 * The host covers everything right of the navigation bar and keeps that size when Coal is resized.
 */

#include "OBSBasic.hpp"
#include <utility/CoalApps.hpp>
#include <utility/CoalAccount.hpp>
#ifdef BROWSER_AVAILABLE
#include <docks/BrowserDock.hpp>
#endif

#include <QDesktopServices>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>

namespace {

class PageHost : public QWidget {
public:
	PageHost(OBSBasic *main, QToolBar *nav) : QWidget(main), main(main), nav(nav)
	{
		setObjectName(QStringLiteral("coalPageHost"));
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(QStringLiteral("#coalPageHost { background: #16120F; }"
					     "#coalPageHost QLabel#coalPageNote { color: #9A918A; font-size: 15px; }"));
		auto *l = new QVBoxLayout(this);
		l->setContentsMargins(0, 0, 0, 0);
		stack = new QStackedWidget(this);
		l->addWidget(stack);
		main->installEventFilter(this);
		nav->installEventFilter(this);
		hide();
	}

	QStackedWidget *stack;
	QHash<QString, QWidget *> pages;

	void Place()
	{
		const QRect n = nav->geometry();
		setGeometry(n.right() + 1, n.top(), main->width() - n.right() - 1, n.height());
		raise();
	}

protected:
	bool eventFilter(QObject *, QEvent *e) override
	{
		if (isVisible() && (e->type() == QEvent::Resize || e->type() == QEvent::Move || e->type() == QEvent::LayoutRequest))
			Place();
		return false;
	}

private:
	OBSBasic *main;
	QToolBar *nav;
};

QLabel *Note(QWidget *page, const QString &text, const QString &openPath)
{
	auto *l = qobject_cast<QVBoxLayout *>(page->layout());
	l->addStretch(1);
	auto *note = new QLabel(text, page);
	note->setObjectName(QStringLiteral("coalPageNote"));
	note->setAlignment(Qt::AlignCenter);
	note->setWordWrap(true);
	l->addWidget(note);
	if (!openPath.isEmpty()) {
		auto *open = new QPushButton(QStringLiteral("Open in my browser"), page);
		open->setCursor(Qt::PointingHandCursor);
		QObject::connect(open, &QPushButton::clicked, page,
				 [openPath]() { QDesktopServices::openUrl(QUrl(CoalAccount::Get()->apiBase() + openPath)); });
		l->addWidget(open, 0, Qt::AlignHCenter);
	}
	l->addStretch(2);
	return note;
}

} // namespace

QWidget *CoalCreateAppStorePage(QWidget *parent);

/* page: "editor", "dashboard", "clips", "alerts", "overlays", "apps". */
void OBSBasic::CoalShowPage(const QString &page)
{
	if (!coalNavBar)
		return;
	// Keep the left bar in step when a page is opened from elsewhere (Coaly, a link).
	if (QAction *nav = coalNavBar->findChild<QAction *>(QStringLiteral("coalNav_") + page); nav && !nav->isChecked())
		nav->setChecked(true);
	if (!coalPageHost)
		coalPageHost = new PageHost(this, coalNavBar);
	auto *host = static_cast<PageHost *>(coalPageHost.data());
	if (page == "editor") {
		host->hide();
		return;
	}

	QWidget *w = host->pages.value(page);
	// The Overlays page shows widgets from App Store apps, so rebuild it when your apps change.
	QString appsStamp;
	if (page == "overlays") {
		for (const CoalAppInfo &a : CoalApps::Get()->apps())
			appsStamp += a.slug + (a.installed && a.enabled ? "+" : "-");
		if (w && w->property("coalAppsStamp").toString() != appsStamp) {
			host->pages.remove(page);
			host->stack->removeWidget(w);
			w->deleteLater();
			w = nullptr;
		}
	}
	if (!w) {
		w = new QWidget(host->stack);
		auto *l = new QVBoxLayout(w);
		l->setContentsMargins(0, 0, 0, 0);
		host->pages.insert(page, w);
		host->stack->addWidget(w);

		if (page == "overlays") {
			w->setProperty("coalAppsStamp", appsStamp);
			CoalShowOverlayLibrary(w);
		} else if (page == "dashboard") {
			CoalEmbedHubPage(w, QStringLiteral("dashboard")); // Coal Hub serves the Dashboard (closed source)
		} else if (page == "apps") {
			l->addWidget(CoalCreateAppStorePage(w));
		} else if (page == "clips") {
#ifdef BROWSER_AVAILABLE
			// Coal Engine serves the whole Clips tab (My Clips, Find clips with AI, the editor) from this PC.
			if (cef) {
				Note(w, QStringLiteral("Starting Coal Engine…"), QString());
				QPointer<QWidget> pageRef(w);
				CoalStartEngine([this, pageRef](const QString &url) {
					if (!pageRef)
						return;
					QLayout *pl = pageRef->layout();
					while (QLayoutItem *it = pl->takeAt(0)) {
						if (it->widget())
							it->widget()->deleteLater();
						delete it;
					}
					if (url.isEmpty()) {
						CoalBuildNativeClips(pageRef);
						return;
					}
					OBSBasic::InitBrowserPanelSafeBlock();
					QCefWidget *browser = cef->create_widget(pageRef, url.toStdString(), panel_cookies);
					browser->allowAllPopups(true);
					pl->addWidget(browser);
				});
			} else
#endif
				CoalBuildNativeClips(w);
		} else {
			CoalEmbedSitePage(w, QStringLiteral("/dashboard/alerts"));
		}
	}
	host->stack->setCurrentWidget(w);
	host->Place();
	host->show();
	host->raise();
}

/* The native My Clips page (used when Coal Engine can't run, e.g. Node.js is missing). */
void OBSBasic::CoalBuildNativeClips(QWidget *w)
{
	auto *l = qobject_cast<QVBoxLayout *>(w->layout());
	{
		{
			auto *views = new QStackedWidget(w);
			l->addWidget(views);
			auto *finder = new QWidget(views);
			auto *fl = new QVBoxLayout(finder);
			fl->setContentsMargins(0, 0, 0, 0);
			fl->setSpacing(0);
			auto *bar = new QWidget(finder);
			bar->setStyleSheet(QStringLiteral("background: #16120F;"));
			auto *bl = new QHBoxLayout(bar);
			bl->setContentsMargins(16, 10, 16, 6);
			auto *back = new QPushButton(QStringLiteral("‹ Back to My Clips"), bar);
			back->setCursor(Qt::PointingHandCursor);
			back->setStyleSheet(QStringLiteral("QPushButton { background: #2A2420; color: #EDE6DE; border: 1px solid #3A332D; border-radius: 8px; "
							   "padding: 7px 14px; font-weight: 700; } QPushButton:hover { border-color: #FF6A1A; }"));
			bl->addWidget(back);
			bl->addStretch(1);
			fl->addWidget(bar);
			auto *web = new QWidget(finder);
			web->setLayout(new QVBoxLayout());
			web->layout()->setContentsMargins(0, 0, 0, 0);
			fl->addWidget(web, 1);
			QWidget *mine = CoalCreateMyClipsPage(views, [this, views, finder, web]() {
				views->setCurrentWidget(finder);
				if (!web->property("loaded").toBool()) {
					web->setProperty("loaded", true);
					CoalEmbedSitePage(web, QStringLiteral("/dashboard/clips"));
				}
			});
			views->addWidget(mine);
			views->addWidget(finder);
			connect(back, &QPushButton::clicked, this, [this, views, mine]() {
				CoalReloadMyClips(mine); // new clips from the AI run show up right away
				views->setCurrentWidget(mine);
			});
		}
	}
}

/* A CoalStudio.gg page inside Coal, opened already signed in (one-time link), without the site's top bar. */
void OBSBasic::CoalEmbedSitePage(QWidget *w, const QString &path)
{
#ifdef BROWSER_AVAILABLE
			if (cef) {
				Note(w, QStringLiteral("Loading…"), QString());
				QPointer<QWidget> pageRef(w);
				// One-time sign-in link so the page opens already signed in as this Coal account.
				CoalAccount::Get()->PostJson(
					"/api/web-session", QJsonObject{{"next", path + "?embed=1"}},
					[pageRef, path](int status, const QJsonObject &o) {
						if (!pageRef)
							return;
						QLayout *l = pageRef->layout();
						while (QLayoutItem *it = l->takeAt(0)) {
							if (it->widget())
								it->widget()->deleteLater();
							delete it;
						}
						const QString url = status == 200 && o.contains("url")
									    ? o["url"].toString()
									    : CoalAccount::Get()->apiBase() + path + "?embed=1";
						OBSBasic::InitBrowserPanelSafeBlock();
						QCefWidget *browser = cef->create_widget(pageRef, url.toStdString(), panel_cookies);
						browser->allowAllPopups(true);
						l->addWidget(browser);
					});
			} else
#endif
		Note(w, QStringLiteral("This page needs Coal's built-in browser (included in the Windows build)."), path);
}
