/* Coal Hub bridge.
 *
 * Coal's own features (the Dashboard, the stream recap, and more as they move over) live in Coal Hub,
 * a separate program that is not part of this open-source app. Coal starts it when it opens (Coal
 * Engine, server/engine/engine.mjs, run with Node), shows its pages in the built-in browser, and
 * answers its requests over the program's stdin/stdout:
 *
 *   hub -> Coal   "COAL_HUB {"id":1,"req":"GetSceneList","data":{}}"
 *   Coal -> hub   {"r":1,"ok":true,"code":100,"data":{...}}       the reply
 *                 {"ev":"StreamStateChanged","data":{...}}         an event
 *                 {"token":"...","name":"..."}                     sign-in changed
 *                 {"q":1,"svc":"overlays","method":"quickSetup"}  Coal asks a Hub service (CoalHubAsk)
 *   hub -> Coal   "COAL_HUB_R {"q":1,"ok":true,"data":{...}}"     its answer
 *
 * Requests are obs-websocket's requests, called in-process (no network port is opened), so the
 * Hub can do what any OBS WebSocket tool can. Events are obs-websocket's events, minus the
 * high-volume ones (volume meters, transforms). A few "coal.*" requests and "Coal*" events cover
 * Coal's own app pieces (pages, App Store apps, widgets, chat lines, clips).
 *
 * The secret the Hub's local pages need, and the sign-in token, only travel over this pipe.
 */

#include "OBSBasic.hpp"
#include <utility/CoalAccount.hpp>
#include <utility/CoalApps.hpp>
#include <OBSApp.hpp>

#include <obs-frontend-api.h>
#include <obs-websocket-api.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QHash>
#include <QMap>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#ifdef BROWSER_AVAILABLE
#include <docks/BrowserDock.hpp>
#endif

QJsonObject CoalWidgetManifestFor(obs_source_t *src);
bool CoalSendToSource(obs_source_t *src, const QString &eventQuery);
int CoalSendAlert(const QString &eventQuery);
int CoalSendToAiOverlays(const QString &eventQuery);
bool CoalCaptionsHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply); // OBSBasic_CoalCaptions.cpp
bool CoalHudHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply);      // OBSBasic_CoalHud.cpp
bool CoalHeatHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply);     // OBSBasic_CoalHeat.cpp
void CoalSaveHubHotkeys(); // OBSBasic_CoalHubKit.cpp
void CoalCloseHubWindows(); // OBSBasic_CoalHud.cpp

namespace {

struct EngineState {
	QPointer<QProcess> proc;
	QString url;
	QByteArray out; // stdout not yet split into lines
	QList<std::function<void(const QString &)>> waiting;
	bool quitting = false, eventsOn = false;
	int restarts = 0;
	QObject *listener = nullptr; // owns the chat listener and account connection
	int nextAsk = 1;
	QHash<int, std::function<void(bool, const QJsonObject &, const QString &)>> asks; // waiting for COAL_HUB_R
};
EngineState &Engine()
{
	static EngineState e;
	return e;
}

QString AiClipsFolder()
{
	return QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + QStringLiteral("/Coal AI Clips");
}

QString FindEngine(QString *nodeOut)
{
	const QString app = QCoreApplication::applicationDirPath(); // ...\Coal\bin\64bit
	// 1. bundled next to Coal (installer)  2. the dev website folder next to the source (has ffmpeg/yt-dlp)  3. the source's server folder
	const QStringList roots = {app + "/../../engine", app + "/../../../../Coal Website", app + "/../../../server"};
	for (const QString &r : roots) {
		const QString js = QDir::cleanPath(r + "/engine/engine.mjs");
		if (!QFileInfo::exists(js))
			continue;
		const QString bundled = QDir::cleanPath(r + "/node.exe");
		*nodeOut = QFileInfo::exists(bundled) ? bundled : QStringLiteral("node");
		return js;
	}
	return QString();
}

void Write(const QJsonObject &o)
{
	EngineState &e = Engine();
	if (!e.proc || e.proc->state() != QProcess::Running)
		return;
	e.proc->write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
}

void SendAccount()
{
	CoalAccount *a = CoalAccount::Get();
	Write(QJsonObject{{"token", a->signedIn() ? a->bearerToken() : QString()}, {"name", a->signedIn() ? a->displayName() : QString()}});
}

/* obs-websocket's high-volume events (meters, transforms...) use intents from bit 16 up. */
constexpr uint64_t kNormalEvents = 0xFFFF;

void OnWebsocketEvent(uint64_t intent, const char *type, const char *data, void *)
{
	if (!(intent & kNormalEvents))
		return;
	const QString t = QString::fromUtf8(type);
	const QByteArray d(data ? data : "{}");
	QMetaObject::invokeMethod(qApp, [t, d]() { Write(QJsonObject{{"ev", t}, {"data", QJsonDocument::fromJson(d).object()}}); }, Qt::QueuedConnection);
}

QJsonObject AppJson(const CoalAppInfo &a)
{
	const CoalApps::Local local = CoalApps::Get()->LocalState(a.slug);
	return QJsonObject{{"slug", a.slug},
			   {"name", a.name},
			   {"tagline", a.tagline},
			   {"color", a.color},
			   {"kind", a.kind},
			   {"category", a.category},
			   {"official", a.official},
			   {"tier", a.tier},
			   {"entitled", a.entitled},
			   {"update", a.update},
			   {"installed", a.installed},
			   {"enabled", a.enabled},
			   {"on_this_pc", local == CoalApps::Local::Ready ? "yes" : local == CoalApps::Local::Downloading ? "downloading" : local == CoalApps::Local::Failed ? "download failed" : "no"}};
}

} // namespace

