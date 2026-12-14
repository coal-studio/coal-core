#include "CoalApps.hpp"
#include "CoalAccount.hpp"

#include <OBSApp.hpp>
#include <obs-frontend-api.h>
#include <util/config-file.h>

#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QUrl>
#include <util/platform.h>

static const char *kSection = "CoalApps";

CoalApps *CoalApps::Get()
{
	static QPointer<CoalApps> inst;
	if (!inst)
		inst = new CoalApps();
	return inst;
}

CoalApps::CoalApps() : QObject(nullptr), net(new QNetworkAccessManager(this))
{
	QDir().mkpath(PackagesRoot());
	// Start from the last list we saw, so apps come back on right away (and work offline).
	const char *cached = config_get_string(App()->GetUserConfig(), kSection, "Cached");
	if (cached && *cached)
		Parse(QJsonDocument::fromJson(QByteArray(cached)).object(), true);

	poll.setInterval(60000);
	connect(&poll, &QTimer::timeout, this, [this]() { PollStamp(); });
	poll.start();
	connect(CoalAccount::Get(), &CoalAccount::accountChanged, this, [this]() {
		if (!haveList || stamp.isEmpty())
			Refresh();
	});
	connect(CoalAccount::Get(), &CoalAccount::signedOut, this, [this]() {
		// Signed out: apps tied to the account stop (they come back when you sign in again).
		list.clear();
		stamp.clear();
		Apply();
		emit changed();
	});
	saveTimer.setSingleShot(true);
	saveTimer.setInterval(800);
	connect(&saveTimer, &QTimer::timeout, this, [this]() {
		for (auto it = pendingSettings.begin(); it != pendingSettings.end(); ++it)
			CoalAccount::Get()->PostJson(QString("/api/apps/%1/settings").arg(it.key()), QJsonObject{{"settings", it.value()}},
						     [this](int status, const QJsonObject &o) {
							     if (status == 200)
								     stamp = o["stamp"].toString(stamp);
						     });
		pendingSettings.clear();
	});
	QTimer::singleShot(1500, this, [this]() { Refresh(); });
}

const CoalAppInfo *CoalApps::find(const QString &slug) const
{
	for (const CoalAppInfo &a : list)
		if (a.slug == slug)
			return &a;
	return nullptr;
}

static QStringList Strings(const QJsonValue &v)
{
	QStringList out;
	for (const QJsonValue &x : v.toArray())
		out << x.toString();
	return out;
}

void CoalApps::Parse(const QJsonObject &o, bool fromCache)
{
	if (!o.contains("apps"))
		return;
	const QString base = CoalAccount::Get()->apiBase();
	auto abs = [&base](const QString &u) { return u.startsWith('/') ? base + u : u; };
	QVector<CoalAppInfo> out;
	for (const QJsonValue &v : o["apps"].toArray()) {
		const QJsonObject a = v.toObject();
		CoalAppInfo i;
		i.slug = a["slug"].toString();
		i.name = a["name"].toString();
		i.tagline = a["tagline"].toString();
		i.description = a["description"].toString();
		i.developer = a["developer"].toString();
		i.category = a["category"].toString();
		i.version = a["version"].toString();
		i.installedVersion = a["installed_version"].toString();
		i.tier = a["tier"].toString();
		i.color = a["color"].toString("#FF6A1A");
		i.icon = abs(a["icon"].toString());
		i.banner = abs(a["banner"].toString());
		i.changelog = a["changelog"].toString();
		i.kind = a["kind"].toString();
		i.features = Strings(a["features"]);
		i.permissions = Strings(a["permissions"]);
		for (const QString &s : Strings(a["screenshots"]))
			i.screenshots << abs(s);
		i.official = a["official"].toBool();
		i.installed = a["installed"].toBool();
		i.enabled = a["enabled"].toBool();
		i.update = a["update"].toBool();
		i.entitled = a["entitled"].toBool(true);
		i.featured = a["featured"].toBool();
		i.settings = a["settings"].toObject();
		const QJsonObject pkg = a["package"].toObject();
		if (!pkg.isEmpty()) {
			i.packageUrl = pkg["url"].toString();
			i.packageSha = pkg["sha256"].toString().toLower();
			i.packageSize = pkg["size"].toVariant().toLongLong();
		}
		out << i;
	}
	blog(LOG_INFO, "[Coal] App Store: %d apps (%s)", int(out.size()), fromCache ? "cached" : "from CoalStudio.gg");
	list = out;
	cats = Strings(o["categories"]);
	haveList = true;
	if (!fromCache) {
		stamp = o["stamp"].toString();
		config_set_string(App()->GetUserConfig(), kSection, "Cached", QJsonDocument(o).toJson(QJsonDocument::Compact).constData());
	}
	Apply();
	if (!fromCache)
		SyncPackages();
	emit changed();
}

