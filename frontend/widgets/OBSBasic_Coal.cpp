#include <QToolButton>
/******************************************************************************
    Coal: Streamlabs-style main window layout.

    Replaces OBS's default dock arrangement with:
      - a slim left navigation bar (Editor, Clips, Overlays, Alerts, Settings)
      - a large preview in the center
      - Scenes, Sources and Audio Mixer side by side along the bottom
      - a full-height Chat panel on the right
      - a footer bar with Record and a big Go Live button

    All OBS docks still exist and can be shown again from the Docks menu.
    Licensed under the GNU GPL v2 or later, like the rest of OBS Studio.
******************************************************************************/

#include "OBSBasic.hpp"
QWidget *CoalMakeChatPanel(QWidget *parent);
#include <utility/CoalAccount.hpp>
#include "CoalMascot.hpp"
#include <QDesktopServices>
#include <QMenu>

#include <docks/OBSDock.hpp>
#include <qt-wrappers.hpp>
#ifdef BROWSER_AVAILABLE
#include <docks/BrowserDock.hpp>
#endif

#include <QPainter>
#include <QMouseEvent>
#include <QDockWidget>
#include <algorithm>
#include <QMenuBar>
#include <QStatusBar>
#include <QActionGroup>
#include <QComboBox>
#include <QLineEdit>
#include <QRegularExpression>
#include <QStackedLayout>
#include <QTimer>
#include <QFontDatabase>
#include <utility/platform.hpp>
#include <QDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>
#include <QPushButton>
#include <QPixmap>
#include <QMainWindow>

/* Keeps a widget exactly as tall as its layout wants, re-measured whenever its style, font or
   contents change. A dock around it then gets the right height automatically (title + frame). */
class CoalFitHeight : public QObject {
public:
	explicit CoalFitHeight(QWidget *w) : QObject(w), w(w)
	{
		w->installEventFilter(this);
		if (QWidget *dock = w->parentWidget()) {
			dock->installEventFilter(this); // the dock: catch it being resized or moved by the main window
			if (dock->parentWidget())
				dock->parentWidget()->installEventFilter(this); // the main window: maximize, restore, resize
		}
		QTimer::singleShot(0, this, [this]() { Fit(); });
		// Saved window layouts are restored after start-up; re-fit once they're in place.
		QTimer::singleShot(1500, this, [this]() { Fit(); });
	}

protected:
	bool eventFilter(QObject *, QEvent *e) override
	{
		switch (e->type()) {
		case QEvent::Show:
		case QEvent::Polish:
		case QEvent::StyleChange:
		case QEvent::FontChange:
		case QEvent::LayoutRequest:
		case QEvent::Resize:
		case QEvent::Move:
			QTimer::singleShot(0, this, [this]() { Fit(); });
			break;
		default:
			break;
		}
		return false;
	}

private:
	void Fit()
	{
		QLayout *l = w->layout();
		if (!l)
			return;
		const int h = l->sizeHint().height();
		if (h > 0 && (w->minimumHeight() != h || w->maximumHeight() != h))
			w->setFixedHeight(h);
		// The main window keeps the dock's old height in its own layout until told otherwise, which let
		// the dock hang over the status bar. Hand it the real height whenever they differ.
		auto *dock = qobject_cast<QDockWidget *>(w->parentWidget());
		auto *mw = dock ? qobject_cast<QMainWindow *>(dock->parentWidget()) : nullptr;
		if (!mw || !dock->isVisible() || dock->isFloating())
			return;
		const int want = dock->minimumSizeHint().height();
		if (want <= 0)
			return;
		// How far the dock hangs past the bottom of the dock area (the top of the status bar). A saved
		// layout can keep the dock above it taller than now fits, which pushes this one down.
		QStatusBar *sb = mw->statusBar();
		const int floor = sb && sb->isVisible() ? sb->geometry().top() : mw->height();
		const int overflow = dock->geometry().bottom() + 1 - floor;
		QDockWidget *above = nullptr;
		if (overflow > 0)
			for (QDockWidget *d : mw->findChildren<QDockWidget *>())
				if (d != dock && d->isVisible() && !d->isFloating() &&
				    mw->dockWidgetArea(d) == mw->dockWidgetArea(dock) && d->geometry().bottom() < dock->geometry().top() &&
				    d->x() < dock->geometry().right() && d->geometry().right() > dock->x() &&
				    (!above || d->height() > above->height()))
					above = d;
		if (dock->height() == want && !above) {
			tries = 0;
			return;
		}
		if (++tries > 3) // never fight the layout forever
			return;
		if (above)
			mw->resizeDocks({above, dock}, {(std::max)(above->minimumSizeHint().height(), above->height() - overflow), want},
					Qt::Vertical);
		else
			mw->resizeDocks({dock}, {want}, Qt::Vertical);
	}

	int tries = 0;

	QWidget *w;
};

namespace {

/* Dock title bar with an accent icon, bold title and an optional "+" */
QWidget *MakeDockTitle(QDockWidget *dock, const char *icon, QAction *plus)
{
	auto *bar = new QWidget(dock);
	bar->setObjectName(QStringLiteral("coalDockTitleBar"));
	auto *layout = new QHBoxLayout(bar);
	layout->setContentsMargins(12, 8, 8, 8);
	layout->setSpacing(8);

	auto *iconLabel = new QLabel(bar);
	iconLabel->setPixmap(QIcon(QString(":/res/images/coal/%1.svg").arg(icon)).pixmap(18, 18));
	layout->addWidget(iconLabel);

	auto *title = new QLabel(dock->windowTitle(), bar);
	title->setObjectName(QStringLiteral("coalDockTitle"));
	QObject::connect(dock, &QDockWidget::windowTitleChanged, title, &QLabel::setText);
	layout->addWidget(title);
	layout->addStretch(1);

	if (plus) {
		auto *add = new QToolButton(bar);
		add->setObjectName(QStringLiteral("coalDockAdd"));
		add->setIcon(QIcon(QStringLiteral(":/res/images/coal/plus.svg")));
		add->setIconSize(QSize(16, 16));
		add->setToolTip(plus->text());
		add->setCursor(Qt::PointingHandCursor);
		QObject::connect(add, &QToolButton::clicked, plus, &QAction::trigger);
		layout->addWidget(add);
	}
	dock->setTitleBarWidget(bar);
	return bar;
}

/* Paints orange corner brackets around the preview, like a camera viewfinder */
class CoalBracketFrame : public QObject {
public:
	using QObject::QObject;

protected:
	bool eventFilter(QObject *obj, QEvent *event) override
	{
		if (event->type() == QEvent::Paint) {
			auto *w = static_cast<QWidget *>(obj);
			QPainter p(w);
			const QRect r = w->rect().adjusted(1, 1, -2, -2);
			p.setPen(QPen(QColor(0x3A, 0x32, 0x2D), 1));
			p.drawRect(r);
			const int len = 34, t = 3;
			const QColor accent(0xFF, 0x7A, 0x2E);
			auto bracket = [&](int x, int y, int dx, int dy) {
				p.fillRect(QRect(dx > 0 ? x : x - len, dy > 0 ? y : y - t + 1, len, t), accent);
				p.fillRect(QRect(dx > 0 ? x : x - t + 1, dy > 0 ? y : y - len, t, len), accent);
			};
			bracket(r.left(), r.top(), 1, 1);
			bracket(r.right() + 1, r.top(), -1, 1);
			bracket(r.left(), r.bottom() + 1, 1, -1);
			bracket(r.right() + 1, r.bottom() + 1, -1, -1);
			return false;
		}
		return QObject::eventFilter(obj, event);
	}
};

QWidget *MakeSpacer(Qt::Orientation orientation)
{
	auto *spacer = new QWidget();
	if (orientation == Qt::Vertical)
		spacer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
	else
		spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	return spacer;
}

/* ---- Chat panel ----------------------------------------------------------
 * Shows a platform's live chat (Twitch, Kick or YouTube) inside the Chat dock.
 * No login needed to read chat; the user can sign in inside the panel to
 * type. Settings are saved in the user config under [Coal].
 * ------------------------------------------------------------------------- */

/* The chat panel lives in OBSBasic_CoalChat.cpp. */


/* Coal: a grab bar along the bottom of the preview. Hover it for the up/down arrow, drag it to make the
   preview smaller and Scenes / Sources / Audio Mixer taller. The canvas never changes size: the preview
   just scales to fit. */
class CoalPreviewGrip : public QWidget {
public:
	CoalPreviewGrip(QMainWindow *main, QList<QDockWidget *> docks, QWidget *parent)
		: QWidget(parent),
		  main(main),
		  docks(docks)
	{
		setObjectName(QStringLiteral("coalPreviewGrip"));
		setFixedHeight(10);
		setCursor(Qt::SizeVerCursor);
		setAttribute(Qt::WA_Hover);
		setToolTip(QStringLiteral("Drag to resize the preview"));
		frameTimer.setSingleShot(true);
		frameTimer.setTimerType(Qt::PreciseTimer);
		frameTimer.setInterval(16); // about one screen refresh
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
		const QRect pill(width() / 2 - 22, cy - 2, 44, 4);
		p.fillRect(pill, hot ? QColor(0xF2, 0x60, 0x0F) : QColor(0x4A, 0x3B, 0x30));
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		if (e->button() != Qt::LeftButton || docks.isEmpty() || docks.first()->isFloating() ||
		    !docks.first()->isVisible())
			return;
		dragging = true;
		startY = e->globalPosition().y();
		startH = docks.first()->height();
		targetH = appliedH = startH;
		update();
	}

