/******************************************************************************
    Coal: CoalStudio.gg account in the desktop app.

    - "Log in with browser": device-code flow. The app shows a code and opens
      CoalStudio.gg/link; if the browser is already signed in to CoalStudio.gg it's one click.
    - After login it reads /api/me: name, plan (free/pro), feature limits and the
      stream targets (server + key) of every connected platform, and points the
      stream output at the chosen one.
    - Library sync: polls /api/library/stamp; anything added on the CoalStudio.gg
      Marketplace is downloaded, checked and unpacked next to the built-in themes
      so the normal theme installer can use it (My Themes -> Set theme).
    - Tip alerts: while live, polls /api/tips/new and fires the theme's alert.
    - Stream reports: posts start/end of each stream for the Dashboard/Analytics.
******************************************************************************/
#pragma once

#define COAL_VERSION "0.6.0"

/* Where Coal logs in when COAL_API_BASE isn't set: the live site.
   "Run Coal (localhost).bat" overrides it with COAL_API_BASE=http://localhost:8787 for local testing. */
#ifndef COAL_DEFAULT_API_BASE
#define COAL_DEFAULT_API_BASE "https://coalstudio.gg"
#endif

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QJsonObject>
#include <functional>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;
class QWidget;

struct CoalStreamTarget {
	int id = 0;
	QString platform, label, service, server, key, error;
	bool isMain = false;
};

struct CoalLibraryItem {
	QString slug, name, creator, tier, source;
	int version = 0;
	bool entitled = false, isPrivate = false, downloaded = false;
	QString localId; // folder name under the user overlays dir ("lib-<slug>")
};

class CoalAccount : public QObject {
	Q_OBJECT

public:
	static CoalAccount *Get();

	QString apiBase() const;
	bool signedIn() const { return !token.isEmpty(); }
	QString displayName() const { return me["user"].toObject()["display_name"].toString(); }
	QString plan() const { return currentPlan; }
	// Tiers: spark (free), ember, inferno. isPro() = any paid tier.
	bool isPro() const { return currentPlan != QLatin1String("spark"); }
	QString planLabel() const
	{
		return currentPlan == "inferno" ? QStringLiteral("INFERNO")
		       : currentPlan == "ember" ? QStringLiteral("EMBER")
						: QStringLiteral("SPARK");
	}
	// Membership from CoalStudio.gg: status (trialing/active/past_due/canceled or empty), tier, interval,
	// period_end, trial_end (unix seconds), cancel_at_period_end, billing (checkout switched on).
	QJsonObject membership() const { return me["membership"].toObject(); }
	// -1 means unlimited for numeric limits
	int featureInt(const char *name, int fallback = 0) const;
	bool featureBool(const char *name) const;
	QVector<CoalStreamTarget> streamTargets() const { return targets; }
	QVector<CoalLibraryItem> library() const { return libraryItems; }
	QString chosenPlatform() const;
	void setChosenPlatform(const QString &platform);
	// The platform Go Live really uses: chosen (if it has a key) > main > first with a key.
	QString effectivePlatform() const;
	// Extra platforms to go live on at the same time (multistream from this PC).
	QStringList alsoStreamTo() const;
	void setAlsoStreamTo(const QStringList &platforms);
	QString bearerToken() const { return token; }
	// Coal Cloud multistream (Inferno): one upload to Coal's relay, which copies to every ticked platform.
	bool cloudAvailable() const { return !relayServer.isEmpty() && !relayKey.isEmpty(); }
	bool useCloud() const;
	/* Twitch test stream: really streams, but Twitch keeps it private (no viewers, no go-live
	   notification). Uses Twitch's bandwidth-test mode (?bandwidthtest=true on the key). Off again when the stream ends. */
	bool testStream() const { return testMode; }
	void setTestStream(bool on);
	void setUseCloud(bool on);
	void PushRelayTargets();

	// Shows the login dialog if needed. Returns false if the user quit instead of logging in.
	bool EnsureSignedIn(QWidget *parent);
	/* via: "twitch" or "youtube" sends the browser straight to that platform's sign-in. */
	void StartDeviceLogin(const QString &via = QString());
	void CancelDeviceLogin();
	void Logout();
	/* Stops timers and in-flight requests; called when Coal is closing, before OBS shuts down. */
	void Shutdown();
	bool shuttingDown() const { return closing; }
	void Refresh();
	void SyncLibrary(bool force = false);
	void SyncAlerts();
	void ApplyStreamTarget();
	/* GET a JSON path on the Coal server with this account's token; cb runs on the UI thread
	   (with an empty object on error). Nothing runs after Shutdown(). */
	void FetchJson(const QString &path, std::function<void(const QJsonObject &)> cb);
	/* POST JSON to the Coal server; cb gets the HTTP status (0 = no connection) and the reply. */
	void PostJson(const QString &path, const QJsonObject &body, std::function<void(int, const QJsonObject &)> cb);
	/* GET raw bytes (an App Store package, say); cb gets the HTTP status (0 = no connection) and the body. */
	void FetchBytes(const QString &path, std::function<void(int, const QByteArray &)> cb,
			std::function<void(qint64, qint64)> progress = nullptr);
	/* POST raw bytes (an image, say) with the given content type; same callback as PostJson. */
	void PostBytes(const QString &path, const QByteArray &body, const QString &contentType, std::function<void(int, const QJsonObject &)> cb);

	void OnStreamStarted();
	void OnStreamStopped();
	void NoteClipSaved() { clipsThisStream++; }

	static QString LibraryDirFor(const QString &slug);

signals:
	void deviceCodeReady(const QString &userCode, const QString &url);
	void loginFinished(bool ok, const QString &error);
	void accountChanged();
	void libraryChanged();
	void signedOut();

private:
	explicit CoalAccount(QObject *parent = nullptr);
	QNetworkReply *Request(const QString &method, const QString &path, const QByteArray &body = QByteArray(),
			       bool auth = true);
	void PollDeviceToken();
	void ApplyMe(const QJsonObject &obj, bool fromCache);
	void LoadState();
	void SaveToken(const QString &t);
	void DownloadItem(const QJsonObject &item);
	void PollTips();

	QNetworkAccessManager *net = nullptr;
	bool testMode = false;
	QString token;
	QJsonObject me;
	QString currentPlan = QStringLiteral("spark");
	QVector<CoalStreamTarget> targets;
	QVector<CoalLibraryItem> libraryItems;
	QString libraryStamp;
	QString alertsStamp;
	QString relayServer, relayKey;

	QString deviceCode;
	int pollIntervalMs = 3000;
	QDateTime deviceExpires;
	QTimer devicePoll, libraryTimer, meTimer, tipsTimer;
	bool closing = false;

	qint64 streamStartedAt = 0;
	int clipsThisStream = 0;
	QString streamClientId;
	QStringList downloading;
};
