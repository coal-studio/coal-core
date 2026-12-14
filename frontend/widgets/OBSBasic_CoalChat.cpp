/* Coal chat panel.
 *
 * No typing in channel names: the panel shows chat for the channels on your CoalStudio.gg account.
 *  - One platform (where Go Live sends you): that platform's own chat, full size, with its mod tools
 *    once you sign in inside the panel. Twitch also has a Mod view button (Twitch's moderator page).
 *  - Multistreaming (Also stream to): tabs. "All chats" merges every platform into one list with a
 *    logo on each line (Twitch and Kick read directly, YouTube relayed through CoalStudio.gg), then one tab
 *    per platform with its own chat for replying and moderating.
 */

#include "OBSBasic.hpp"
#include <utility/CoalAccount.hpp>
#include <qt-wrappers.hpp>
#ifdef BROWSER_AVAILABLE
#include <docks/BrowserDock.hpp>
#endif

#include <QDesktopServices>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QPushButton>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QFrame>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QPixmap>
#include <QVBoxLayout>

QString CoalOverlayPageUrl(const QString &fileWithQuery);
void CoalChatLogSetSources(const QString &twitchLogin, const QString &kickSlug);
void CoalChatLogAddYouTube(const QJsonObject &message);

/* The official Twitch, YouTube and Kick logos (res/images/coal/platform-*.png), sharp at any size.
   Null for anything else. Used by chat, Heat, Go Live and Stream Settings. */
QPixmap CoalPlatformLogo(const QString &platform, int size, qreal dpr)
{
	if (platform != "twitch" && platform != "youtube" && platform != "kick")
		return QPixmap();
	QPixmap src(QStringLiteral(":/res/images/coal/platform-%1.png").arg(platform));
	if (src.isNull())
		return QPixmap();
	QPixmap px = src.scaled(int(size * dpr), int(size * dpr), Qt::KeepAspectRatio, Qt::SmoothTransformation);
	px.setDevicePixelRatio(dpr);
	return px;
}