	/* A gaming mouse reports up to 1000 moves a second, and every re-layout also resizes the live preview.
	   So moves only record where the bar should go, and the layout catches up once per frame. */
	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (!dragging)
			return;
		targetH = std::clamp(int(startH - (e->globalPosition().y() - startY)), 80,
				     std::max(120, main->height() - 260));
		if (!frameTimer.isActive())
			frameTimer.start();
	}

	void mouseReleaseEvent(QMouseEvent *) override
	{
		if (dragging) {
			frameTimer.stop();
			Apply(); // land exactly where the mouse let go
		}
		dragging = false;
		update();
	}

	void Apply()
	{
		if (targetH <= 0 || targetH == appliedH)
			return;
		appliedH = targetH;
		QList<int> sizes;
		for (int i = 0; i < docks.size(); ++i)
			sizes << targetH;
		main->resizeDocks(docks, sizes, Qt::Vertical);
	}

private:
	QMainWindow *main;
	QList<QDockWidget *> docks;
	bool dragging = false;
	qreal startY = 0;
	int startH = 0;
	int targetH = 0;
	int appliedH = 0;
	QTimer frameTimer;
};
} // namespace

void OBSBasic::CoalShowComingSoon(const QString &feature)
{
	OBSMessageBox::information(this, feature,
				   feature + QStringLiteral(" is coming in a future Coal update."));
}

void CoalHubEmit(const QString &event, const QJsonObject &data);

// Coal: Heat activity feed (OBSBasic_CoalHeat.cpp)
QWidget *CoalSetupHeat(QMainWindow *main, QVBoxLayout *central, QWidget *preview, QWidget *previewGrip, QList<QDockWidget *> docks,
		       QMenu *menu);

class SceneTree;
void CoalSetupSceneCards(OBSBasic *main, SceneTree *tree); // OBSBasic_CoalDeck.cpp