/* For other parts of Coal: tell the Hub something happened (a chat line, a clip...). */
void CoalHubEmit(const QString &event, const QJsonObject &data)
{
	Write(QJsonObject{{"ev", event}, {"data", data}});
}

/* ---- Chat ------------------------------------------------------------------------------------
   Coal Hub reads Twitch/Kick/YouTube chat (its chat logger). Parts of the app that show chat (Coal HUD)
   listen here; the Hub sends each line with coal.chat. The chat panel tells the Hub which channels
   to read, and passes YouTube lines it already relays through CoalStudio.gg. */
namespace {
QMap<QPointer<QObject>, std::function<void(const QJsonObject &)>> &ChatListeners()
{
	static QMap<QPointer<QObject>, std::function<void(const QJsonObject &)>> l;
	return l;
}
QJsonObject &ChatSources()
{
	static QJsonObject s;
	return s;
}
void ChatWanted()
{
	CoalHubEmit(QStringLiteral("CoalChatWanted"), QJsonObject{{"who", "app"}, {"on", !ChatListeners().isEmpty()}});
}
} // namespace

void CoalChatListen(QObject *owner, std::function<void(const QJsonObject &)> cb)
{
	ChatListeners().insert(QPointer<QObject>(owner), std::move(cb));
	QObject::connect(owner, &QObject::destroyed, qApp, []() {
		QTimer::singleShot(0, qApp, []() {
			for (auto it = ChatListeners().begin(); it != ChatListeners().end();)
				it = it.key() ? std::next(it) : ChatListeners().erase(it);
			ChatWanted();
		});
	});
	ChatWanted();
}

void CoalChatUnlisten(QObject *owner)
{
	ChatListeners().remove(QPointer<QObject>(owner));
	ChatWanted();
}

void CoalChatLogSetSources(const QString &twitchLogin, const QString &kickSlug)
{
	ChatSources() = QJsonObject{{"twitch", twitchLogin}, {"kick", kickSlug}};
	CoalHubEmit(QStringLiteral("CoalChatSources"), ChatSources());
}

void CoalChatLogAddYouTube(const QJsonObject &message)
{
	CoalHubEmit(QStringLiteral("CoalYouTubeChat"), message);
}

/* ---- Apps run by Coal Hub ----------------------------------------------------------------------
   An App Store app whose feature lives in the Hub: the App Store switch starts and stops it there,
   and its settings page is the Hub's "app-<slug>" page. */
