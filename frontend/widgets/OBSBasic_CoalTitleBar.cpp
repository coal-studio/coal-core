/* Coal's own title bar (Windows): the menu bar row (logo, menus, account) becomes the window's title bar,
 * taller and in Coal's colors, with minimize / maximize / close at the right.
 *
 * The window keeps its normal Windows frame styles, so snapping, Aero shake, the maximize animation and
 * resizing from the edges all still work: we only tell Windows the whole window is "client area"
 * (WM_NCCALCSIZE) and say which parts of the menu bar row drag the window (WM_NCHITTEST).
 */

#include <algorithm>
#include "OBSBasic.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QHBoxLayout>
#include <QMenuBar>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QWindow>

#ifdef _WIN32
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")
#endif

#ifdef _WIN32
namespace {
const char *kWinButtonStyle = R"(
QToolButton#coalWinButton, QToolButton#coalWinClose {
  background: transparent; border: 0; border-radius: 0; color: #CFC6BE;
  font-family: "Segoe MDL2 Assets"; font-size: 10px; padding: 0; margin: 0;
  min-width: 46px; max-width: 46px; min-height: 52px; max-height: 52px;
}
QToolButton#coalWinButton:hover { background: #2A2420; color: #FFFFFF; }
QToolButton#coalWinButton:pressed { background: #3A302A; }
QToolButton#coalWinClose:hover { background: #E81123; color: #FFFFFF; }
QToolButton#coalWinClose:pressed { background: #B50F1E; }
)";

/* Coal: every other window (Add Source, Properties, Filters, Settings, message boxes, app pop-ups...)
   gets a dark title bar in Coal's colors instead of Windows' white one. Windows 11 uses the exact
   colors; Windows 10 shows its dark title bar. */
class CoalDarkFrames : public QObject {
public:
	using QObject::QObject;

protected:
	bool eventFilter(QObject *o, QEvent *e) override
	{
		if (e->type() != QEvent::Show && e->type() != QEvent::WinIdChange)
			return false;
		auto *w = qobject_cast<QWidget *>(o);
		if (!w || !w->isWindow() || qobject_cast<OBSBasic *>(w))
			return false;
		const Qt::WindowType type = w->windowType();
		if (type == Qt::Popup || type == Qt::ToolTip || type == Qt::SplashScreen ||
		    w->windowFlags().testFlag(Qt::FramelessWindowHint))
			return false;
		const WId id = w->winId();
		if (w->property("coalDarkFrame").toULongLong() == quint64(id))
			return false;
		w->setProperty("coalDarkFrame", quint64(id));
		Apply((HWND)id);
		return false;
	}

public:
	static void Apply(HWND hwnd)
	{
		BOOL dark = TRUE;
		if (FAILED(DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark))))
			DwmSetWindowAttribute(hwnd, 19 /* older Windows 10 builds */, &dark, sizeof(dark));
		COLORREF caption = RGB(0x16, 0x12, 0x0F); // Coal charcoal, same as the main window's bar
		COLORREF text = RGB(0xF4, 0xEE, 0xE9);
		COLORREF border = RGB(0x2A, 0x24, 0x20);
		DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
		DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &text, sizeof(text));
		DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
	}
};
} // namespace
#endif

/* Called once from CoalSetupLayout, after the menu bar has its logo and account button. */
void OBSBasic::CoalSetupTitleBar()
{
#ifdef _WIN32
	QMenuBar *bar = menuBar();
	bar->setMinimumHeight(52);
	QWidget *right = bar->cornerWidget(Qt::TopRightCorner);
	auto *box = new QWidget(bar);
	box->setObjectName(QStringLiteral("coalTitleRight"));
	box->setStyleSheet(QString::fromUtf8(kWinButtonStyle));
	auto *l = new QHBoxLayout(box);
	l->setContentsMargins(0, 0, 0, 0);
	l->setSpacing(0);
	if (right) {
		right->setParent(box);
		l->addWidget(right, 0, Qt::AlignVCenter);
		l->addSpacing(6);
	}
	auto button = [&](const QString &glyph, const QString &tip, bool close) {
		auto *b = new QToolButton(box);
		b->setObjectName(close ? QStringLiteral("coalWinClose") : QStringLiteral("coalWinButton"));
		b->setText(glyph);
		b->setToolTip(tip);
		b->setFocusPolicy(Qt::NoFocus);
		l->addWidget(b);
		return b;
	};
	QToolButton *minB = button(QString(QChar(0xE921)), QStringLiteral("Minimize"), false);
	coalMaxButton = button(QString(QChar(0xE922)), QStringLiteral("Maximize"), false);
	QToolButton *closeB = button(QString(QChar(0xE8BB)), QStringLiteral("Close"), true);
	connect(minB, &QToolButton::clicked, this, [this]() { showMinimized(); });
	connect(coalMaxButton, &QToolButton::clicked, this, [this]() { isMaximized() ? showNormal() : showMaximized(); });
	connect(closeB, &QToolButton::clicked, this, [this]() { close(); });
	bar->setCornerWidget(box, Qt::TopRightCorner);
	coalTitleRight = box;
	coalCustomFrame = true;

	HWND hwnd = (HWND)winId();
	// Dark frame bits (the 1 px edge Windows still draws, and the border on Windows 11).
	BOOL dark = TRUE;
	DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
	COLORREF border = RGB(0x2A, 0x24, 0x20);
	DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
	// Keep the drop shadow.
	MARGINS m{0, 0, 1, 0};
	DwmExtendFrameIntoClientArea(hwnd, &m);
	SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
	QTimer::singleShot(0, this, [hwnd]() {
		SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
	});
	CoalUpdateMaxButton();

	// A window that starts maximized can come up marked "maximized" but at its small size (Windows sized it
	// before our frame change took effect). Once it's on screen, maximize it again if it doesn't fill the screen.
	auto fixMaximized = [this]() {
		if (!isMaximized() || !isVisible())
			return;
		QScreen *scr = screen();
		if (!scr)
			return;
		const QRect avail = scr->availableGeometry();
		const QRect g = geometry();
		if (g.width() >= avail.width() - 16 && g.height() >= avail.height() - 16)
			return;
		blog(LOG_INFO, "[Coal] Window said maximized but was %dx%d; maximizing again", g.width(), g.height());
		setWindowState(windowState() & ~Qt::WindowMaximized);
		showMaximized();
	};
	// Startup can take a while (sign-in, docks), so keep checking for the first few seconds.
	auto *maxCheck = new QTimer(this);
	maxCheck->setInterval(250);
	connect(maxCheck, &QTimer::timeout, this, [maxCheck, fixMaximized, ticks = 0]() mutable {
		fixMaximized();
		if (++ticks >= 32)
			maxCheck->deleteLater();
	});
	maxCheck->start();

	// Every other Coal window gets the dark title bar too (see CoalDarkFrames above).
	static bool darkFramesOn = false;
	if (!darkFramesOn) {
		darkFramesOn = true;
		qApp->installEventFilter(new CoalDarkFrames(qApp));
		for (QWidget *w : QApplication::topLevelWidgets())
			if (w != this && w->isVisible() && !w->windowFlags().testFlag(Qt::FramelessWindowHint))
				CoalDarkFrames::Apply((HWND)w->winId());
	}
#endif
}