void OBSBasic::CoalSetupLayout()
{
	/* Coal's fonts (same as CoalStudio.gg): CoalDisplay = Teko SemiBold, CoalBody = Rajdhani */
	for (const char *f : {"fonts/CoalDisplay.ttf", "fonts/CoalBody-Regular.ttf", "fonts/CoalBody-Bold.ttf"}) {
		std::string path;
		if (GetDataFilePath(f, path))
			QFontDatabase::addApplicationFont(QString::fromStdString(path));
	}
	/* Right-hand dock area owns both right corners so Chat runs full height */
	setCorner(Qt::TopLeftCorner, Qt::LeftDockWidgetArea);
	setCorner(Qt::BottomLeftCorner, Qt::BottomDockWidgetArea);
	setCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);
	setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

	/* ---- Left navigation bar ---------------------------------------- */
	coalNavBar = new QToolBar(this);
	coalNavBar->setObjectName(QStringLiteral("coalNav"));
	coalNavBar->setWindowTitle(QStringLiteral("Navigation"));
	coalNavBar->setOrientation(Qt::Vertical);
	coalNavBar->setMovable(false);
	coalNavBar->setFloatable(false);
	coalNavBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	coalNavBar->setIconSize(QSize(22, 22));
	addToolBar(Qt::LeftToolBarArea, coalNavBar);

	auto *navGroup = new QActionGroup(coalNavBar);
	navGroup->setExclusive(true);

	// Nav rows are push buttons (left-aligned icon + label) driven by actions
	auto navButton = [this](QAction *action, bool checkable) {
		auto *button = new QPushButton(action->icon(), action->text(), coalNavBar);
		button->setObjectName(QStringLiteral("coalNavButton"));
		button->setCheckable(checkable);
		button->setIconSize(QSize(22, 22));
		button->setCursor(Qt::PointingHandCursor);
		button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		connect(button, &QPushButton::clicked, action, &QAction::trigger);
		if (checkable)
			connect(action, &QAction::toggled, button, &QPushButton::setChecked);
		coalNavBar->addWidget(button);
		return button;
	};
	auto addNav = [&](const char *icon, const QString &text) {
		auto *action = new QAction(QIcon(QString(":/res/images/coal/%1.svg").arg(icon)), text, coalNavBar);
		action->setCheckable(true);
		navGroup->addAction(action);
		navButton(action, true);
		return action;
	};

	// Each tab switches the page inside Coal's window (no extra windows).
	auto addPage = [&](const char *icon, const char *label, const char *page) {
		QAction *action = addNav(icon, QString::fromUtf8(label));
		const QString name = QString::fromUtf8(page);
		action->setObjectName(QStringLiteral("coalNav_") + name);
		connect(action, &QAction::triggered, this, [this, name]() { CoalShowPage(name); });
		return action;
	};
	// Dashboard first: it's what Coal opens on. The Editor sits right under it.
	QAction *dash = addPage("dashboard", "Dashboard", "dashboard");
	dash->setChecked(true);
	// Coal Hub (the Dashboard, the stream recap...) runs from the start, even if no Hub page is open.
	QTimer::singleShot(0, this, [this]() { CoalStartEngine([](const QString &) {}); });
	QTimer::singleShot(400, this, [this]() { CoalShowPage(QStringLiteral("dashboard")); });
	QAction *editor = addNav("editor", QStringLiteral("Editor"));
	editor->setObjectName(QStringLiteral("coalNav_editor"));
	connect(editor, &QAction::triggered, this, [this]() { CoalShowPage(QStringLiteral("editor")); });
	addPage("clips", "Clips", "clips");
	addPage("overlays", "Overlays", "overlays");
	addPage("alerts", "Alerts", "alerts");
	addPage("apps", "App Store", "apps");

	coalNavBar->addWidget(MakeSpacer(Qt::Vertical));
	auto *settings =
		new QAction(QIcon(QStringLiteral(":/res/images/coal/settings.svg")), QStringLiteral("Settings"), coalNavBar);
	connect(settings, &QAction::triggered, this, &OBSBasic::on_action_Settings_triggered);
	navButton(settings, false);

	/* ---- Clip It / Record / Go Live (shown under Chat) ---------------- */
	coalClipButton = new QPushButton(QStringLiteral("Clip It"), this);
	coalClipButton->setObjectName(QStringLiteral("coalClipButton"));
	coalClipButton->setCursor(Qt::PointingHandCursor);
	coalClipButton->setToolTip(QStringLiteral("Save the last moments as a clip. Set a hotkey in Settings > Hotkeys > Clip It."));
	connect(coalClipButton, &QPushButton::clicked, this, &OBSBasic::CoalClipIt);

	connect(this, &OBSBasic::ReplayBufStarted, this, &OBSBasic::CoalUpdateClipButton);
	connect(this, &OBSBasic::ReplayBufStopped, this, &OBSBasic::CoalUpdateClipButton);

	coalRecordButton = new QPushButton(QStringLiteral("Record"), this);
	coalRecordButton->setObjectName(QStringLiteral("coalRecordButton"));
	coalRecordButton->setCursor(Qt::PointingHandCursor);
	connect(coalRecordButton, &QPushButton::clicked, this, &OBSBasic::RecordActionTriggered);

	coalGoLiveButton = new QPushButton(QStringLiteral("Go Live"), this);
	coalGoLiveButton->setObjectName(QStringLiteral("coalGoLiveButton"));
	coalGoLiveButton->setCursor(Qt::PointingHandCursor);
	connect(coalGoLiveButton, &QPushButton::clicked, this, &OBSBasic::CoalGoLiveClicked);
	CoalSetupGoLive();

	coalClipButton->setIcon(QIcon(QStringLiteral(":/res/images/coal/clip-it.svg")));
	coalRecordButton->setIcon(QIcon(QStringLiteral(":/res/images/coal/record.svg")));
	coalGoLiveButton->setIcon(QIcon(QStringLiteral(":/res/images/coal/go-live.svg")));
	for (QPushButton *b : {coalClipButton.data(), coalRecordButton.data(), coalGoLiveButton.data()}) {
		b->setIconSize(QSize(20, 20));
		b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	}

	auto setLive = [this](bool live) {
		if (!coalGoLiveButton)
			return;
		coalGoLiveButton->setText(live ? QStringLiteral("End Stream") : QStringLiteral("Go Live"));
		coalGoLiveButton->setProperty("live", live);
		coalGoLiveButton->style()->unpolish(coalGoLiveButton);
		coalGoLiveButton->style()->polish(coalGoLiveButton);
	};
	connect(this, &OBSBasic::StreamingStarted, this, [setLive]() { setLive(true); });
	connect(this, &OBSBasic::StreamingStopped, this, [setLive]() { setLive(false); });

	auto setRecording = [this](bool recording) {
		if (coalRecordButton)
			coalRecordButton->setText(recording ? QStringLiteral("Stop Recording")
							    : QStringLiteral("Record"));
	};
	connect(this, &OBSBasic::RecordingStarted, this, [setRecording]() { setRecording(true); });
	connect(this, &OBSBasic::RecordingStopped, this, [setRecording]() { setRecording(false); });

	/* ---- Chat dock ---------------------------------------------------- */
	coalChatDock = new OBSDock(this);
	coalChatDock->setObjectName(QStringLiteral("coalChatDock"));
	coalChatDock->setWindowTitle(QStringLiteral("Chat"));
	coalChatDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable |
				  QDockWidget::DockWidgetFloatable);
	#ifdef BROWSER_AVAILABLE
	coalChatDock->setAttribute(Qt::WA_NativeWindow);