/* ---------------- packages on this PC ---------------- */
QString CoalApps::PackagesRoot()
{
	char path[512];
	if (GetAppConfigPath(path, sizeof(path), "coal/apps") <= 0)
		return QString();
	return QDir::cleanPath(QString::fromUtf8(path));
}

QString CoalApps::AppDir(const QString &slug)
{
	return PackagesRoot() + "/" + slug;
}

QString CoalApps::LocalSha(const QString &slug)
{
	if (localSha.contains(slug))
		return localSha.value(slug);
	QFile f(PackagesRoot() + "/" + slug + ".coalapp");
	QString sha;
	if (f.open(QIODevice::ReadOnly))
		sha = QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
	localSha.insert(slug, sha);
	return sha;
}

CoalApps::Local CoalApps::LocalState(const QString &slug) const
{
	if (downloading.contains(slug))
		return Local::Downloading;
	const CoalAppInfo *a = find(slug);
	if (a && !a->packageSha.isEmpty() && const_cast<CoalApps *>(this)->LocalSha(slug) == a->packageSha)
		return Local::Ready;
	if (a && a->packageSha.isEmpty() && a->installed)
		return Local::Ready;
	return errors.contains(slug) ? Local::Failed : Local::None;
}

/* Installed on the account but not on this PC (or an older version): download. Uninstalled: delete. */
void CoalApps::SyncPackages()
{
	if (!haveList || !CoalAccount::Get()->signedIn() || CoalAccount::Get()->shuttingDown())
		return;
	for (const CoalAppInfo &a : list) {
		if (a.packageSha.isEmpty())
			continue;
		const QString file = PackagesRoot() + "/" + a.slug + ".coalapp";
		if (a.installed && a.entitled) {
			if (LocalSha(a.slug) != a.packageSha && !downloading.contains(a.slug) && !errors.contains(a.slug))
				Download(a);
		} else if (!a.installed && QFile::exists(file)) {
			blog(LOG_INFO, "[Coal] App Store: removing %s from this PC", a.slug.toUtf8().constData());
			QFile::remove(file);
			QDir(AppDir(a.slug)).removeRecursively();
			localSha.remove(a.slug);
		}
	}
}

void CoalApps::RetryDownload(const QString &slug)
{
	errors.remove(slug);
	SyncPackages();
	emit changed();
}

void CoalApps::Download(const CoalAppInfo &a)
{
	const QString slug = a.slug, want = a.packageSha, version = a.version;
	downloading.insert(slug);
	progress[slug] = 0;
	errors.remove(slug);
	blog(LOG_INFO, "[Coal] App Store: downloading %s %s", slug.toUtf8().constData(), version.toUtf8().constData());
	emit changed();
	QString path = a.packageUrl;
	const QString base = CoalAccount::Get()->apiBase();
	if (path.startsWith(base))
		path = path.mid(base.size());
	CoalAccount::Get()->FetchBytes(
		path,
		[this, slug, want, version](int status, const QByteArray &body) {
			downloading.remove(slug);
			auto fail = [&](const QString &why) {
				errors[slug] = why;
				blog(LOG_WARNING, "[Coal] App Store: %s download failed: %s", slug.toUtf8().constData(), why.toUtf8().constData());
				emit changed();
			};
			if (status != 200 || body.isEmpty())
				return fail(status == 0 ? QStringLiteral("Couldn't reach CoalStudio.gg.") : QStringLiteral("Download failed (%1).").arg(status));
			const QString sha = QString::fromLatin1(QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex());
			if (sha != want)
				return fail(QStringLiteral("The download didn't match (it may have changed). Try again."));
			const QJsonObject m = QJsonDocument::fromJson(body).object();
			if (m["slug"].toString() != slug || m["format"].toInt() != 1)
				return fail(QStringLiteral("That package isn't for this app."));
			// The package's files (pictures, later a third-party app's own files), with safe names only.
			QDir dir(AppDir(slug));
			dir.removeRecursively();
			QDir().mkpath(dir.path());
			const QJsonObject files = m["files"].toObject();
			for (auto it = files.begin(); it != files.end(); ++it) {
				const QString name = QFileInfo(it.key()).fileName();
				if (name.isEmpty() || name.startsWith('.'))
					continue;
				QFile f(dir.filePath(name));
				if (f.open(QIODevice::WriteOnly))
					f.write(QByteArray::fromBase64(it.value().toString().toLatin1()));
			}
			QSaveFile out(PackagesRoot() + "/" + slug + ".coalapp");
			if (!out.open(QIODevice::WriteOnly) || out.write(body) != body.size() || !out.commit())
				return fail(QStringLiteral("Couldn't save it on this PC."));
			localSha[slug] = sha;
			progress[slug] = 100;
			blog(LOG_INFO, "[Coal] App Store: %s %s is on this PC", slug.toUtf8().constData(), version.toUtf8().constData());
			Apply();
			emit changed();
		},
		[this, slug](qint64 got, qint64 total) {
			if (total > 0) {
				const int pct = int(got * 100 / total);
				if (pct / 10 != progress.value(slug) / 10) {
					progress[slug] = pct;
					emit changed();
				}
			}
		});
}