namespace {
class HubAppModule : public CoalAppModule {
public:
	explicit HubAppModule(const QString &slug) : slug(slug) {}
	void Start(const QJsonObject &s) override { CoalHubEmit(QStringLiteral("CoalAppStart"), QJsonObject{{"slug", slug}, {"settings", s}}); }
	void Stop() override { CoalHubEmit(QStringLiteral("CoalAppStop"), QJsonObject{{"slug", slug}}); }
	void SettingsChanged(const QJsonObject &s) override { CoalHubEmit(QStringLiteral("CoalAppSettings"), QJsonObject{{"slug", slug}, {"settings", s}}); }
	QWidget *CreateSettings(QWidget *parent) override
	{
		auto *w = new QWidget(parent);
		auto *l = new QVBoxLayout(w);
		l->setContentsMargins(0, 0, 0, 0);
		w->setMinimumHeight(720);
		if (auto *main = static_cast<OBSBasic *>(App()->GetMainWindow()))
			main->CoalEmbedHubPage(w, QStringLiteral("app-") + slug);
		return w;
	}

private:
	QString slug;
};
} // namespace

/* An App Store app whose feature runs in Coal Hub (Coal Guard, Coal Captions, Coal HUD). */
void CoalRegisterHubApp(const QString &slug)
{
	CoalApps::Get()->RegisterModule(slug, new HubAppModule(slug));
}

void CoalRegisterGuard()
{
	CoalRegisterHubApp(QStringLiteral("coal-guard"));
}

/* Ask a Hub service something (Quick setup...). done(ok, data, error) runs once, on the UI thread;
   starts Coal Hub first if it isn't running. */
void CoalHubAsk(const QString &svc, const QString &method, const QJsonObject &data, std::function<void(bool, const QJsonObject &, const QString &)> done)
{
	OBSBasic *main = OBSBasic::Get();
	if (!main)
		return done(false, {}, QStringLiteral("Coal is closing"));
	main->CoalEnsureHub([svc, method, data, done](const QString &url) {
		if (url.isEmpty())
			return done(false, {}, QStringLiteral("Coal Hub didn't start"));
		EngineState &e = Engine();
		const int q = e.nextAsk++;
		e.asks.insert(q, done);
		Write(QJsonObject{{"q", q}, {"svc", svc}, {"method", method}, {"data", data}});
		QTimer::singleShot(120000, qApp, [q]() {
			if (auto cb = Engine().asks.take(q))
				cb(false, {}, QStringLiteral("Coal Hub didn't answer"));
		});
	});
}