#endif
	coalChatDock->setWidget(CoalMakeChatPanel(coalChatDock));
	addDockWidget(Qt::RightDockWidgetArea, coalChatDock);
	ui->menuDocks->addAction(coalChatDock->toggleViewAction());

	coalActionsDock = new OBSDock(this);
	coalActionsDock->setObjectName(QStringLiteral("coalActionsDock"));
	coalActionsDock->setWindowTitle(QStringLiteral("Go Live"));
	coalActionsDock->setFeatures(QDockWidget::NoDockWidgetFeatures);
	coalActionsDock->setTitleBarWidget(new QWidget(coalActionsDock));
	auto *actions = new QWidget(coalActionsDock);
	actions->setObjectName(QStringLiteral("coalActions"));
	auto *grid = new QGridLayout(actions);
	grid->setContentsMargins(10, 10, 10, 10);
	grid->setHorizontalSpacing(8);
	grid->setVerticalSpacing(8);
	CoalSetupBackstage(grid);
	grid->addWidget(coalClipButton, 0, 1);
	grid->addWidget(coalRecordButton, 0, 2);
	grid->addWidget(coalGoLiveButton, 1, 0, 1, 3);
	// The buttons stay together at their natural height; the chat above gets all the extra room.
	actions->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	coalActionsDock->setWidget(actions);
	// Height is measured again once the Molten theme has styled the buttons (they grow), so the dock
	// never ends up shorter than its buttons and spills over the status bar.
	new CoalFitHeight(actions);
	coalActionsDock->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	addDockWidget(Qt::RightDockWidgetArea, coalActionsDock);
	splitDockWidget(coalChatDock, coalActionsDock, Qt::Vertical);
	CoalSetupAssistantDock(); // Coaly, the AI Assistant: its own window (F1, the AI Assistant menu or the mascot)
	CoalSetupVertical();      // View > Vertical (9:16): the second canvas for TikTok, Shorts and Reels

	/* ---- Bottom row: Scenes | Sources | Audio Mixer ------------------- */
	addDockWidget(Qt::BottomDockWidgetArea, ui->scenesDock);
	splitDockWidget(ui->scenesDock, ui->sourcesDock, Qt::Horizontal);
	splitDockWidget(ui->sourcesDock, ui->mixerDock, Qt::Horizontal);
	addDockWidget(Qt::BottomDockWidgetArea, ui->transitionsDock);
	addDockWidget(Qt::BottomDockWidgetArea, controlsDock);

	/* ---- Dock title bars with icons ---------------------------------- */
	ui->sourcesDock->setWindowTitle(QStringLiteral("Layers")); // Coal control deck names
	ui->mixerDock->setWindowTitle(QStringLiteral("Mixer"));
	MakeDockTitle(ui->scenesDock, "scenes", ui->actionAddScene);
	QWidget *sourcesTitle = MakeDockTitle(ui->sourcesDock, "sources", ui->actionAddSource);
	QWidget *mixerTitle = MakeDockTitle(ui->mixerDock, "mixer", nullptr);
	// A gear on each header instead of Properties / Filters buttons.
	auto addGear = [](QWidget *title, const QString &tip, int index) {
		auto *gear = new QToolButton(title);
		gear->setObjectName(QStringLiteral("coalDockAdd"));
		gear->setIcon(QIcon(QStringLiteral(":/res/images/coal/gear.svg")));
		gear->setIconSize(QSize(16, 16));
		gear->setToolTip(tip);
		gear->setCursor(Qt::PointingHandCursor);
		if (auto *hl = qobject_cast<QHBoxLayout *>(title->layout()))
			hl->insertWidget(index < 0 ? hl->count() : index, gear);
		return gear;
	};
	QToolButton *sourcesGear = addGear(sourcesTitle, QStringLiteral("Source settings"),
					   qobject_cast<QHBoxLayout *>(sourcesTitle->layout())->count() - 1);
	connect(sourcesGear, &QToolButton::clicked, this, [this, sourcesGear]() { CoalSourcesGearMenu(sourcesGear); });
	QToolButton *mixerGear = addGear(mixerTitle, QStringLiteral("Advanced audio settings"), -1);
	connect(mixerGear, &QToolButton::clicked, this, [this]() { CoalShowAdvancedAudio(0); });
	ui->contextContainer->setVisible(false);
	MakeDockTitle(coalChatDock, "chat-accent", nullptr);

	/* ---- Preview: viewfinder brackets -------------------------------- */
	if (QLayout *pl = ui->previewContainer->layout())
		pl->setContentsMargins(5, 5, 5, 5);
	ui->previewContainer->installEventFilter(new CoalBracketFrame(ui->previewContainer));
	// Scenes as cards with live thumbnails (after OBS applies its own scene list settings)
	QTimer::singleShot(0, this, [this]() { CoalSetupSceneCards(this, ui->scenes); });
	// Grab bar right under the preview: drag it to resize the preview against the bottom row.
	if (auto *centralLayout = qobject_cast<QVBoxLayout *>(ui->centralwidget->layout())) {
		auto *grip = new CoalPreviewGrip(this, {ui->scenesDock, ui->sourcesDock, ui->mixerDock}, ui->centralwidget);
		centralLayout->insertWidget(centralLayout->indexOf(ui->canvasEditor) + 1, grip);
		// Coal: Heat, the activity feed, between the preview and the bottom row (a grab bar on each side)
		CoalSetupHeat(this, centralLayout, ui->canvasEditor, grip, {ui->scenesDock, ui->sourcesDock, ui->mixerDock}, ui->menuDocks);
	}

	/* ---- Logo + wordmark in the menu bar ----------------------------- */
	auto *brand = new QWidget(menuBar());
	brand->setObjectName(QStringLiteral("coalBrand"));
	auto *brandLayout = new QHBoxLayout(brand);
	brandLayout->setContentsMargins(12, 0, 18, 0);
	brandLayout->setSpacing(10);
	auto *logo = new QLabel(brand);
	const qreal dpr = devicePixelRatioF();
	QPixmap brandPix(QStringLiteral(":/res/images/coal/brand.png"));
	brandPix = brandPix.scaledToHeight(qRound(44 * dpr), Qt::SmoothTransformation);
	brandPix.setDevicePixelRatio(dpr);
	logo->setPixmap(brandPix);
	brandLayout->addWidget(logo);
	menuBar()->setCornerWidget(brand, Qt::TopLeftCorner);

	/* ---- CoalStudio.gg account button (top right) --------------------------- */
	auto *acctBtn = new QToolButton(menuBar());
	acctBtn->setObjectName(QStringLiteral("coalAccountButton"));
	acctBtn->setPopupMode(QToolButton::InstantPopup);
	acctBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
	acctBtn->setCursor(Qt::PointingHandCursor);
	auto *acctMenu = new QMenu(acctBtn);
	acctBtn->setMenu(acctMenu);
	menuBar()->setCornerWidget(acctBtn, Qt::TopRightCorner);
	CoalSetupTitleBar(); // Windows: the menu bar row is the title bar (logo, menus, account, window buttons)
	auto openSite = [](const QString &path) {
		QDesktopServices::openUrl(QUrl(CoalAccount::Get()->apiBase() + path));
	};
	auto rebuildAccount = [this, acctBtn, acctMenu, openSite]() {
		CoalAccount *a = CoalAccount::Get();
		acctMenu->clear();
		if (!a->signedIn()) {
			acctBtn->setText(QStringLiteral("Log in"));
			acctBtn->setFixedWidth(acctBtn->fontMetrics().horizontalAdvance(acctBtn->text()) + 48);
		menuBar()->adjustSize();
			acctMenu->addAction(QStringLiteral("Log in with browser…"), this, [this]() { CoalRequireSignIn(); });
			return;
		}
		const QString name = a->displayName().isEmpty() ? QStringLiteral("My account") : a->displayName();
		acctBtn->setText(a->isPro() ? QString("%1   %2").arg(name, a->planLabel()) : name);
		acctBtn->setProperty("coalPro", a->isPro());
		acctBtn->style()->unpolish(acctBtn);
		acctBtn->style()->polish(acctBtn);
		acctBtn->setFixedWidth(acctBtn->fontMetrics().horizontalAdvance(acctBtn->text()) + 48);
		menuBar()->adjustSize();

		// Which connected platform Go Live streams to (keys come from CoalStudio.gg).
		QMenu *to = acctMenu->addMenu(QStringLiteral("Stream to"));
		// Tick the platform Go Live really uses: the chosen one if it has a key, else main, else first with a key.
		QString chosen;
		const auto all = a->streamTargets();
		for (const auto &t : all)
			if (chosen.isEmpty() && !t.key.isEmpty() && t.platform == a->chosenPlatform())
				chosen = t.platform;
		for (const auto &t : all)
			if (chosen.isEmpty() && !t.key.isEmpty() && t.isMain)
				chosen = t.platform;
		for (const auto &t : all)
			if (chosen.isEmpty() && !t.key.isEmpty())
				chosen = t.platform;
		for (const CoalStreamTarget &t : all) {
			QString label = QString("%1 · %2").arg(t.platform.left(1).toUpper() + t.platform.mid(1), t.label);
			if (t.isMain)
				label += QStringLiteral("  (main)");
			if (t.key.isEmpty())
				label += t.error == "reconnect" ? QStringLiteral(" · reconnect on CoalStudio.gg") : QStringLiteral(" · no key");
			QAction *act = to->addAction(label);
			act->setCheckable(true);
			act->setChecked(t.platform == chosen);
			act->setEnabled(!t.key.isEmpty() && !StreamingActive());
			const QString platform = t.platform;
			connect(act, &QAction::triggered, this, [platform]() { CoalAccount::Get()->setChosenPlatform(platform); });
		}
		// Multistream from this PC: tick extra platforms to go live on at the same time.
		QMenu *also = acctMenu->addMenu(QStringLiteral("Also stream to"));
		// Inferno: Coal Cloud uploads once and copies to every ticked platform.
		QAction *cloudAct = also->addAction(a->cloudAvailable() ? QStringLiteral("Use Coal Cloud: upload once, we copy it (Inferno)")
									: QStringLiteral("Coal Cloud: upload once (Inferno plan)"));
		cloudAct->setCheckable(true);
		cloudAct->setChecked(a->useCloud());
		cloudAct->setEnabled(a->cloudAvailable() && !StreamingActive());
		connect(cloudAct, &QAction::toggled, this, [](bool on) { CoalAccount::Get()->setUseCloud(on); });
		also->addSeparator();
		const QStringList alsoList = a->alsoStreamTo();
		int extras = 0;
		for (const CoalStreamTarget &t : all) {
			if (t.key.isEmpty() || t.platform == chosen)
				continue;
			QAction *act = also->addAction(QString("%1 · %2").arg(t.platform.left(1).toUpper() + t.platform.mid(1), t.label));
			act->setCheckable(true);
			act->setChecked(alsoList.contains(t.platform));
			act->setEnabled(!StreamingActive());
			const QString platform = t.platform;
			connect(act, &QAction::toggled, this, [platform](bool on) {
				QStringList l = CoalAccount::Get()->alsoStreamTo();
				l.removeAll(platform);
				if (on)
					l << platform;
				CoalAccount::Get()->setAlsoStreamTo(l);
			});
			extras++;
		}
		if (!extras)
			also->addAction(QStringLiteral("Connect another platform on CoalStudio.gg first"))->setEnabled(false);
		also->addSeparator();
		also->addAction(a->useCloud() ? QStringLiteral("Coal Cloud sends these for you: one upload from your PC.")
					      : QStringLiteral("Your PC uploads each extra stream, so you need the upload speed for all of them."))
			->setEnabled(false);

		to->addSeparator();
		to->addAction(QStringLiteral("Connect more on CoalStudio.gg…"), this, [openSite]() { openSite("/account"); });

		acctMenu->addSeparator();
		acctMenu->addAction(QStringLiteral("Dashboard"), this, [openSite]() { openSite("/dashboard"); });
		acctMenu->addAction(QStringLiteral("Marketplace"), this, [openSite]() { openSite("/dashboard/marketplace"); });
		acctMenu->addAction(QStringLiteral("My Account"), this, [openSite]() { openSite("/account"); });
		if (!a->isPro())
			acctMenu->addAction(QStringLiteral("Upgrade to Ember or Inferno"), this, [openSite]() { openSite("/pro"); });
		acctMenu->addAction(QStringLiteral("Support"), this, [openSite]() { openSite("/dashboard/support"); });
		acctMenu->addAction(QStringLiteral("Stream quality…"), this, [this]() { CoalShowQualityPresets(); });
		acctMenu->addAction(QStringLiteral("Check for updates"), this, [this]() { CoalCheckForUpdate(true); });
		acctMenu->addSeparator();
		// Signing out brings back the sign-in screen (CoalRequireSignIn, on signedOut).
		acctMenu->addAction(QStringLiteral("Log out"), this, []() { CoalAccount::Get()->Logout(); });
	};
	rebuildAccount();
	connect(CoalAccount::Get(), &CoalAccount::accountChanged, this, rebuildAccount);
	connect(this, &OBSBasic::StreamingStarted, this, rebuildAccount);
	connect(this, &OBSBasic::StreamingStopped, this, rebuildAccount);

	// Coal needs an account: until you're signed in, the window shows the sign-in screen and nothing
	// else. It comes back whenever you're signed out (Log out, or the sign-in was revoked on CoalStudio.gg).
	// Quitting the sign-in closes Coal.
	if (!CoalAccount::Get()->signedIn())
		CoalShowSignInGate(true); // right away, so the editor never shows before sign-in
	connect(CoalAccount::Get(), &CoalAccount::signedOut, this, [this]() { QTimer::singleShot(0, this, [this]() { CoalRequireSignIn(); }); });
	QTimer::singleShot(400, this, [this]() {
		CoalEnsureCoreDocks();
		CoalSetupStarterBanner();
		CoalRequireSignIn();
	});

	/* ---- "AI Assistant" in the menu bar, right after Help: opens Coaly ---- */
	{
		QAction *ai = menuBar()->addAction(QStringLiteral("AI Assistant"));
		ai->setObjectName(QStringLiteral("coalAiAssistantAction"));
		ai->setShortcut(QKeySequence(QStringLiteral("F1")));
		ai->setToolTip(QStringLiteral("Ask Coaly: setup help, fixes, overlays and apps (F1)"));
		connect(ai, &QAction::triggered, this, [this]() { CoalShowAssistant(); });
	}

	/* ---- Tools menu: stream quality presets ---------------------------- */
	{
		QAction *quality = new QAction(QStringLiteral("Stream quality presets…"), this);
		connect(quality, &QAction::triggered, this, [this]() { CoalShowQualityPresets(); });
		ui->menuTools->insertAction(ui->menuTools->actions().value(0), quality);
		QAction *tracks = new QAction(QStringLiteral("Audio tracks (recording && VOD)…"), this);
		connect(tracks, &QAction::triggered, this, [this]() { CoalShowAdvancedAudio(1); });
		ui->menuTools->insertAction(ui->menuTools->actions().value(1), tracks);
		CoalSetupAudioTracks();
		QAction *goLiveWin = new QAction(QStringLiteral("Show the Go Live window (title, category)"), this);
		goLiveWin->setCheckable(true);
		goLiveWin->setChecked(config_get_bool(App()->GetUserConfig(), "CoalGoLive", "ShowWindow"));
		connect(goLiveWin, &QAction::toggled, this, [](bool on) {
			config_set_bool(App()->GetUserConfig(), "CoalGoLive", "ShowWindow", on);
		});
		connect(ui->menuTools, &QMenu::aboutToShow, goLiveWin, [goLiveWin]() {
			goLiveWin->setChecked(config_get_bool(App()->GetUserConfig(), "CoalGoLive", "ShowWindow"));
		});
		ui->menuTools->insertAction(ui->menuTools->actions().value(2), goLiveWin);
	}

	/* ---- Edit menu: auto-fit new captures ----------------------------- */
	{
		QAction *autoFit = new QAction(QStringLiteral("Scale new captures to fit the canvas"), this);
		autoFit->setCheckable(true);
		autoFit->setChecked(config_get_bool(App()->GetUserConfig(), "CoalEditor", "AutoFit"));
		connect(autoFit, &QAction::toggled, this, [](bool on) {
			config_set_bool(App()->GetUserConfig(), "CoalEditor", "AutoFit", on);
		});
		ui->menuBasic_MainMenu_Edit->insertAction(ui->menuBasic_MainMenu_Edit->actions().value(0), autoFit);
		ui->menuBasic_MainMenu_Edit->insertSeparator(ui->menuBasic_MainMenu_Edit->actions().value(1));
	}

	/* ---- Status bar accent ------------------------------------------- */
	auto *slashes = new QLabel(QStringLiteral("///"), statusBar());
	slashes->setObjectName(QStringLiteral("coalSlashes"));
	statusBar()->addWidget(slashes);

	CoalApplyDefaultDocks();
}