namespace {

struct ChatSource {
	QString platform, login, name, videoId, liveChatId;
	bool isMain = false;
};

QString PlatformTitle(const QString &p)
{
	if (p == "twitch")
		return QStringLiteral("Twitch");
	if (p == "youtube")
		return QStringLiteral("YouTube");
	if (p == "kick")
		return QStringLiteral("Kick");
	return p;
}

QString ChatUrlFor(const ChatSource &s, bool modView)
{
	if (s.platform == "twitch")
		return modView ? QStringLiteral("https://www.twitch.tv/moderator/%1").arg(s.login)
			       : QStringLiteral("https://www.twitch.tv/popout/%1/chat?darkpopout").arg(s.login);
	if (s.platform == "kick")
		return QStringLiteral("https://kick.com/popout/%1/chat").arg(s.login);
	if (s.platform == "youtube" && !s.videoId.isEmpty())
		return QStringLiteral("https://www.youtube.com/live_chat?is_popout=1&dark_theme=1&v=%1").arg(s.videoId);
	return QString();
}

QString SignInUrlFor(const ChatSource &s)
{
	if (s.platform == "twitch")
		return QStringLiteral("https://www.twitch.tv/login");
	if (s.platform == "kick")
		return QStringLiteral("https://kick.com/login");
	if (s.platform == "youtube")
		return QStringLiteral("https://accounts.google.com/ServiceLogin?service=youtube&continue=") +
		       QString::fromUtf8(QUrl::toPercentEncoding(ChatUrlFor(s, false)));
	return QString();
}

/* Small platform marks for the viewer pills (drawn, so they stay sharp at any scale). */
QPixmap PlatformMark(const QString &p, int size)
{
	const QPixmap logo = CoalPlatformLogo(p, size, 2.0);
	if (!logo.isNull())
		return logo;
	const qreal dpr = 2.0;
	QPixmap px(int(size * dpr), int(size * dpr));
	px.setDevicePixelRatio(dpr);
	px.fill(Qt::transparent);
	QPainter g(&px);
	g.setRenderHint(QPainter::Antialiasing);
	const QRectF r(0, 0, size, size);
	if (p == "twitch") {
		// speech bubble with two bars
		QPainterPath b;
		b.moveTo(r.left() + size * .12, r.top() + size * .08);
		b.lineTo(r.right() - size * .1, r.top() + size * .08);
		b.lineTo(r.right() - size * .1, r.top() + size * .62);
		b.lineTo(r.left() + size * .62, r.top() + size * .62);
		b.lineTo(r.left() + size * .38, r.bottom() - size * .06);
		b.lineTo(r.left() + size * .38, r.top() + size * .62);
		b.lineTo(r.left() + size * .12, r.top() + size * .62);
		b.closeSubpath();
		g.setPen(QPen(QColor("#A970FF"), size * .11));
		g.setBrush(Qt::NoBrush);
		g.drawPath(b);
		g.setPen(QPen(QColor("#A970FF"), size * .11, Qt::SolidLine, Qt::RoundCap));
		g.drawLine(QPointF(size * .45, size * .24), QPointF(size * .45, size * .42));
		g.drawLine(QPointF(size * .67, size * .24), QPointF(size * .67, size * .42));
	} else if (p == "youtube") {
		g.setPen(Qt::NoPen);
		g.setBrush(QColor("#FF0033"));
		g.drawRoundedRect(QRectF(0, size * .16, size, size * .68), size * .2, size * .2);
		QPainterPath t;
		t.moveTo(size * .41, size * .33);
		t.lineTo(size * .68, size * .5);
		t.lineTo(size * .41, size * .67);
		t.closeSubpath();
		g.setBrush(Qt::white);
		g.drawPath(t);
	} else if (p == "kick") {
		g.setPen(Qt::NoPen);
		g.setBrush(QColor("#53FC18"));
		g.drawRoundedRect(r, size * .18, size * .18);
		g.setPen(QColor("#0B0B0B"));
		QFont f = g.font();
		f.setBold(true);
		f.setPixelSize(int(size * .72));
		g.setFont(f);
		g.drawText(r, Qt::AlignCenter, QStringLiteral("K"));
	} else {
		// one platform: an orange eye
		g.setPen(QPen(QColor("#FF7A2E"), size * .1));
		g.setBrush(Qt::NoBrush);
		QPainterPath e;
		e.moveTo(size * .04, size * .5);
		e.quadTo(size * .5, size * .02, size * .96, size * .5);
		e.quadTo(size * .5, size * .98, size * .04, size * .5);
		g.drawPath(e);
		g.setBrush(QColor("#FF7A2E"));
		g.setPen(Qt::NoPen);
		g.drawEllipse(QPointF(size * .5, size * .5), size * .17, size * .17);
	}
	return px;
}

QString PlatformAccent(const QString &p)
{
	if (p == "twitch")
		return QStringLiteral("#7C4DDB");
	if (p == "youtube")
		return QStringLiteral("#D9262E");
	if (p == "kick")
		return QStringLiteral("#3FB812");
	return QStringLiteral("#8A4A1E");
}

class CoalChatPanel : public QWidget {
public:
	explicit CoalChatPanel(QWidget *parent) : QWidget(parent), kickNet(new QNetworkAccessManager(this))
	{
		setObjectName(QStringLiteral("coalChatPanel"));
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(0, 0, 0, 0);
		root->setSpacing(0);

		tabs = new QTabBar(this);
		tabs->setObjectName(QStringLiteral("coalChatTabs"));
		tabs->setExpanding(false);
		tabs->setDrawBase(false);
		root->addWidget(tabs);

		auto *header = new QWidget(this);
		header->setObjectName(QStringLiteral("coalChatHeader"));
		auto *hl = new QHBoxLayout(header);
		hl->setContentsMargins(10, 4, 6, 4);
		hl->setSpacing(6);
		headerLabel = new QLabel(header);
		headerLabel->setObjectName(QStringLiteral("coalChatChannelLabel"));
		hl->addWidget(headerLabel, 1);
		modBtn = new QPushButton(QStringLiteral("Mod view"), header);
		modBtn->setCheckable(true);
		modBtn->setToolTip(QStringLiteral("Twitch's moderator view: chat plus mod tools, activity and the mod queue"));
		// Live viewers: one pill per platform you're streaming to.
		pillRow = new QWidget(header);
		pillLayout = new QHBoxLayout(pillRow);
		pillLayout->setContentsMargins(0, 0, 0, 0);
		pillLayout->setSpacing(6);
		hl->addWidget(pillRow);
		auto *sep = new QFrame(header);
		sep->setFrameShape(QFrame::VLine);
		sep->setFixedHeight(22);
		sep->setStyleSheet(QStringLiteral("color:#3A322C;"));
		hl->addSpacing(4);
		hl->addWidget(sep);
		hl->addSpacing(4);
		// No separate Sign in button: typing in chat shows Twitch's own "Log in to chat" prompt.
		signInBtn = new QPushButton(QStringLiteral("Sign in"), header);
		signInBtn->hide();
		reloadBtn = new QPushButton(QStringLiteral("Reload"), header);
		for (QPushButton *b : {modBtn, reloadBtn}) {
			b->setCursor(Qt::PointingHandCursor);
			hl->addWidget(b);
		}
		root->addWidget(header);
		this->header = header;

		pages = new QStackedWidget(this);
		root->addWidget(pages, 1);

		connect(tabs, &QTabBar::currentChanged, this, [this](int i) { ShowTab(i); });
		connect(reloadBtn, &QPushButton::clicked, this, [this]() { LoadCurrent(false); });
		connect(modBtn, &QPushButton::toggled, this, [this](bool) { LoadCurrent(false); });
		connect(signInBtn, &QPushButton::clicked, this, [this]() {
			const int i = tabs->currentIndex();
			if (i < 0 || i >= entries.size() || entries[i].all)
				return;
			signingIn = !signingIn;
			LoadCurrent(signingIn);
		});

		CoalAccount *acct = CoalAccount::Get();
		connect(acct, &CoalAccount::accountChanged, this, [this]() { refreshSoon.start(); });
		refreshSoon.setSingleShot(true);
		refreshSoon.setInterval(400);
		connect(&refreshSoon, &QTimer::timeout, this, [this]() { Refresh(); });
		// While a YouTube live stream hasn't been found yet, look again every 30 seconds.
		retryTimer.setInterval(30000);
		connect(&retryTimer, &QTimer::timeout, this, [this]() { Refresh(); });
		ytTimer.setSingleShot(true);
		connect(&ytTimer, &QTimer::timeout, this, [this]() { PollYouTube(); });

		viewersTimer.setInterval(30000);
		connect(&viewersTimer, &QTimer::timeout, this, [this]() { PollViewers(); });
		viewersTimer.start();
		QTimer::singleShot(3000, this, [this]() { PollViewers(); });

		refreshSoon.start();
	}