/* coal.* requests: the parts of Coal the Hub can't reach through obs-websocket. reply(ok, data). */
void OBSBasic::CoalHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply)
{
	if (req == "coal.account") {
		CoalAccount *a = CoalAccount::Get();
		return reply(true, QJsonObject{{"signedIn", a->signedIn()},
					       {"name", a->signedIn() ? a->displayName() : QString()},
					       {"platform", a->effectivePlatform()},
					       {"also", QJsonArray::fromStringList(a->alsoStreamTo())}});
	}
	if (req == "coal.apps") {
		QJsonArray list;
		for (const CoalAppInfo &a : CoalApps::Get()->apps())
			list.append(AppJson(a));
		return reply(true, QJsonObject{{"apps", list}, {"loaded", CoalApps::Get()->loaded()}});
	}
	if (req == "coal.app") {
		const QString act = d["act"].toString();
		if (!QStringList{"enable", "disable", "install", "uninstall", "update"}.contains(act))
			return reply(false, QJsonObject{{"error", "unknown action"}});
		CoalApps::Get()->Act(d["slug"].toString(), act, [reply](bool ok, const QString &err) { reply(true, QJsonObject{{"ok", ok}, {"error", err}}); });
		return;
	}
	if (req == "coal.items") {
		// What's in the live scene, top first, with what only Coal knows: its role and widget buttons
		OBSSourceAutoRelease sceneSrc = obs_frontend_get_current_scene();
		obs_scene_t *sc = sceneSrc ? obs_scene_from_source(sceneSrc) : nullptr;
		QJsonArray items;
		if (sc)
			obs_scene_enum_items(
				sc,
				[](obs_scene_t *, obs_sceneitem_t *it, void *p) {
					obs_source_t *src = obs_sceneitem_get_source(it);
					OBSDataAutoRelease s = obs_source_get_settings(src);
					const QJsonObject manifest = CoalWidgetManifestFor(src);
					QJsonArray cmds;
					for (const QJsonValue &c : manifest["commands"].toArray())
						cmds.append(QJsonObject{{"label", c["label"]}, {"cmd", c["cmd"]}, {"value", c["value"]}});
					static_cast<QJsonArray *>(p)->prepend(QJsonObject{
						{"id", (double)obs_sceneitem_get_id(it)},
						{"name", QString::fromUtf8(obs_source_get_name(src))},
						{"kind", QString::fromUtf8(obs_source_get_unversioned_id(src))},
						{"role", QString::fromUtf8(obs_data_get_string(s, "coal_role"))},
						{"widget", !manifest.isEmpty()},
						{"commands", cmds},
						{"visible", obs_sceneitem_visible(it)}});
					return true;
				},
				&items);
		return reply(true, QJsonObject{{"scene", sceneSrc ? QString::fromUtf8(obs_source_get_name(sceneSrc)) : QString()}, {"items", items}});
	}
	if (req == "coal.sendToSource") {
		OBSSourceAutoRelease src = obs_get_source_by_name(d["name"].toString().toUtf8().constData());
		return reply(src && CoalSendToSource(src, d["query"].toString()), {});
	}
	if (req == "coal.action") {
		const QString n = d["name"].toString(), arg = d["arg"].toString();
		if (n == "page")
			CoalShowPage(arg.isEmpty() ? QStringLiteral("editor") : arg);
		else if (n == "goLive") {
			if (!StreamingActive())
				CoalGoLiveClicked(); // opens the Go Live window; nothing starts until you confirm there
		} else if (n == "clipIt") {
			if (ReplayBufferActive())
				CoalClipIt();
			else
				QMetaObject::invokeMethod(this, "ReplayBufferActionTriggered");
		} else if (n == "record")
			QMetaObject::invokeMethod(this, "RecordActionTriggered");
		else if (n == "testAlert")
			return reply(CoalSendAlert(arg.isEmpty() ? QStringLiteral("type=follow&user=CoalFan") : arg) > 0, {});
		else if (n == "import")
			CoalImportSetups();
		else if (n == "coaly")
			CoalOpenAssistant(arg);
		else
			return reply(false, QJsonObject{{"error", "unknown action"}});
		return reply(true, {});
	}
	if (req == "coal.chat") {
		for (auto it = ChatListeners().begin(); it != ChatListeners().end(); ++it)
			if (it.key())
				it.value()(d);
		return reply(true, {});
	}
	if (req == "coal.chatSources")
		return reply(true, ChatSources());
	if (req == "coal.chatWanted")
		return reply(true, QJsonObject{{"on", !ChatListeners().isEmpty()}});
	if (req == "coal.sendToAiOverlays")
		return reply(CoalSendToAiOverlays(d["query"].toString()) > 0, {});
	if (req == "coal.appState") {
		CoalAppModule *m = CoalApps::Get()->Module(d["slug"].toString());
		return reply(true, QJsonObject{{"running", m && m->running}, {"settings", CoalApps::Get()->Settings(d["slug"].toString())}});
	}
	if (req == "coal.appSettings") {
		CoalApps::Get()->SaveSettings(d["slug"].toString(), d["settings"].toObject());
		return reply(true, {});
	}
	if (req == "coal.pendingAsk") {
		const QJsonObject a = coalPendingAsk;
		coalPendingAsk = QJsonObject();
		return reply(true, a);
	}
	if (CoalHubKit(req, d, reply) || CoalCaptionsHubRequest(req, d, reply) || CoalHudHubRequest(req, d, reply) || CoalImportHubRequest(req, d, reply) ||
	    CoalHeatHubRequest(req, d, reply) || // Coal: Heat activity feed
	    CoalHubTool(req, d, reply))
		return;
	reply(false, QJsonObject{{"error", "unknown request"}});
}