/* Starter banner: shown above the preview while every scene is empty, so a new streamer's
   first move is obvious. One click builds the four starter scenes; the other buttons import
   an OBS/Streamlabs setup or open the theme library. Dismissing it is remembered. */
void OBSBasic::CoalSetupStarterBanner()
{
	if (coalStarterBanner)
		return;
	auto *banner = new QFrame(ui->previewContainer);
	banner->setObjectName(QStringLiteral("coalStarterBanner"));
	auto *row = new QHBoxLayout(banner);
	row->setContentsMargins(18, 12, 12, 12);
	row->setSpacing(12);
	auto *mascot = new CoalMascot(banner);
	mascot->setFixedSize(70, 70);
	mascot->setBust(true);
	mascot->setToolTip(QStringLiteral("Hi, I'm Coal. Click me for setup help."));
	mascot->setCursor(Qt::PointingHandCursor);
	connect(mascot, &CoalMascot::clicked, this, [this]() { CoalShowAssistant(); });
	row->addWidget(mascot);
	auto *text = new QLabel(QStringLiteral("<b>New here? Set up your stream in one click.</b><br>"
					       "Coal builds Starting Soon, Live (game, webcam and alerts), Be Right Back "
					       "and Ending scenes. Change anything afterwards."),
				banner);
	text->setWordWrap(true);
	text->setObjectName(QStringLiteral("coalStarterText"));
	row->addWidget(text, 1);
	auto *go = new QPushButton(QStringLiteral("Set up my scenes"), banner);
	go->setObjectName(QStringLiteral("coalInstallButton"));
	go->setMinimumHeight(40);
	go->setCursor(Qt::PointingHandCursor);
	auto *look = new QPushButton(QStringLiteral("Pick a look"), banner);
	auto *import = new QPushButton(QStringLiteral("Import from OBS / Streamlabs"), banner);
	auto *askBtn = new QPushButton(QStringLiteral("Ask Coaly"), banner);
	askBtn->setToolTip(QStringLiteral("Chat with Coal: setup help and questions"));
	connect(askBtn, &QPushButton::clicked, this, [this]() { CoalShowAssistant(); });
	auto *close = new QPushButton(QStringLiteral("Hide"), banner);
	close->setToolTip(QStringLiteral("Hide this"));
	for (QPushButton *b : {look, import, askBtn, close}) {
		b->setMinimumHeight(40);
		b->setCursor(Qt::PointingHandCursor);
	}
	row->addWidget(go);
	row->addWidget(look);
	row->addWidget(import);
	row->addWidget(askBtn);
	row->addWidget(close);
	ui->previewTextLayout->insertWidget(1, banner);
	coalStarterBanner = banner;

	auto anyItems = [this]() {
		for (int i = 0; i < ui->scenes->count(); i++) {
			bool has = false;
			obs_scene_enum_items(
				GetOBSRef<OBSScene>(ui->scenes->item(i)),
				[](obs_scene_t *, obs_sceneitem_t *, void *p) {
					*static_cast<bool *>(p) = true;
					return false;
				},
				&has);
			if (has)
				return true;
		}
		return false;
	};
	auto update = [this, banner, anyItems]() {
		const bool dismissed = config_get_bool(App()->GetUserConfig(), "CoalEditor", "StarterDismissed");
		banner->setVisible(!dismissed && !anyItems());
	};
	auto *timer = new QTimer(banner);
	timer->setInterval(1500);
	connect(timer, &QTimer::timeout, banner, update);
	timer->start();
	update();

	connect(go, &QPushButton::clicked, this, [this, go, update, mascot]() {
		go->setEnabled(false);
		go->setText(QStringLiteral("Building…"));
		mascot->setMood(CoalMascot::Mood::Thinking);
		QPointer<QPushButton> goRef(go);
		QPointer<CoalMascot> mascotRef(mascot);
		CoalQuickSetup([this, goRef, mascotRef, update](const QString &result) {
			if (mascotRef)
				mascotRef->flash(CoalMascot::Mood::Happy);
			if (goRef) {
				goRef->setEnabled(true);
				goRef->setText(QStringLiteral("Set up my scenes"));
				update();
			}
			ShowStatusBarMessage(result);
		});
	});
	connect(look, &QPushButton::clicked, this, [this]() { CoalShowOverlayLibrary(); });
	connect(import, &QPushButton::clicked, this, [this]() { CoalImportSetups(); });
	connect(close, &QPushButton::clicked, this, [banner]() {
		config_set_bool(App()->GetUserConfig(), "CoalEditor", "StarterDismissed", true);
		banner->hide();
	});
}