	/* Platforms you're streaming to right now (Go Live's choice plus multistream picks). */
	static QStringList LivePlatforms()
	{
		CoalAccount *acct = CoalAccount::Get();
		QStringList want;
		const QString main = acct->effectivePlatform();
		if (!main.isEmpty())
			want << main;
		for (const QString &p : acct->alsoStreamTo())
			if (!want.contains(p))
				want << p;
		return want;
	}

	/* Pills: one platform = orange eye + "128 viewers"; multistream = a pill per platform with its mark. */
	void ShowPills(const QJsonObject &counts, bool live)
	{
		static int logged = 0;
		if (logged++ < 3)
			blog(LOG_INFO, "[Coal] Chat: viewer pills (live=%d)", int(live));
		while (QLayoutItem *it = pillLayout->takeAt(0)) {
			delete it->widget();
			delete it;
		}
		const QStringList plats = LivePlatforms();
		const bool multi = plats.size() > 1;
		for (const QString &p : plats) {
			auto *pill = new QWidget(pillRow);
			pill->setObjectName(QStringLiteral("coalViewerPill"));
			const QString accent = multi ? PlatformAccent(p) : PlatformAccent(QString());
			pill->setStyleSheet(QStringLiteral("#coalViewerPill{border:1px solid %1;border-radius:11px;background:rgba(255,255,255,0.03);}"
							   "#coalViewerPill QLabel{border:0;background:transparent;}")
						    .arg(accent));
			auto *pl = new QHBoxLayout(pill);
			pl->setContentsMargins(8, 2, 10, 2);
			pl->setSpacing(5);
			auto *mark = new QLabel(pill);
			mark->setPixmap(PlatformMark(multi ? p : QString(), 15));
			pl->addWidget(mark);
			auto *num = new QLabel(pill);
			const QJsonValue v = counts.value(p);
			QString text;
			if (!live)
				text = QStringLiteral("<span style='color:#8A817A'>offline</span>");
			else if (v.isNull() || v.isUndefined())
				text = QStringLiteral("<b style='color:#EDE6DE'>–</b>");
			else
				text = QStringLiteral("<b style='color:#EDE6DE'>%1</b>").arg(QLocale().toString(v.toInt()));
			if (live)
				text += QStringLiteral(" <span style='color:#B9AFA6'>viewers</span>");
			num->setText(text);
			pl->addWidget(num);
			pill->setToolTip(live ? QStringLiteral("People watching on %1 right now").arg(PlatformTitle(p))
					      : QStringLiteral("You're not live on %1").arg(PlatformTitle(p)));
			pillLayout->addWidget(pill);
		}
		pillRow->setVisible(!plats.isEmpty());
	}

