/* Coal App Store: the apps a user installed (shared with CoalStudio.gg) and the code that runs them.
 *
 * The list lives on CoalStudio.gg (GET /api/apps). Installing or switching an app on in Coal or on the
 * website changes the same list; Coal checks a cheap stamp every minute (and right after any change
 * made here), so both sides stay in step.
 *
 * Official apps are built into Coal as modules. A module only runs while its app is installed AND
 * switched on: a disabled app costs nothing. Later, third-party apps arrive as packages; the same
 * install list drives them.
 */
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPixmap>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVector>
#include <functional>

class QWidget;
class QNetworkAccessManager;

struct CoalAppInfo {
	QString slug, name, tagline, description, developer, category, version, installedVersion, tier, color, icon, banner, changelog, kind;
	QStringList features, permissions, screenshots;
	QString packageUrl, packageSha;
	qint64 packageSize = 0;
	bool official = false, installed = false, enabled = false, update = false, entitled = true, featured = false;
	QJsonObject settings;
};

/* What an official app does inside Coal. Start() runs when it's installed and on; Stop() when it's
   switched off, uninstalled or Coal closes. Settings are kept on CoalStudio.gg with the install. */
class CoalAppModule {
public:
	virtual ~CoalAppModule() = default;
	virtual void Start(const QJsonObject &settings) = 0;
	virtual void Stop() = 0;
	virtual void SettingsChanged(const QJsonObject &settings) { (void)settings; }
	/* The app's settings, shown on its page in the App Store while it's installed. */
	virtual QWidget *CreateSettings(QWidget *parent) = 0;
	bool running = false;
};

class CoalApps : public QObject {
	Q_OBJECT

public:
	static CoalApps *Get();

	QVector<CoalAppInfo> apps() const { return list; }
	QStringList categories() const { return cats; }
	const CoalAppInfo *find(const QString &slug) const;
	bool loaded() const { return haveList; }

	void Refresh();
	/* install | uninstall | enable | disable | update. cb(ok, message) */
	void Act(const QString &slug, const QString &action, std::function<void(bool, const QString &)> cb = nullptr);
	void SaveSettings(const QString &slug, const QJsonObject &settings);
	QJsonObject Settings(const QString &slug) const;

	void RegisterModule(const QString &slug, CoalAppModule *module);
	CoalAppModule *Module(const QString &slug) const { return modules.value(slug); }
	void StopAll();

	/* The app's package on this PC: downloaded from CoalStudio.gg when it's installed (in Coal or on the
	   website), checked against the catalog's SHA-256, deleted when it's uninstalled. */
	enum class Local { None, Downloading, Ready, Failed };
	Local LocalState(const QString &slug) const;
	int DownloadPercent(const QString &slug) const { return progress.value(slug, 0); }
	QString DownloadError(const QString &slug) const { return errors.value(slug); }
	/* Folder with the package's files (icon, pictures, and later a third-party app's own files). */
	static QString AppDir(const QString &slug);
	void RetryDownload(const QString &slug);

	/* Pictures from CoalStudio.gg (icons, banners, screenshots), cached for the session. */
	void LoadImage(const QString &url, QObject *ctx, std::function<void(const QPixmap &)> done);

signals:
	void changed();

private:
	CoalApps();
	void Apply();
	void PollStamp();
	void Parse(const QJsonObject &o, bool fromCache);
	void SyncPackages();
	void Download(const CoalAppInfo &a);
	QString LocalSha(const QString &slug);
	static QString PackagesRoot();

	QVector<CoalAppInfo> list;
	QStringList cats;
	QHash<QString, CoalAppModule *> modules;
	QHash<QString, QPixmap> images;
	QHash<QString, QVector<std::pair<QPointer<QObject>, std::function<void(const QPixmap &)>>>> waiting;
	QNetworkAccessManager *net;
	QTimer poll;
	QString stamp;
	bool haveList = false;
	QTimer saveTimer;
	QHash<QString, QJsonObject> pendingSettings, applied;
	QHash<QString, QString> localSha, errors;
	QHash<QString, int> progress;
	QSet<QString> downloading;
};