/* Scale to canvas: a newly added screen, window, game or media capture fills the canvas
   (keeping its shape) instead of showing at its own size. It uses bounds, so if the captured
   thing changes size later it still fits. Items already placed (themes, pasted, moved) are left alone. */
void OBSBasic::CoalFitNewItem(obs_sceneitem_t *item)
{
	if (!item || !config_get_bool(App()->GetUserConfig(), "CoalEditor", "AutoFit"))
		return;
	static const char *fitTypes[] = {"monitor_capture", "window_capture",   "game_capture",
					 "screen_capture",  "xshm_input",       "xcomposite_input",
					 "pipewire-screen-capture-source", "pipewire-window-capture-source",
					 "ffmpeg_source",   "vlc_source"};
	const char *id = obs_source_get_unversioned_id(obs_sceneitem_get_source(item));
	bool fit = false;
	for (const char *t : fitTypes)
		fit = fit || strcmp(id, t) == 0;
	if (!fit)
		return;

	obs_transform_info info;
	obs_sceneitem_get_info2(item, &info);
	const bool untouched = info.bounds_type == OBS_BOUNDS_NONE && info.pos.x == 0.0f && info.pos.y == 0.0f &&
			       info.scale.x == 1.0f && info.scale.y == 1.0f && info.rot == 0.0f;
	if (!untouched)
		return;

	obs_video_info ovi;
	if (!obs_get_video_info(&ovi))
		return;
	vec2_set(&info.pos, 0.0f, 0.0f);
	info.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	info.bounds_type = OBS_BOUNDS_SCALE_INNER;
	info.bounds_alignment = OBS_ALIGN_CENTER;
	vec2_set(&info.bounds, float(ovi.base_width), float(ovi.base_height));
	obs_sceneitem_set_info2(item, &info);
}

/* Scenes, Sources and the mixer are the editor's bottom row. If a saved layout left any of them
   hidden or squeezed to nothing (e.g. saved before the window had its real size), lay them out
   again now that the window is up. */
void OBSBasic::CoalEnsureCoreDocks()
{
	bool broken = false;
	for (QDockWidget *d : {ui->scenesDock, ui->sourcesDock, ui->mixerDock}) {
		if (!d->isVisible() || (!d->isFloating() && (d->height() < 40 || d->width() < 80))) // Coal: you can drag the row small
			broken = true;
	}
	if (broken) {
		blog(LOG_INFO, "[Coal] Scenes/Sources/Mixer were hidden or collapsed; restoring the default layout");
		CoalApplyDefaultDocks();
	}
}

void OBSBasic::CoalApplyDefaultDocks()
{
	ui->scenesDock->setVisible(true);
	ui->sourcesDock->setVisible(true);
	ui->mixerDock->setVisible(true);
	if (coalChatDock)
		coalChatDock->setVisible(true);
	if (coalActionsDock)
		coalActionsDock->setVisible(true);

	/* Go Live / Record live in the footer, so OBS's Controls and
	 * Transitions docks start hidden (Docks menu brings them back). */
	ui->transitionsDock->setVisible(false);
	controlsDock->setVisible(false);
	if (statsDock) {
		statsDock->setVisible(false);
		statsDock->setFloating(true);
	}

	const int cx = width();
	const int bottomHeight = height() * 28 / 100;
	const QList<QDockWidget *> bottom{ui->scenesDock, ui->sourcesDock, ui->mixerDock};
	resizeDocks(bottom, {bottomHeight, bottomHeight, bottomHeight}, Qt::Vertical);
	resizeDocks(bottom, {cx * 22 / 100, cx * 26 / 100, cx * 30 / 100}, Qt::Horizontal);

	if (coalChatDock)
		resizeDocks({coalChatDock.data()}, {std::max(300, cx * 22 / 100)}, Qt::Horizontal);
	if (coalChatDock && coalActionsDock)
		resizeDocks({coalChatDock.data(), coalActionsDock.data()}, {height() / 2, 1}, Qt::Vertical); // buttons keep their fixed height; chat fills the rest
}

/* ---- Clip It ---------------------------------------------------------------
 * Saves the replay buffer (the last RecRBTime seconds, 60 by default in Coal)
 * as a clip. If the buffer isn't running yet, the first press starts it.
 * ------------------------------------------------------------------------- */