	void PollViewers()
	{
		const bool live = obs_frontend_streaming_active();
		if (!live) {
			ShowPills(QJsonObject(), false);
			viewersTimer.setInterval(10000);
			return;
		}
		viewersTimer.setInterval(20000);
		QPointer<CoalChatPanel> self(this);
		CoalAccount::Get()->FetchJson("/api/live/viewers", [self](const QJsonObject &o) {
			if (self)
				self->ShowPills(o, obs_frontend_streaming_active());
		});
	}

private:
	struct Entry {
		bool all = false;
		ChatSource src;
		QWidget *page = nullptr;
#ifdef BROWSER_AVAILABLE
		QCefWidget *browser = nullptr;
#endif
	};

	void Refresh()
	{
		CoalAccount::Get()->FetchJson("/api/chat/sources", [this](const QJsonObject &o) {
			QVector<ChatSource> all;
			for (const QJsonValue &v : o["sources"].toArray()) {
				const QJsonObject s = v.toObject();
				ChatSource c;
				c.platform = s["platform"].toString();
				c.login = s["login"].toString();
				c.name = s["display_name"].toString(c.login);
				c.isMain = s["is_main"].toBool();
				const QJsonObject yt = s["youtube"].toObject();
				c.videoId = yt["video_id"].toString();
				c.liveChatId = yt["live_chat_id"].toString();
				if (c.platform == "youtube" || !c.login.isEmpty())
					all << c;
			}
			Build(all);
		});
	}