void CoalApps::Refresh()
{
	if (!CoalAccount::Get()->signedIn())
		return;
	CoalAccount::Get()->FetchJson("/api/apps", [this](const QJsonObject &o) { Parse(o, false); });
}

void CoalApps::PollStamp()
{
	if (!CoalAccount::Get()->signedIn())
		return;
	CoalAccount::Get()->FetchJson("/api/apps/stamp", [this](const QJsonObject &o) {
		const QString s = o["stamp"].toString();
		if (!s.isEmpty() && s != stamp)
			Refresh(); // something changed on the website (or another PC)
	});
}

void CoalApps::Act(const QString &slug, const QString &action, std::function<void(bool, const QString &)> cb)
{
	CoalAccount::Get()->PostJson(QString("/api/apps/%1/%2").arg(slug, action), QJsonObject(),
				     [this, cb](int status, const QJsonObject &o) {
					     const bool ok = status == 200 && o["ok"].toBool();
					     if (cb)
						     cb(ok, ok ? QString()
							       : o["message"].toString(status == 0 ? QStringLiteral("Couldn't reach CoalStudio.gg.")
												 : QStringLiteral("That didn't work. Try again.")));
					     Refresh();
				     });
}

QJsonObject CoalApps::Settings(const QString &slug) const
{
	if (pendingSettings.contains(slug))
		return pendingSettings.value(slug);
	const CoalAppInfo *a = find(slug);
	return a ? a->settings : QJsonObject();
}

void CoalApps::SaveSettings(const QString &slug, const QJsonObject &settings)
{
	for (CoalAppInfo &a : list)
		if (a.slug == slug)
			a.settings = settings;
	pendingSettings[slug] = settings;
	saveTimer.start(); // a slider drag sends one save, not fifty
	applied[slug] = settings;
	if (CoalAppModule *m = modules.value(slug); m && m->running)
		m->SettingsChanged(settings);
}

void CoalApps::RegisterModule(const QString &slug, CoalAppModule *module)
{
	modules.insert(slug, module);
	Apply();
}

/* Start what's installed and on, stop the rest. */
void CoalApps::Apply()
{
	if (CoalAccount::Get()->shuttingDown())
		return;
	for (auto it = modules.begin(); it != modules.end(); ++it) {
		const CoalAppInfo *a = find(it.key());
		// It runs only once its package is on this PC (apps without a package yet run straight away).
		const bool here = a && (a->packageSha.isEmpty() || LocalSha(a->slug) == a->packageSha);
		const bool want = a && a->installed && a->enabled && a->entitled && here;
		CoalAppModule *m = it.value();
		if (want && !m->running) {
			blog(LOG_INFO, "[Coal] App Store: starting %s", it.key().toUtf8().constData());
			m->running = true;
			applied[it.key()] = a->settings;
			m->Start(a->settings);
		} else if (want && applied.value(it.key()) != a->settings && !pendingSettings.contains(it.key())) {
			applied[it.key()] = a->settings; // changed on another PC
			m->SettingsChanged(a->settings);
		} else if (!want && m->running) {
			m->running = false;
			m->Stop();
		}
	}
}

void CoalApps::StopAll()
{
	for (CoalAppModule *m : modules)
		if (m->running) {
			m->running = false;
			m->Stop();
		}
}

void CoalApps::LoadImage(const QString &url, QObject *ctx, std::function<void(const QPixmap &)> done)
{
	if (url.isEmpty())
		return;
	if (images.contains(url)) {
		done(images.value(url));
		return;
	}
	const bool first = !waiting.contains(url);
	waiting[url].push_back({QPointer<QObject>(ctx), std::move(done)});
	if (!first)
		return;
	QNetworkReply *r = net->get(QNetworkRequest(QUrl(url)));
	connect(r, &QNetworkReply::finished, this, [this, r, url]() {
		r->deleteLater();
		QPixmap px;
		px.loadFromData(r->readAll());
		if (!px.isNull())
			images.insert(url, px);
		for (auto &w : waiting.take(url))
			if (w.first && !px.isNull())
				w.second(px);
	});
}