void OBSBasic::CoalUpdateMaxButton()
{
	if (!coalMaxButton)
		return;
	coalMaxButton->setText(QString(QChar(isMaximized() ? 0xE923 : 0xE922)));
	coalMaxButton->setToolTip(isMaximized() ? QStringLiteral("Restore") : QStringLiteral("Maximize"));
}

/* WM_NCCALCSIZE / WM_NCHITTEST for the custom title bar. Returns true when handled. */
bool OBSBasic::CoalTitleBarEvent(void *message, qintptr *result)
{
#ifdef _WIN32
	if (!coalCustomFrame)
		return false;
	const MSG &msg = *static_cast<MSG *>(message);
	if (msg.message == WM_NCCALCSIZE && msg.wParam == TRUE) {
		// No caption: the whole window is ours. Maximized windows hang over the screen edge by the frame
		// width, so pull the client area back in.
		if (IsZoomed(msg.hwnd)) {
			// Fit the client area to the monitor's work area (the screen minus the taskbar). Trimming a
			// fixed frame width off each side only works when Windows hangs the window over the screen
			// edge; when it doesn't, that trim pushed the status bar down behind the taskbar.
			auto *p = reinterpret_cast<NCCALCSIZE_PARAMS *>(msg.lParam);
			RECT &r = p->rgrc[0];
			MONITORINFO mi{};
			mi.cbSize = sizeof(mi);
			HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
			if (mon && GetMonitorInfoW(mon, &mi)) {
				r.left = (std::max)(r.left, mi.rcWork.left);
				r.top = (std::max)(r.top, mi.rcWork.top);
				r.right = (std::min)(r.right, mi.rcWork.right);
				r.bottom = (std::min)(r.bottom, mi.rcWork.bottom);
			} else {
				const UINT dpi = GetDpiForWindow(msg.hwnd);
				const int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
				const int fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
				r.left += fx;
				r.top += fy;
				r.right -= fx;
				r.bottom -= fy;
			}
		}
		*result = 0;
		return true;
	}
	if (msg.message == WM_NCHITTEST) {
		RECT wr;
		GetWindowRect(msg.hwnd, &wr);
		const int px = GET_X_LPARAM(msg.lParam), py = GET_Y_LPARAM(msg.lParam);
		const qreal dpr = devicePixelRatioF();
		const int border = qRound(6 * dpr);
		const bool maxed = IsZoomed(msg.hwnd);
		if (!maxed) {
			const bool L = px < wr.left + border, R = px >= wr.right - border, T = py < wr.top + border,
				   B = py >= wr.bottom - border;
			if (T && L) return (*result = HTTOPLEFT), true;
			if (T && R) return (*result = HTTOPRIGHT), true;
			if (B && L) return (*result = HTBOTTOMLEFT), true;
			if (B && R) return (*result = HTBOTTOMRIGHT), true;
			if (L) return (*result = HTLEFT), true;
			if (R) return (*result = HTRIGHT), true;
			if (T) return (*result = HTTOP), true;
			if (B) return (*result = HTBOTTOM), true;
		}
		// Inside the window: is it the empty part of the title bar row?
		POINT cp{px, py};
		ScreenToClient(msg.hwnd, &cp);
		const QPoint local(qRound(cp.x / dpr), qRound(cp.y / dpr));
		QMenuBar *bar = menuBar();
		const QPoint inBar = bar->mapFrom(this, local);
		if (bar->rect().contains(inBar)) {
			QWidget *child = bar->childAt(inBar);
			const bool control = child && (qobject_cast<QAbstractButton *>(child) || qobject_cast<QToolButton *>(child) ||
						       (coalTitleRight && coalTitleRight->isAncestorOf(child) && child != coalTitleRight));
			if (!control && !bar->actionAt(inBar)) {
				*result = HTCAPTION;
				return true;
			}
		}
		*result = HTCLIENT;
		return true;
	}
#else
	UNUSED_PARAMETER(message);
	UNUSED_PARAMETER(result);
#endif
	return false;
}