	/* Which chats to show: the platform Go Live uses, plus "Also stream to" platforms. */
	void Build(const QVector<ChatSource> &all)
	{
		CoalAccount *acct = CoalAccount::Get();
		QStringList want;
		const QString main = acct->effectivePlatform();
		if (!main.isEmpty())
			want << main;
		for (const QString &p : acct->alsoStreamTo())
			if (!want.contains(p))
				want << p;

		QVector<ChatSource> chosen;
		for (const QString &p : want)
			for (const ChatSource &c : all)
				if (c.platform == p) {
					chosen << c;
					break;
				}
		if (chosen.isEmpty()) // nothing live-able yet: show the main account's chat
			for (const ChatSource &c : all)
				if (c.isMain || chosen.isEmpty()) {
					chosen = {c};
					if (c.isMain)
						break;
				}

		// The chat logger (for AI Clips) reads the same chats while you stream or record.
		{
			QString tw, ki;
			for (const ChatSource &c : chosen) {
				if (c.platform == "twitch")
					tw = c.login;
				if (c.platform == "kick")
					ki = c.login;
			}
			CoalChatLogSetSources(tw, ki);
		}

		// Don't reload browsers if nothing changed.
		QString sig;
		for (const ChatSource &c : chosen)
			sig += c.platform + ":" + c.login + ":" + c.videoId + ";";
		bool needRetry = false;
		for (const ChatSource &c : chosen)
			needRetry = needRetry || (c.platform == "youtube" && c.videoId.isEmpty());
		needRetry ? retryTimer.start() : retryTimer.stop();
		if (sig == signature && !entries.isEmpty())
			return;
		signature = sig;

		Clear();
		if (chosen.isEmpty()) {
			ShowEmpty();
			return;
		}
		if (chosen.size() > 1) {
			Entry e;
			e.all = true;
			entries << e;
		}
		for (const ChatSource &c : chosen) {
			Entry e;
			e.src = c;
			entries << e;
		}
		const QSignalBlocker block(tabs);
		for (const Entry &e : entries) {
			QWidget *page = new QWidget(pages);
			auto *l = new QVBoxLayout(page);
			l->setContentsMargins(0, 0, 0, 0);
			pages->addWidget(page);
			const_cast<Entry &>(e).page = page;
			tabs->addTab(e.all ? QStringLiteral("All chats") : PlatformTitle(e.src.platform));
		}
		tabs->setVisible(entries.size() > 1);
		tabs->setCurrentIndex(0);
		ShowTab(0);

		// YouTube lines come from CoalStudio.gg: for the combined chat and for the chat logger.
		for (const Entry &e : entries)
			if (!e.all && e.src.platform == "youtube" && !e.src.liveChatId.isEmpty()) {
				ytChatId = e.src.liveChatId;
				ytPage.clear();
				ytTimer.start(1500);
			}
	}

	void Clear()
	{
		ytTimer.stop();
		ytChatId.clear();
		const QSignalBlocker block(tabs);
		while (tabs->count())
			tabs->removeTab(0);
		while (pages->count()) {
			QWidget *w = pages->widget(0);
			pages->removeWidget(w);
			w->deleteLater();
		}
		entries.clear();
		signingIn = false;
	}

	void ShowEmpty()
	{
		tabs->hide();
		header->hide();
		auto *page = new QWidget(pages);
		auto *l = new QVBoxLayout(page);
		l->setContentsMargins(24, 24, 24, 24);
		l->addStretch(1);
		auto *t = new QLabel(QStringLiteral("Your chat shows up here"), page);
		t->setObjectName(QStringLiteral("coalChatTitle"));
		t->setAlignment(Qt::AlignCenter);
		l->addWidget(t);
		auto *b = new QLabel(QStringLiteral("Connect Twitch, YouTube or Kick on your CoalStudio.gg account and Coal "
						    "opens your channel's chat automatically. Multistream and you get "
						    "every chat in one list."),
				     page);
		b->setObjectName(QStringLiteral("coalChatBody"));
		b->setWordWrap(true);
		b->setAlignment(Qt::AlignCenter);
		l->addWidget(b);
		auto *open = new QPushButton(QStringLiteral("Connect a platform"), page);
		open->setObjectName(QStringLiteral("coalConnectButton"));
		connect(open, &QPushButton::clicked, page,
			[] { QDesktopServices::openUrl(QUrl(CoalAccount::Get()->apiBase() + "/account")); });
		l->addWidget(open, 0, Qt::AlignHCenter);
		l->addStretch(2);
		pages->addWidget(page);
		pages->setCurrentWidget(page);
	}