void OBSBasic::CoalUpdateClipButton()
{
	if (!coalClipButton)
		return;
	const bool armed = outputHandler && outputHandler->ReplayBufferActive();
	coalClipButton->setProperty("armed", armed);
	coalClipButton->setText(QStringLiteral("Clip It"));
	coalClipButton->style()->unpolish(coalClipButton);
	coalClipButton->style()->polish(coalClipButton);
}

void OBSBasic::CoalClipIt()
{
	if (!outputHandler || !outputHandler->replayBuffer) {
		OBSMessageBox::information(this, QStringLiteral("Clip It"),
					   QStringLiteral("Clip It uses the replay buffer. Turn it on in "
							  "Settings > Output > Replay Buffer, then try again."));
		return;
	}

	if (!outputHandler->ReplayBufferActive()) {
		StartReplayBuffer();
		ShowStatusBarMessage(QStringLiteral("Clip It is ready. Press it again right after something great happens."));
		return;
	}

	ReplayBufferSave();
	CoalAccount::Get()->NoteClipSaved();
	CoalHubEmit(QStringLiteral("CoalClip"), {}); // the stream recap marks it
	ShowStatusBarMessage(QStringLiteral("Clip saved"));

	if (coalClipButton) {
		coalClipButton->setText(QStringLiteral("Clipped!"));
		QPointer<QPushButton> button = coalClipButton;
		QTimer::singleShot(1500, this, [button]() {
			if (button)
				button->setText(QStringLiteral("Clip It"));
		});
	}
}

/* ---- First-launch landing page ------------------------------------------------------------------
   Coal needs an account: until you're signed in, the window shows this page and nothing else (the title
   bar still moves, minimizes and closes the window). Downloading Coal needs no account; using it does.
   Signing in happens right here: pick Twitch, YouTube or Kick, approve in the browser, done. CoalAccount
   saves the sign-in on this PC, so the next time Coal opens it goes straight to the Dashboard. */
namespace {
class SignInGate : public QWidget {
public:
	explicit SignInGate(QMainWindow *main) : QWidget(main), main(main)
	{
		setObjectName(QStringLiteral("coalSignInGate"));
		setAttribute(Qt::WA_StyledBackground);
		setStyleSheet(QStringLiteral(
			"#coalSignInGate { background: #0E0B09; }"
			"#coalSignInGate QLabel { background: transparent; }"
			"#coalGateHead { color: #F4EEE9; font-family: CoalDisplay; font-size: 104px; }"
			"#coalGateLead { color: #C9BEB4; font-family: CoalBody; font-size: 20px; font-weight: 600; }"
			"#coalGateFeat { color: #EDE6DE; font-family: CoalBody; font-size: 17px; font-weight: 700; }"
			"#coalGateCard { background: #16120F; border: 1px solid #2A221D; border-top: 3px solid #F2600F; }"
			"#coalGateTitle { color: #F4EEE9; font-family: CoalDisplay; font-size: 40px; }"
			"#coalGateBody { color: #A89D94; font-family: CoalBody; font-size: 15px; font-weight: 600; }"
			"#coalGateSmall { color: #7A7069; font-family: CoalBody; font-size: 13px; font-weight: 600; }"
			"#coalGateStatus { color: #FFB27A; font-family: CoalBody; font-size: 15px; font-weight: 700; }"
			"#coalGateCode { color: #FFFFFF; background: #0E0B09; border: 1px solid #3A2E26; font-family: CoalDisplay;"
			" font-size: 44px; letter-spacing: 8px; padding: 6px 0; }"
			"#coalSignInGate QPushButton { border: 0; border-radius: 0px; font-family: CoalBody; font-size: 17px;"
			" font-weight: 700; letter-spacing: 1px; min-height: 50px; padding: 0 18px; }"
			"#coalSignInGate QPushButton:disabled { color: #8E847C; }"
			"#coalGateTwitch { background: #9146FF; color: #FFFFFF; } #coalGateTwitch:hover { background: #A262FF; }"
			"#coalGateYouTube { background: #FF0000; color: #FFFFFF; } #coalGateYouTube:hover { background: #FF3030; }"
			"#coalGateKick { background: #53FC18; color: #0B0B0B; } #coalGateKick:hover { background: #73FF45; }"
			"#coalSignInGate QPushButton#coalGateGhost { background: transparent; color: #D9D0C9; border: 1px solid #3A2E26;"
			" min-height: 38px; font-size: 14px; }"
			"#coalSignInGate QPushButton#coalGateGhost:hover { border-color: #F2600F; color: #FFFFFF; }"));

		auto *row = new QHBoxLayout(this);
		row->setContentsMargins(72, 40, 72, 40);
		row->setSpacing(56);

		// Left: what Coal is
		auto *left = new QVBoxLayout();
		left->setSpacing(14);
		left->addStretch(1);
		auto *logo = new QLabel(this);
		const qreal dpr = devicePixelRatioF();
		QPixmap brand(QStringLiteral(":/res/images/coal/brand.png"));
		brand = brand.scaledToHeight(qRound(96 * dpr), Qt::SmoothTransformation);
		brand.setDevicePixelRatio(dpr);
		logo->setPixmap(brand);
		left->addWidget(logo, 0, Qt::AlignLeft);
		auto *head = new QLabel(QStringLiteral("FUEL YOUR<br><span style=\"color:#F2600F\">STREAM.</span>"), this);
		head->setObjectName(QStringLiteral("coalGateHead"));
		head->setTextFormat(Qt::RichText);
		left->addWidget(head);
		auto *lead = new QLabel(QStringLiteral("The streaming app that sets itself up. Pick a theme and you're ready to go live: "
						       "scenes, alerts, captions, chat and AI clips in one place."),
					this);
		lead->setObjectName(QStringLiteral("coalGateLead"));
		lead->setWordWrap(true);
		lead->setMaximumWidth(560);
		left->addWidget(lead);
		left->addSpacing(6);
		for (const char *f : {"Themes set up your scenes, alerts and mic in one click",
				      "AI clips of your best moments, ready for TikTok and Shorts",
				      "Twitch, YouTube and Kick from one Go Live button",
				      "Coaly, the AI helper who fixes things for you"}) {
			auto *l = new QLabel(QStringLiteral("<span style=\"color:#F2600F\">&#9632;</span>&nbsp;&nbsp;%1").arg(QString::fromUtf8(f)), this);
			l->setObjectName(QStringLiteral("coalGateFeat"));
			l->setTextFormat(Qt::RichText);
			left->addWidget(l);
		}
		left->addStretch(2);
		row->addLayout(left, 1);

		// Right: sign in
		auto *cardCol = new QVBoxLayout();
		cardCol->addStretch(1);
		mascot = new CoalMascot(this);
		mascot->setFixedSize(150, 176);
		mascot->setMood(CoalMascot::Mood::Idle);
		cardCol->addWidget(mascot, 0, Qt::AlignHCenter);
		auto *card = new QWidget(this);
		card->setObjectName(QStringLiteral("coalGateCard"));
		card->setAttribute(Qt::WA_StyledBackground);
		card->setFixedWidth(460);
		auto *c = new QVBoxLayout(card);
		c->setContentsMargins(34, 28, 34, 28);
		c->setSpacing(12);
		auto *title = new QLabel(QStringLiteral("SIGN IN TO START"), card);
		title->setObjectName(QStringLiteral("coalGateTitle"));
		c->addWidget(title);
		body = new QLabel(QStringLiteral("Use the account you stream with. Your browser opens; if you're already signed in there, "
						 "it's one click."),
				  card);
		body->setObjectName(QStringLiteral("coalGateBody"));
		body->setWordWrap(true);
		c->addWidget(body);
		c->addSpacing(4);
		struct B {
			const char *id, *label, *via;
		};
		for (const B &b : {B{"coalGateTwitch", "LOG IN WITH TWITCH", "twitch"}, B{"coalGateYouTube", "LOG IN WITH YOUTUBE", "youtube"},
				   B{"coalGateKick", "LOG IN WITH KICK", "kick"}}) {
			auto *btn = new QPushButton(QString::fromUtf8(b.label), card);
			btn->setObjectName(QString::fromUtf8(b.id));
			btn->setCursor(Qt::PointingHandCursor);
			const QString via = QString::fromUtf8(b.via);
			connect(btn, &QPushButton::clicked, this, [this, via]() { Start(via); });
			c->addWidget(btn);
			logins << btn;
		}
		code = new QLabel(card);
		code->setObjectName(QStringLiteral("coalGateCode"));
		code->setAlignment(Qt::AlignCenter);
		code->setTextInteractionFlags(Qt::TextSelectableByMouse);
		code->hide();
		c->addWidget(code);
		status = new QLabel(card);
		status->setObjectName(QStringLiteral("coalGateStatus"));
		status->setWordWrap(true);
		status->hide();
		c->addWidget(status);
		auto *waitRow = new QHBoxLayout();
		waitRow->setSpacing(10);
		reopen = new QPushButton(QStringLiteral("OPEN BROWSER AGAIN"), card);
		cancel = new QPushButton(QStringLiteral("CANCEL"), card);
		for (QPushButton *b : {reopen, cancel}) {
			b->setObjectName(QStringLiteral("coalGateGhost"));
			b->setCursor(Qt::PointingHandCursor);
			b->hide();
			waitRow->addWidget(b, b == reopen ? 1 : 0);
		}
		c->addLayout(waitRow);
		connect(reopen, &QPushButton::clicked, this, [this]() {
			if (!lastUrl.isEmpty())
				QDesktopServices::openUrl(QUrl(lastUrl));
		});
		connect(cancel, &QPushButton::clicked, this, [this]() {
			CoalAccount::Get()->CancelDeviceLogin();
			Waiting(false);
			status->hide();
		});
		auto *small = new QLabel(QStringLiteral("New to Coal? Signing in makes your free account. Coal remembers you on this PC, "
						     "so next time it opens straight to your Dashboard."),
					 card);
		small->setObjectName(QStringLiteral("coalGateSmall"));
		small->setWordWrap(true);
		c->addSpacing(6);
		c->addWidget(small);
		cardCol->addWidget(card, 0, Qt::AlignHCenter);
		cardCol->addStretch(1);
		row->addLayout(cardCol, 0);

		CoalAccount *a = CoalAccount::Get();
		connect(a, &CoalAccount::deviceCodeReady, this, [this](const QString &uc, const QString &url) {
			if (!isVisible())
				return;
			lastUrl = url;
			code->setText(uc);
			code->show();
			Waiting(true);
			Status(QStringLiteral("Approve it in your browser. The code there should match this one. Waiting…"));
			mascot->setMood(CoalMascot::Mood::Listening);
		});
		connect(a, &CoalAccount::loginFinished, this, [this](bool ok, const QString &err) {
			if (!isVisible())
				return;
			if (ok) {
				Status(QStringLiteral("You're in! Opening your Dashboard…"));
				mascot->flash(CoalMascot::Mood::Happy, 1200);
				QTimer::singleShot(900, this->main, [m = this->main]() { static_cast<OBSBasic *>(m)->CoalRequireSignIn(); });
				return;
			}
			Waiting(false);
			Status(err.isEmpty() ? QStringLiteral("That didn't work. Try again.") : err);
			mascot->flash(CoalMascot::Mood::Oops, 1500);
		});

		main->installEventFilter(this);
		Place();
	}

