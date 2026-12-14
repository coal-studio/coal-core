/* Coal's "Bring your setup over" importer: the engine side.

   The screen, and what changes on the way in (Streamlabs Alert Box -> Coal alerts, Chat Box -> Coal chat,
   other widgets switched off, which settings to copy), live in Coal Hub (server/hub/services/importer.mjs
   and the "import" page), outside this open-source app. The app offers generic pieces built on OBS's own
   importers:
     coal.importFind   Streamlabs Desktop and OBS Studio scene collections on this PC, and the video and
                       output settings found next to them
     coal.importRead   one collection, read with OBS's importer (scenes, sources, images, captures, audio)
     coal.importSave   save a collection as a new Coal scene collection
     coal.importDone   refresh the Scene Collection menu and switch to one
     coal.applyVideo   use video/output settings (canvas, output size, FPS, bitrate, recording folder),
                       with the best encoder on this PC. Stream keys are never copied. */

#include "OBSBasic.hpp"
#include <OBSApp.hpp>
#include <importers/importers.hpp>
#include <models/SceneCollection.hpp>

#include <util/config-file.h>
#include <util/platform.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

QString CoalBestEncoderId(QString *label);
bool GetUnusedName(std::string &name); // importer/OBSImporter.cpp

namespace {

struct FoundSetup {
	QString path, name, program;
	QDateTime modified;
};

QString ConfigPath(const char *rel)
{
	char dst[1024];
	if (os_get_config_path(dst, sizeof(dst), rel) <= 0)
		return QString();
	return QString::fromUtf8(dst);
}

QString ProgramLabel(const std::string &prog)
{
	if (prog == "Streamlabs")
		return QStringLiteral("Streamlabs");
	if (prog == "OBSStudio")
		return QStringLiteral("OBS Studio");
	if (prog == "OBSClassic")
		return QStringLiteral("OBS Classic");
	if (prog.rfind("XSplit", 0) == 0)
		return QStringLiteral("XSplit");
	return QString::fromStdString(prog);
}

QVector<FoundSetup> FindSetups()
{
	QVector<FoundSetup> out;
	ImportersInit();
	for (const std::string &p : ImportersFindFiles()) {
		const std::string prog = DetectProgram(p);
		if (prog.empty() || prog == "Null")
			continue;
		FoundSetup s;
		s.path = QString::fromStdString(p);
		s.name = QString::fromStdString(GetSCName(p, prog));
		s.program = ProgramLabel(prog);
		s.modified = QFileInfo(s.path).lastModified();
		if (!s.name.isEmpty() && s.name != "Null")
			out << s;
	}
	// OBS Studio keeps its collections in its own folder (Coal uses a separate one).
	const QString obsScenes = ConfigPath("obs-studio/basic/scenes");
	if (!obsScenes.isEmpty()) {
		for (const QFileInfo &fi : QDir(obsScenes).entryInfoList({"*.json"}, QDir::Files)) {
			QFile f(fi.absoluteFilePath());
			if (!f.open(QIODevice::ReadOnly))
				continue;
			const QString name = QJsonDocument::fromJson(f.readAll()).object()["name"].toString();
			if (name.isEmpty())
				continue;
			out << FoundSetup{fi.absoluteFilePath(), name, QStringLiteral("OBS Studio"), fi.lastModified()};
		}
	}
	std::sort(out.begin(), out.end(), [](const FoundSetup &a, const FoundSetup &b) { return a.modified > b.modified; });
	return out;
}

/* ---- Settings ---------------------------------------------------------------------------- */

struct FoundSettings {
	bool ok = false;
	QString from;
	uint32_t baseCX = 0, baseCY = 0, outCX = 0, outCY = 0;
	int fps = 0, vbitrate = 0, abitrate = 0, sampleRate = 0;
	QString recPath, recFormat, encoder;
};

int JsonInt(const QString &file, const char *key)
{
	QFile f(file);
	if (!f.open(QIODevice::ReadOnly))
		return 0;
	return QJsonDocument::fromJson(f.readAll()).object()[key].toInt();
}

FoundSettings ReadBasicIni(const QString &dir, const QString &from)
{
	FoundSettings r;
	const QString ini = dir + "/basic.ini";
	if (!QFile::exists(ini))
		return r;
	config_t *c = nullptr;
	if (config_open(&c, ini.toUtf8().constData(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS || !c)
		return r;
	r.from = from;
	r.baseCX = (uint32_t)config_get_uint(c, "Video", "BaseCX");
	r.baseCY = (uint32_t)config_get_uint(c, "Video", "BaseCY");
	r.outCX = (uint32_t)config_get_uint(c, "Video", "OutputCX");
	r.outCY = (uint32_t)config_get_uint(c, "Video", "OutputCY");
	switch (config_get_uint(c, "Video", "FPSType")) {
	case 1:
		r.fps = (int)config_get_uint(c, "Video", "FPSInt");
		break;
	case 2: {
		const uint64_t num = config_get_uint(c, "Video", "FPSNum"), den = config_get_uint(c, "Video", "FPSDen");
		r.fps = den ? int((num + den / 2) / den) : 0;
		break;
	}
	default: {
		const char *common = config_get_string(c, "Video", "FPSCommon");
		r.fps = common ? QString::fromUtf8(common).toDouble() + 0.5 : 0;
	}
	}
	const char *mode = config_get_string(c, "Output", "Mode");
	const bool advanced = mode && strcmp(mode, "Advanced") == 0;
	if (advanced) {
		r.vbitrate = JsonInt(dir + "/streamEncoder.json", "bitrate");
		r.abitrate = (int)config_get_uint(c, "AdvOut", "Track1Bitrate");
		const char *enc = config_get_string(c, "AdvOut", "Encoder");
		r.encoder = QString::fromUtf8(enc ? enc : "");
		const char *p = config_get_string(c, "AdvOut", "RecFilePath");
		r.recPath = QString::fromUtf8(p ? p : "");
		const char *fmt = config_get_string(c, "AdvOut", "RecFormat2");
		if (!fmt || !*fmt)
			fmt = config_get_string(c, "AdvOut", "RecFormat");
		r.recFormat = QString::fromUtf8(fmt ? fmt : "");
	} else {
		r.vbitrate = (int)config_get_uint(c, "SimpleOutput", "VBitrate");
		r.abitrate = (int)config_get_uint(c, "SimpleOutput", "ABitrate");
		const char *enc = config_get_string(c, "SimpleOutput", "StreamEncoder");
		r.encoder = QString::fromUtf8(enc ? enc : "");
		const char *p = config_get_string(c, "SimpleOutput", "FilePath");
		r.recPath = QString::fromUtf8(p ? p : "");
		const char *fmt = config_get_string(c, "SimpleOutput", "RecFormat2");
		if (!fmt || !*fmt)
			fmt = config_get_string(c, "SimpleOutput", "RecFormat");
		r.recFormat = QString::fromUtf8(fmt ? fmt : "");
	}
	r.sampleRate = (int)config_get_uint(c, "Audio", "SampleRate");
	config_close(c);
	r.ok = r.baseCX && r.baseCY && r.outCX && r.outCY && r.fps > 0;
	return r;
}

FoundSettings FindSettings(bool wantStreamlabs)
{
	if (wantStreamlabs) {
		const QString sl = ConfigPath("slobs-client");
		if (!sl.isEmpty()) {
			FoundSettings r = ReadBasicIni(sl, QStringLiteral("Streamlabs"));
			if (r.ok)
				return r;
		}
	}
	// OBS Studio: the profile it last used.
	const QString obs = ConfigPath("obs-studio");
	if (obs.isEmpty())
		return {};
	config_t *g = nullptr;
	QString profileDir;
	const QString globalIni = QFile::exists(obs + "/user.ini") ? obs + "/user.ini" : obs + "/global.ini";
	if (config_open(&g, globalIni.toUtf8().constData(), CONFIG_OPEN_EXISTING) == CONFIG_SUCCESS && g) {
		const char *d = config_get_string(g, "Basic", "ProfileDir");
		profileDir = QString::fromUtf8(d ? d : "");
		config_close(g);
	}
	if (profileDir.isEmpty())
		return {};
	return ReadBasicIni(obs + "/basic/profiles/" + profileDir, QStringLiteral("OBS Studio"));
}

} // namespace

void OBSBasic::CoalImportSetups()
{
	CoalOpenHubWindow(QStringLiteral("import"), QStringLiteral("Bring your setup to Coal"), QSize(680, 620));
}

bool OBSBasic::CoalImportHubRequest(const QString &req, const QJsonObject &d, std::function<void(bool, const QJsonObject &)> reply)
{
	if (req == "coal.importFind") {
		const QVector<FoundSetup> found = FindSetups();
		QJsonArray list;
		bool anyStreamlabs = false;
		for (const FoundSetup &s : found) {
			anyStreamlabs |= s.program == "Streamlabs";
			list.append(QJsonObject{{"path", s.path}, {"name", s.name}, {"program", s.program}, {"modified", (double)s.modified.toMSecsSinceEpoch()}});
		}
		const FoundSettings f = FindSettings(anyStreamlabs);
		const QJsonObject settings{{"ok", f.ok},
					   {"from", f.from},
					   {"baseCX", int(f.baseCX)},
					   {"baseCY", int(f.baseCY)},
					   {"outCX", int(f.outCX)},
					   {"outCY", int(f.outCY)},
					   {"fps", f.fps},
					   {"vbitrate", f.vbitrate},
					   {"abitrate", f.abitrate},
					   {"sampleRate", f.sampleRate},
					   {"recPath", f.recPath},
					   {"recFormat", f.recFormat}};
		reply(true, QJsonObject{{"setups", list}, {"settings", settings}});
		return true;
	}
	if (req == "coal.importRead") {
		// Only files the finder found: the Hub can't make Coal read anything else.
		const QString path = d["path"].toString();
		const QVector<FoundSetup> found = FindSetups();
		auto it = std::find_if(found.begin(), found.end(), [&](const FoundSetup &s) { return s.path == path; });
		if (it == found.end()) {
			reply(false, QJsonObject{{"error", "not a setup Coal found"}});
			return true;
		}
		json11::Json res;
		std::string name = it->name.toStdString();
		const int rc = ImportSC(path.toStdString(), name, res);
		if (rc != IMPORTER_SUCCESS || res == json11::Json()) {
			reply(false, QJsonObject{{"error", "couldn't read it"}});
			return true;
		}
		reply(true, QJsonObject{{"collection", QJsonDocument::fromJson(QByteArray::fromStdString(res.dump())).object()}});
		return true;
	}
	if (req == "coal.importSave") {
		QJsonObject coll = d["collection"].toObject();
		std::string collName = coll["name"].toString(d["name"].toString(QStringLiteral("Imported"))).toStdString();
		GetUnusedName(collName);
		coll["name"] = QString::fromStdString(collName);
		const std::filesystem::path scenesDir = App()->userScenesLocation / std::filesystem::u8path("coal/basic/scenes/");
		std::string fileName;
		GetFileSafeName(collName.c_str(), fileName);
		std::string file = scenesDir.u8string() + fileName;
		GetClosestUnusedFileName(file, "json");
		const QByteArray bytes = QJsonDocument(coll).toJson(QJsonDocument::Compact);
		if (!os_quick_write_utf8_file(file.c_str(), bytes.constData(), bytes.size(), false)) {
			reply(false, QJsonObject{{"error", "couldn't save it"}});
			return true;
		}
		blog(LOG_INFO, "[Coal] Import: saved %s", collName.c_str());
		reply(true, QJsonObject{{"name", QString::fromStdString(collName)}});
		return true;
	}
	if (req == "coal.importDone") {
		RefreshSceneCollections(true);
		const std::string name = d["activate"].toString().toStdString();
		if (!name.empty())
			if (auto coll = GetSceneCollectionByName(name)) {
				SceneCollection sc = coll.value();
				ActivateSceneCollection(sc);
			}
		reply(true, {});
		return true;
	}
	if (req == "coal.applyVideo") {
		if (Active()) {
			reply(false, QJsonObject{{"error", "active"}});
			return true;
		}
		const QJsonObject s = d["settings"].toObject();
		FoundSettings settings;
		settings.baseCX = uint32_t(s["baseCX"].toInt());
		settings.baseCY = uint32_t(s["baseCY"].toInt());
		settings.outCX = uint32_t(s["outCX"].toInt());
		settings.outCY = uint32_t(s["outCY"].toInt());
		settings.fps = s["fps"].toInt();
		settings.vbitrate = s["vbitrate"].toInt();
		settings.abitrate = s["abitrate"].toInt();
		settings.sampleRate = s["sampleRate"].toInt();
		settings.recPath = s["recPath"].toString();
		settings.recFormat = s["recFormat"].toString();
		settings.from = s["from"].toString();
		if (settings.baseCX < 320 || settings.baseCY < 180 || settings.baseCX > 8192 || settings.baseCY > 8192 || settings.outCX < 320 ||
		    settings.outCY < 180 || settings.outCX > 8192 || settings.outCY > 8192 || settings.fps < 10 || settings.fps > 240) {
			reply(false, QJsonObject{{"error", "those settings don't look right"}});
			return true;
		}
		settings.vbitrate = std::clamp(settings.vbitrate, 0, 100000);
		settings.abitrate = std::clamp(settings.abitrate, 0, 512);
		static const QStringList formats{"mkv", "mp4", "mov", "flv", "ts", "m3u8", "fragmented_mp4", "fragmented_mov", "hybrid_mp4", "hybrid_mov"};
		if (!formats.contains(settings.recFormat))
			settings.recFormat.clear();
		QString encLabel;
		const QString enc = CoalBestEncoderId(&encLabel);
		config_t *c = Config();
		config_set_uint(c, "Video", "BaseCX", settings.baseCX);
		config_set_uint(c, "Video", "BaseCY", settings.baseCY);
		config_set_uint(c, "Video", "OutputCX", settings.outCX);
		config_set_uint(c, "Video", "OutputCY", settings.outCY);
		config_set_uint(c, "Video", "FPSType", 1);
		config_set_uint(c, "Video", "FPSInt", settings.fps);
		config_set_string(c, "Video", "FPSCommon", std::to_string(settings.fps).c_str());
		config_set_string(c, "Output", "Mode", "Simple");
		config_set_string(c, "SimpleOutput", "StreamEncoder", enc.toUtf8().constData());
		if (settings.vbitrate > 0)
			config_set_uint(c, "SimpleOutput", "VBitrate", settings.vbitrate);
		if (settings.abitrate > 0)
			config_set_uint(c, "SimpleOutput", "ABitrate", settings.abitrate);
		if (!settings.recPath.isEmpty() && QDir(settings.recPath).exists())
			config_set_string(c, "SimpleOutput", "FilePath", settings.recPath.toUtf8().constData());
		if (!settings.recFormat.isEmpty())
			config_set_string(c, "SimpleOutput", "RecFormat2", settings.recFormat.toUtf8().constData());
		if (settings.sampleRate == 44100 || settings.sampleRate == 48000)
			config_set_uint(c, "Audio", "SampleRate", settings.sampleRate);
		config_set_string(c, "CoalQuality", "Preset", "imported");
		config_save_safe(c, "tmp", nullptr);
		ResetVideo();
		ResetOutputs();
		blog(LOG_INFO, "[Coal] Import: settings from %s (%ux%u -> %ux%u, %d fps, %d kbps)", settings.from.toUtf8().constData(),
		     settings.baseCX, settings.baseCY, settings.outCX, settings.outCY, settings.fps, settings.vbitrate);
		reply(true, QJsonObject{{"encoder", encLabel}});
		return true;
	}
	return false;
}