void OBSBasic::CoalHubLine(const QByteArray &line)
{
	const QJsonObject m = QJsonDocument::fromJson(line).object();
	const QJsonValue id = m["id"];
	const QString req = m["req"].toString();
	if (req.isEmpty())
		return;
	auto reply = [id](bool ok, int code, const QJsonObject &data, const QString &error) {
		QJsonObject r{{"r", id}, {"ok", ok}, {"code", code}, {"data", data}};
		if (!error.isEmpty())
			r["error"] = error;
		Write(r);
	};
	const QJsonObject data = m["data"].toObject();
	if (req.startsWith("coal.")) {
		CoalHubRequest(req, data, [reply](bool ok, const QJsonObject &d) { reply(ok, ok ? 100 : 400, d, ok ? QString() : d["error"].toString()); });
		return;
	}
	// Everything else is an obs-websocket request, called in-process.
	OBSDataAutoRelease in = obs_data_create_from_json(QJsonDocument(data).toJson(QJsonDocument::Compact).constData());
	obs_websocket_request_response *res = obs_websocket_call_request(req.toUtf8().constData(), in);
	if (!res)
		return reply(false, 0, {}, QStringLiteral("obs-websocket isn't available"));
	const QJsonObject out = res->response_data ? QJsonDocument::fromJson(res->response_data).object() : QJsonObject();
	const QString comment = res->comment ? QString::fromUtf8(res->comment) : QString();
	reply(res->status_code == 100, (int)res->status_code, out, comment);
	obs_websocket_request_response_free(res);
}

void OBSBasic::CoalStartEngine(std::function<void(const QString &url)> done)
{
	EngineState &e = Engine();
	if (!e.url.isEmpty() && e.proc && e.proc->state() == QProcess::Running) {
		done(e.url);
		return;
	}
	e.waiting.append(std::move(done));
	if (e.proc)
		return; // already starting
	QString node;
	const QString js = FindEngine(&node);
	auto fail = [](const QString &why) {
		blog(LOG_WARNING, "[Coal] Coal Hub didn't start: %s", why.toUtf8().constData());
		EngineState &st = Engine();
		const auto w = st.waiting;
		st.waiting.clear();
		st.url.clear();
		for (auto &cb : w)
			cb(QString());
	};
	if (js.isEmpty()) {
		fail(QStringLiteral("engine.mjs not found"));
		return;
	}
	if (!e.listener) {
		// Once per run: forward chat lines and sign-in changes, and obs-websocket's events.
		e.listener = new QObject(this);
		connect(CoalAccount::Get(), &CoalAccount::accountChanged, e.listener, []() { SendAccount(); });
		connect(CoalAccount::Get(), &CoalAccount::signedOut, e.listener, []() { SendAccount(); });
		connect(CoalApps::Get(), &CoalApps::changed, e.listener, []() { CoalHubEmit(QStringLiteral("CoalApps"), {}); });
		connect(CoalAccount::Get(), &CoalAccount::libraryChanged, e.listener, []() { CoalHubEmit(QStringLiteral("CoalLibrary"), {}); });
		connect(qApp, &QCoreApplication::aboutToQuit, e.listener, []() {
			Engine().quitting = true;
			CoalSaveHubHotkeys();
		});
	}
	if (!e.eventsOn)
		e.eventsOn = obs_websocket_register_event_callback(OnWebsocketEvent, nullptr);

	const QString secret = QString::number(QRandomGenerator::global()->generate64(), 16) +
			       QString::number(QRandomGenerator::global()->generate64(), 16);
	auto *p = new QProcess(this);
	e.proc = p;
	e.out.clear();
	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	CoalAccount *acct = CoalAccount::Get();
	env.insert(QStringLiteral("COAL_RELAY"), acct->apiBase());
	env.insert(QStringLiteral("COAL_TOKEN"), acct->signedIn() ? acct->bearerToken() : QString());
	p->setProcessEnvironment(env);
	p->setWorkingDirectory(QFileInfo(js).absolutePath());
	const char *out = GetCurrentOutputPath();
	QStringList args = {js, "--port", "0", "--secret", secret, "--clips", AiClipsFolder()};
	if (out && *out)
		args << "--recordings" << QString::fromUtf8(out);
	connect(p, &QProcess::readyReadStandardOutput, this, [this, p, secret]() {
		EngineState &st = Engine();
		if (st.proc != p)
			return;
		st.out += p->readAllStandardOutput();
		int i;
		while ((i = st.out.indexOf('\n')) >= 0) {
			const QByteArray line = st.out.left(i).trimmed();
			st.out.remove(0, i + 1);
			if (line.startsWith("COAL_HUB_R ")) {
				const QJsonObject a = QJsonDocument::fromJson(line.mid(11)).object();
				if (auto cb = st.asks.take(a["q"].toInt()))
					cb(a["ok"].toBool(), a["data"].toObject(), a["error"].toString());
				continue;
			}
			if (line.startsWith("COAL_HUB ")) {
				CoalHubLine(line.mid(9));
				continue;
			}
			static const QRegularExpression ready(QStringLiteral("^COAL_ENGINE_READY (\\d+)$"));
			const auto m = ready.match(QString::fromUtf8(line));
			if (!m.hasMatch())
				continue;
			st.url = QStringLiteral("http://127.0.0.1:%1/?s=%2").arg(m.captured(1), secret);
			st.restarts = 0;
			blog(LOG_INFO, "[Coal] Coal Hub is running on port %s", m.captured(1).toUtf8().constData());
			SendAccount();
			const auto w = st.waiting;
			st.waiting.clear();
			for (auto &cb : w)
				cb(st.url);
		}
	});
	connect(p, &QProcess::readyReadStandardError, this, [p]() {
		const QByteArray err = p->readAllStandardError().trimmed();
		if (!err.isEmpty())
			blog(LOG_WARNING, "[Coal] Coal Hub: %s", err.left(600).constData());
	});
	connect(p, &QProcess::errorOccurred, this, [fail](QProcess::ProcessError err) {
		if (err == QProcess::FailedToStart)
			fail(QStringLiteral("Node.js couldn't be started (is it installed?)"));
	});
	connect(p, &QProcess::finished, this, [this, p](int code) {
		blog(LOG_INFO, "[Coal] Coal Hub stopped (%d)", code);
		EngineState &st = Engine();
		const bool wasMine = st.proc == p;
		if (wasMine) {
			st.proc = nullptr;
			st.url.clear();
			const auto asks = st.asks;
			st.asks.clear();
			for (auto &cb : asks)
				cb(false, {}, QStringLiteral("Coal Hub stopped"));
			CoalCloseHubWindows(); // a HUD with nobody updating it would only show stale chat
		}
		p->deleteLater();
		// If it stops by itself (not because Coal is closing), start it again, a few times at most.
		if (wasMine && !st.quitting && st.restarts++ < 5)
			QTimer::singleShot(3000, this, [this]() { CoalStartEngine([](const QString &) {}); });
	});
	connect(qApp, &QCoreApplication::aboutToQuit, p, [p]() {
		// Closing stdin tells the Hub to stop (and any clip job with it).
		p->closeWriteChannel();
		if (!p->waitForFinished(1500))
			p->kill();
	});
	p->start(node, args);
}