	void Place()
	{
		const int top = main->menuBar() && main->menuBar()->isVisible() ? main->menuBar()->geometry().bottom() + 1 : 0;
		setGeometry(0, top, main->width(), main->height() - top);
		raise();
	}

protected:
	bool eventFilter(QObject *, QEvent *e) override
	{
		if (isVisible() && (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest || e->type() == QEvent::ChildAdded))
			QTimer::singleShot(0, this, [this]() { Place(); });
		return false;
	}

	void paintEvent(QPaintEvent *e) override
	{
		QWidget::paintEvent(e);
		QPainter p(this);
		// an ember glow behind the headline, and a thin orange line along the top
		QRadialGradient g(QPointF(width() * 0.28, height() * 0.42), std::max(width(), height()) * 0.55);
		g.setColorAt(0, QColor(0xFF, 0x6A, 0x1A, 46));
		g.setColorAt(1, QColor(0xFF, 0x6A, 0x1A, 0));
		p.fillRect(rect(), g);
		p.fillRect(QRect(0, 0, width(), 2), QColor("#F2600F"));
	}

	void showEvent(QShowEvent *) override
	{
		Waiting(false);
		status->hide();
		code->hide();
		mascot->setMood(CoalMascot::Mood::Idle);
	}

private:
	void Start(const QString &via)
	{
		for (QPushButton *b : logins)
			b->setEnabled(false);
		Status(QStringLiteral("Opening your browser…"));
		mascot->setMood(CoalMascot::Mood::Thinking);
		CoalAccount::Get()->StartDeviceLogin(via);
	}
	void Waiting(bool on)
	{
		for (QPushButton *b : logins) {
			b->setVisible(!on);
			b->setEnabled(true);
		}
		reopen->setVisible(on);
		cancel->setVisible(on);
		if (!on)
			code->hide();
	}
	void Status(const QString &t)
	{
		status->setText(t);
		status->show();
	}

	QMainWindow *main;
	QList<QPushButton *> logins;
	QLabel *body, *code, *status;
	QPushButton *reopen, *cancel;
	CoalMascot *mascot;
	QString lastUrl;
};
} // namespace

void OBSBasic::CoalShowSignInGate(bool on)
{
	if (on && !coalSignInGate)
		coalSignInGate = new SignInGate(this);
	if (coalSignInGate) {
		coalSignInGate->setVisible(on);
		if (on)
			static_cast<SignInGate *>(coalSignInGate.data())->Place();
	}
	// The menus (File, Edit, Docks...) wait for sign-in too; the account button and window buttons stay.
	for (QAction *a : menuBar()->actions())
		a->setEnabled(!on);
}

void OBSBasic::CoalRequireSignIn()
{
	if (CoalAccount::Get()->signedIn()) {
		// Already signed in (remembered on this PC, or just now on the landing page): carry on.
		if (coalSignInGate && coalSignInGate->isVisible()) {
			CoalShowSignInGate(false);
			CoalAccount::Get()->EnsureSignedIn(this); // refresh the account, library and alerts
			CoalAfterLogin();
			CoalShowPage(QStringLiteral("dashboard"));
		} else if (!coalSignedInOnce) {
			CoalAccount::Get()->EnsureSignedIn(this);
			CoalAfterLogin();
		}
		coalSignedInOnce = true;
		return;
	}
	// Not signed in: the landing page stays up until you sign in on it (no pop-up, nothing to quit).
	CoalShowSignInGate(true);
}