	void ShowTab(int i)
	{
		if (i < 0 || i >= entries.size())
			return;
		signingIn = false;
		pages->setCurrentWidget(entries[i].page);
		const Entry &e = entries[i];
		header->show();
		modBtn->setVisible(!e.all && e.src.platform == "twitch");
		signInBtn->setText(QStringLiteral("Sign in"));
		headerLabel->setText(e.all ? QStringLiteral("Multi Stream · %1").arg(entries.size() > 1 ? entries[1].src.name : QString())
					   : QStringLiteral("%1 · %2").arg(PlatformTitle(e.src.platform), e.src.name));
		PollViewers();
#ifdef BROWSER_AVAILABLE
		if (!e.browser)
			LoadCurrent(false);
#else
		LoadCurrent(false);
#endif
	}

	/* (Re)loads the current tab: chat, mod view or the platform's sign-in page. */
	void LoadCurrent(bool signIn)
	{
		const int i = tabs->count() ? tabs->currentIndex() : 0;
		if (i < 0 || i >= entries.size())
			return;
		Entry &e = entries[i];
		signInBtn->setText(signIn ? QStringLiteral("Back to chat") : QStringLiteral("Sign in"));

		QString url;
		if (e.all) {
			QUrlQuery q;
			for (const Entry &x : entries) {
				if (x.all)
					continue;
				if (x.src.platform == "twitch")
					q.addQueryItem("twitch", x.src.login);
				if (x.src.platform == "kick") {
					q.addQueryItem("kick", x.src.login);
					if (!kickRoom.isEmpty())
						q.addQueryItem("kickroom", kickRoom);
					else
						LookUpKickRoom(x.src.login);
				}
				if (x.src.platform == "youtube")
					q.addQueryItem("youtube", "1");
			}
			url = CoalOverlayPageUrl("_common/multichat.html?" + q.toString(QUrl::FullyEncoded));
		} else {
			url = signIn ? SignInUrlFor(e.src) : ChatUrlFor(e.src, modBtn->isChecked());
		}

		QLayout *l = e.page->layout();
		if (url.isEmpty()) { // YouTube before you go live
			ClearLayout(l);
			auto *wait = new QLabel(QStringLiteral("Your YouTube chat appears here once you're live.\n"
							       "Coal checks every 30 seconds."),
						e.page);
			wait->setObjectName(QStringLiteral("coalChatBody"));
			wait->setAlignment(Qt::AlignCenter);
			wait->setWordWrap(true);
			l->addWidget(wait);
			return;
		}
#ifdef BROWSER_AVAILABLE
		if (cef) {
			if (e.browser) {
				e.browser->setURL(url.toStdString());
				return;
			}
			ClearLayout(l);
			OBSBasic::InitBrowserPanelSafeBlock();
			e.browser = cef->create_widget(e.page, url.toStdString(), panel_cookies);
			e.browser->allowAllPopups(true); // platform sign-in pages open small windows
			l->addWidget(e.browser);
			return;
		}
#endif
		ClearLayout(l);
		auto *missing = new QLabel(QStringLiteral("Chat needs Coal's built-in browser.\nIt's included in the Windows build."),
					   e.page);
		missing->setObjectName(QStringLiteral("coalChatBody"));
		missing->setAlignment(Qt::AlignCenter);
		l->addWidget(missing);
	}

	static void ClearLayout(QLayout *l)
	{
		while (QLayoutItem *item = l->takeAt(0)) {
			if (item->widget())
				item->widget()->deleteLater();
			delete item;
		}
	}