/* A Coal Hub page (http://127.0.0.1:<port>/hub/p/<name>) inside Coal's built-in browser. */
void OBSBasic::CoalEmbedHubPage(QWidget *w, const QString &name)
{
	auto *l = qobject_cast<QVBoxLayout *>(w->layout());
#ifdef BROWSER_AVAILABLE
	if (cef) {
		QPointer<QWidget> pageRef(w);
		CoalStartEngine([this, pageRef, name](const QString &url) {
			if (!pageRef)
				return;
			QLayout *pl = pageRef->layout();
			while (QLayoutItem *it = pl->takeAt(0)) {
				if (it->widget())
					it->widget()->deleteLater();
				delete it;
			}
			if (url.isEmpty()) {
				auto *note = new QLabel(QStringLiteral("Coal Hub didn't start, so this page can't open.\nRestart Coal, and if it keeps happening, reinstall Coal."), pageRef);
				note->setAlignment(Qt::AlignCenter);
				note->setStyleSheet(QStringLiteral("color: #9A918A; font-size: 15px;"));
				pl->addWidget(note);
				return;
			}
			const QString page = QString(url).replace(QStringLiteral("/?s="), QStringLiteral("/hub/p/%1?s=").arg(name));
			OBSBasic::InitBrowserPanelSafeBlock();
			QCefWidget *browser = cef->create_widget(pageRef, page.toStdString(), panel_cookies);
			browser->allowAllPopups(true);
			pl->addWidget(browser);
		});
		return;
	}
#endif
	(void)name;
	auto *note = new QLabel(QStringLiteral("This page needs Coal's built-in browser (included in the Windows build)."), w);
	note->setAlignment(Qt::AlignCenter);
	l->addWidget(note);
}