	/* Kick's chat socket needs the chatroom number. Ask Kick's public API once (no Coal token is sent). */
	void LookUpKickRoom(const QString &slug)
	{
		if (kickLookup || slug.isEmpty())
			return;
		kickLookup = true;
		QNetworkRequest req(QUrl(QStringLiteral("https://kick.com/api/v2/channels/%1").arg(slug)));
		req.setHeader(QNetworkRequest::UserAgentHeader, "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Coal");
		req.setRawHeader("Accept", "application/json");
		QNetworkReply *r = kickNet->get(req);
		connect(r, &QNetworkReply::finished, this, [this, r]() {
			r->deleteLater();
			const qint64 id = QJsonDocument::fromJson(r->readAll()).object()["chatroom"].toObject()["id"].toInteger();
			if (id > 0) {
				kickRoom = QString::number(id);
				for (int i = 0; i < entries.size(); i++)
					if (entries[i].all) {
#ifdef BROWSER_AVAILABLE
						if (entries[i].browser)
							entries[i].browser->deleteLater();
						entries[i].browser = nullptr;
#endif
						if (tabs->currentIndex() == i)
							LoadCurrent(false);
					}
			} else {
				blog(LOG_INFO, "[Coal] Kick chatroom lookup failed (HTTP %d); Kick stays in its own tab",
				     r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt());
			}
		});
	}

	/* YouTube lines for the combined chat, relayed by CoalStudio.gg at the pace YouTube asks for. */
	void PollYouTube()
	{
		if (ytChatId.isEmpty())
			return;
		// With no combined chat on screen, the lines are only for the chat logger: fetch them while live.
		bool showsAll = false;
		for (const Entry &e : entries)
			showsAll = showsAll || e.all;
		if (!showsAll && !obs_frontend_streaming_active()) {
			ytTimer.start(15000);
			return;
		}
		QString path = "/api/chat/youtube/messages?chat=" + QUrl::toPercentEncoding(ytChatId);
		if (!ytPage.isEmpty())
			path += "&page=" + QUrl::toPercentEncoding(ytPage);
		const QString chatId = ytChatId;
		CoalAccount::Get()->FetchJson(path, [this, chatId](const QJsonObject &o) {
			if (chatId != ytChatId)
				return;
			if (o.isEmpty()) { // error or quota: back off
				ytTimer.start(30000);
				return;
			}
			ytPage = o["next"].toString();
			QStringList calls;
			for (const QJsonValue &v : o["messages"].toArray()) {
				QJsonObject m = v.toObject();
				m["platform"] = "youtube";
				CoalChatLogAddYouTube(m);
				calls << "coalChat.add(" + QString::fromUtf8(QJsonDocument(m).toJson(QJsonDocument::Compact)) + ");";
			}
			calls << "coalChat.setState('youtube','YouTube',true);";
			RunInAll(calls.join('\n'));
			ytTimer.start(o["interval_ms"].toInt(5000));
		});
	}

	void RunInAll(const QString &js)
	{
#ifdef BROWSER_AVAILABLE
		for (const Entry &e : entries)
			if (e.all && e.browser)
				e.browser->executeJavaScript(js.toStdString());
#else
		Q_UNUSED(js);
#endif
	}

	QTabBar *tabs = nullptr;
	QWidget *header = nullptr;
	QLabel *headerLabel = nullptr;
	QPushButton *modBtn = nullptr, *signInBtn = nullptr, *reloadBtn = nullptr;
	QWidget *pillRow = nullptr;
	QHBoxLayout *pillLayout = nullptr;
	QTimer viewersTimer;
	QStackedWidget *pages = nullptr;
	QVector<Entry> entries;
	QString signature;
	bool signingIn = false;
	QTimer refreshSoon, retryTimer, ytTimer;
	QString ytChatId, ytPage;
	QNetworkAccessManager *kickNet;
	QString kickRoom;
	bool kickLookup = false;
};

} // namespace

QWidget *CoalMakeChatPanel(QWidget *parent)
{
	return new CoalChatPanel(parent);
}
