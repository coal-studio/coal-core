/* Coal split audio tracks, plus picking the right camera.
 *
 * Split audio puts each kind of sound on its own track in recordings (and gives Twitch a
 * VOD track without music), so streamers can edit voice, game and music separately and keep
 * copyrighted music off their VODs:
 *
 *   Track 1  Stream mix        everything (what viewers hear live)
 *   Track 2  VOD (no music)    everything except Music; Twitch saves this one as the VOD
 *   Track 3  Mic               your voice only
 *   Track 4  Game & desktop    game and computer sound
 *   Track 5  Music             sources marked as music (Spotify, playlists...)
 *   Track 6  Chat & other      voice chat (Discord), alerts, browser and media sources
 *
 * Each audio source gets a role (guessed from its type and name, changeable by the user),
 * and the role decides its tracks. A source is only assigned once, so manual changes in
 * Advanced Audio Properties stick.
 */

#include "OBSBasic.hpp"
#include <qt-wrappers.hpp>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

namespace {

enum Role { Mic = 0, Game, Music, Other };
const char *kRoleKey = "coal_audio_role"; // stored in the source's private settings
const char *kAssignedKey = "coal_tracks_set";

const char *kTrackNames[6] = {"Stream mix", "VOD (no music)", "Mic", "Game & desktop", "Music", "Chat & other"};

uint32_t MixersFor(Role r)
{
	// bit 0 = track 1 ... bit 5 = track 6
	switch (r) {
	case Mic:
		return 1 | 2 | 4;
	case Game:
		return 1 | 2 | 8;
	case Music:
		return 1 | 16; // not on the VOD track
	default:
		return 1 | 2 | 32;
	}
}

Role GuessRole(obs_source_t *s)
{
	OBSDataAutoRelease priv = obs_source_get_private_settings(s);
	if (obs_data_has_user_value(priv, kRoleKey))
		return Role(qBound(0LL, (long long)obs_data_get_int(priv, kRoleKey), 3LL));

	const QString id = QString::fromUtf8(obs_source_get_unversioned_id(s));
	const QString name = QString::fromUtf8(obs_source_get_name(s)).toLower();
	OBSDataAutoRelease settings = obs_source_get_settings(s);
	const QString window = QString::fromUtf8(obs_data_get_string(settings, "window")).toLower();

	static const QStringList musicWords = {"music", "spotify", "song", "playlist", "pretzel", "soundtrack", "lofi", "radio"};
	static const QStringList chatWords = {"discord", "teamspeak", "voice chat", "vc", "party chat", "guilded"};
	for (const QString &w : musicWords)
		if (name.contains(w) || window.contains(w))
			return Music;
	for (const QString &w : chatWords)
		if (name.contains(w) || window.contains(w))
			return Other;
	if (id.contains("input_capture"))
		return Mic;
	if (id.contains("output_capture") || id == "game_capture" || id == "window_capture" || id == "monitor_capture")
		return Game;
	return Other;
}

bool IsAudioSource(obs_source_t *s)
{
	return (obs_source_get_output_flags(s) & OBS_SOURCE_AUDIO) && obs_source_get_type(s) == OBS_SOURCE_TYPE_INPUT;
}

/* Every audio source: scene sources plus the global Desktop/Mic channels. */
QList<OBSSource> AudioSources()
{
	QList<OBSSource> out;
	for (int ch = 1; ch <= 6; ch++) {
		OBSSourceAutoRelease s = obs_get_output_source(ch);
		if (s && IsAudioSource(s))
			out << OBSSource(s.Get());
	}
	obs_enum_sources(
		[](void *p, obs_source_t *s) {
			auto *list = static_cast<QList<OBSSource> *>(p);
			if (!IsAudioSource(s))
				return true;
			for (const OBSSource &have : *list)
				if (have.Get() == s)
					return true;
			list->append(OBSSource(s));
			return true;
		},
		&out);
	return out;
}

void AssignTracks(obs_source_t *s, bool force)
{
	OBSDataAutoRelease priv = obs_source_get_private_settings(s);
	if (!force && obs_data_get_bool(priv, kAssignedKey))
		return;
	obs_source_set_audio_mixers(s, MixersFor(GuessRole(s)));
	obs_data_set_bool(priv, kAssignedKey, true);
}

bool SplitOn()
{
	return config_get_bool(App()->GetUserConfig(), "CoalAudio", "SplitTracks");
}
} // namespace

/* Camera choice: real webcams first; capture cards (Elgato HD60, AVerMedia...) and virtual
   cameras last, so "add my webcam" never grabs the game capture card. */
int CoalCameraScore(const QString &deviceName)
{
	const QString n = deviceName.toLower();
	static const QStringList avoid = {"hd60",       "4k60",     "4k x",         "game capture", "live gamer", "avermedia",
					  "capture",    "virtual",  "obs ",         "obs-",         "streamlabs", "xsplit",
					  "ndi",        "snap cam", "voicemod",     "screen",       "hdmi",       "magewell",
					  "blackmagic", "decklink", "elgato 4k",    "elgato hd"};
	static const QStringList prefer = {"webcam", "web cam", "c920", "c922", "c930", "brio", "kiyo",
					   "facecam", "logi",   "camera", "cam",  "integrated"};
	int score = 0;
	for (const QString &w : avoid)
		if (n.contains(w))
			score -= 10;
	for (const QString &w : prefer)
		if (n.contains(w))
			score += 3;
	return score;
}

/* Picks the best camera from a property list of (name, id); empty if the list is empty. */
QString CoalPickCamera(obs_property_t *p)
{
	QString best;
	int bestScore = -1000;
	for (size_t i = 0; p && i < obs_property_list_item_count(p); i++) {
		const char *v = obs_property_list_item_string(p, i);
		if (!v || !*v)
			continue;
		const int sc = CoalCameraScore(QString::fromUtf8(obs_property_list_item_name(p, i)));
		if (sc > bestScore) {
			bestScore = sc;
			best = QString::fromUtf8(v);
		}
	}
	return best;
}

/* Webcams default to 640x480 on Windows; ask for 720p30, which nearly every webcam supports. */
void CoalWebcamDefaults(obs_data_t *s)
{
#ifdef _WIN32
	obs_data_set_int(s, "res_type", 1);
	obs_data_set_string(s, "resolution", "1280x720");
	obs_data_set_int(s, "frame_interval", 333333);
#else
	UNUSED_PARAMETER(s);
#endif
}

bool OBSBasic::CoalSingleTrackRecording()
{
	return config_get_bool(App()->GetUserConfig(), "CoalAudio", "SingleTrack");
}

/* Recordings get just track 1 (everything mixed together), or back to several tracks. The live
   stream and the Twitch VOD don't change either way. */
void OBSBasic::CoalSetSingleTrackRecording(bool on)
{
	config_set_bool(App()->GetUserConfig(), "CoalAudio", "SingleTrack", on);
	config_t *c = Config();
	const int tracks = on ? 1 : (SplitOn() ? 0x3F : 0x7);
	config_set_int(c, "SimpleOutput", "RecTracks", tracks);
	config_set_int(c, "AdvOut", "RecTracks", tracks);
	config_save_safe(c, "tmp", nullptr);
	if (!Active())
		ResetOutputs();
}

bool OBSBasic::CoalSplitAudioEnabled()
{
	return SplitOn();
}

/* Turns split tracks on or off for recordings and the Twitch VOD. */
void OBSBasic::CoalSetSplitAudio(bool on)
{
	config_set_bool(App()->GetUserConfig(), "CoalAudio", "SplitTracks", on);
	config_t *c = Config();
	if (on) {
		const int rec = config_get_bool(App()->GetUserConfig(), "CoalAudio", "SingleTrack") ? 1 : 0x3F;
		config_set_int(c, "SimpleOutput", "RecTracks", rec); // all 6 tracks (or 1 if merged)
		config_set_int(c, "AdvOut", "RecTracks", rec);
		// Multi-track recording needs its own recording quality ("same as stream" can't do tracks).
		const QString q = QString::fromUtf8(config_get_string(c, "SimpleOutput", "RecQuality"));
		if (q == "Stream" || q.isEmpty())
			config_set_string(c, "SimpleOutput", "RecQuality", "Small");
		// Twitch VOD track: simple mode always uses track 2, which is the no-music mix.
		config_set_bool(c, "SimpleOutput", "UseAdvanced", true);
		config_set_bool(c, "SimpleOutput", "VodTrackEnabled", true);
		config_set_bool(c, "AdvOut", "VodTrackEnabled", true);
		config_set_int(c, "AdvOut", "TrackIndex", 1);
		config_set_int(c, "AdvOut", "VodTrackIndex", 2);
		for (int i = 0; i < 6; i++)
			config_set_string(c, "AdvOut", QString("Track%1Name").arg(i + 1).toUtf8().constData(), kTrackNames[i]);
		for (const OBSSource &s : AudioSources())
			AssignTracks(s, true);
	} else {
		config_set_int(c, "SimpleOutput", "RecTracks", 1);
		config_set_int(c, "AdvOut", "RecTracks", 1);
		config_set_bool(c, "SimpleOutput", "VodTrackEnabled", false);
		config_set_bool(c, "AdvOut", "VodTrackEnabled", false);
		for (const OBSSource &s : AudioSources()) {
			obs_source_set_audio_mixers(s, 0x3F);
			OBSDataAutoRelease priv = obs_source_get_private_settings(s);
			obs_data_set_bool(priv, kAssignedKey, false);
		}
	}
	config_save_safe(c, "tmp", nullptr);
	SaveProject();
	if (!Active())
		ResetOutputs();
}

/* Marks a source as Mic / Game / Music / Other and moves it to the matching tracks. */
QString OBSBasic::CoalSetAudioRole(obs_source_t *s, const QString &role)
{
	static const QStringList roles = {"mic", "game", "music", "other"};
	const int r = roles.indexOf(role.toLower());
	if (r < 0)
		return QStringLiteral("FAILED: role must be mic, game, music or other");
	OBSDataAutoRelease priv = obs_source_get_private_settings(s);
	obs_data_set_int(priv, kRoleKey, r);
	if (SplitOn())
		AssignTracks(s, true);
	SaveProject();
	return QString("OK: %1 is now %2").arg(obs_source_get_name(s), roles[r]);
}

/* New audio sources get their tracks automatically while split audio is on. */
void OBSBasic::CoalSetupAudioTracks()
{
	signal_handler_connect(
		obs_get_signal_handler(), "source_create",
		[](void *data, calldata_t *cd) {
			obs_source_t *src = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
			if (!src || !IsAudioSource(src))
				return;
			OBSWeakSource weak = OBSGetWeakRef(src);
			QMetaObject::invokeMethod(
				static_cast<OBSBasic *>(data),
				[weak]() {
					OBSSourceAutoRelease s = obs_weak_source_get_source(weak);
					if (s && SplitOn())
						AssignTracks(s, false);
				},
				Qt::QueuedConnection);
		},
		this);
	// Sources that existed before (or came from an import) get theirs on startup.
	QTimer::singleShot(1500, this, []() {
		if (SplitOn())
			for (const OBSSource &s : AudioSources())
				AssignTracks(s, false);
	});
}

void OBSBasic::CoalShowAudioTracks()
{
	QDialog dlg(this);
	dlg.setObjectName(QStringLiteral("coalLoginDialog"));
	dlg.setWindowTitle(QStringLiteral("Audio tracks"));
	dlg.setMinimumWidth(560);
	auto *root = new QVBoxLayout(&dlg);
	root->setContentsMargins(24, 20, 24, 18);
	root->setSpacing(10);

	auto *title = new QLabel(QStringLiteral("SPLIT AUDIO TRACKS"), &dlg);
	title->setObjectName(QStringLiteral("coalLoginTitle"));
	root->addWidget(title);
	auto *intro = new QLabel(
		QStringLiteral("Records your voice, game and music on separate tracks so you can edit them apart, and "
			       "keeps music off your Twitch VODs (no copyright mutes). Viewers hear the same thing live."),
		&dlg);
	intro->setWordWrap(true);
	intro->setObjectName(QStringLiteral("coalCardBody"));
	root->addWidget(intro);

	auto *tracks = new QLabel(&dlg);
	tracks->setTextFormat(Qt::RichText);
	tracks->setText(QStringLiteral(
		"<table cellpadding='3'>"
		"<tr><td><b>Track 1</b></td><td>Stream mix: everything</td></tr>"
		"<tr><td><b>Track 2</b></td><td>VOD: everything except music (Twitch saves this)</td></tr>"
		"<tr><td><b>Track 3</b></td><td>Mic</td></tr>"
		"<tr><td><b>Track 4</b></td><td>Game &amp; desktop</td></tr>"
		"<tr><td><b>Track 5</b></td><td>Music</td></tr>"
		"<tr><td><b>Track 6</b></td><td>Voice chat, alerts &amp; other</td></tr></table>"));
	root->addWidget(tracks);

	auto *toggle = new QPushButton(&dlg);
	toggle->setObjectName(QStringLiteral("coalInstallButton"));
	toggle->setMinimumHeight(40);
	root->addWidget(toggle);

	auto *rolesTitle = new QLabel(QStringLiteral("<b>What each sound is</b> (change Music for Spotify and the like)"), &dlg);
	root->addWidget(rolesTitle);
	auto *area = new QScrollArea(&dlg);
	area->setWidgetResizable(true);
	area->setMinimumHeight(150);
	auto *inner = new QWidget(area);
	auto *form = new QFormLayout(inner);
	for (const OBSSource &s : AudioSources()) {
		auto *box = new QComboBox(inner);
		box->addItems({"Mic", "Game & desktop", "Music", "Voice chat / other"});
		box->setCurrentIndex(GuessRole(s));
		OBSWeakSource weak = OBSGetWeakRef(s);
		connect(box, &QComboBox::currentIndexChanged, this, [this, weak](int i) {
			OBSSourceAutoRelease src = obs_weak_source_get_source(weak);
			if (src)
				CoalSetAudioRole(src, QStringList{"mic", "game", "music", "other"}[i]);
		});
		form->addRow(QString::fromUtf8(obs_source_get_name(s)), box);
	}
	area->setWidget(inner);
	root->addWidget(area, 1);

	auto refresh = [toggle]() {
		const bool on = SplitOn();
		toggle->setText(on ? QStringLiteral("Split tracks are ON  ·  click to turn off")
				   : QStringLiteral("Turn on split tracks"));
		toggle->setProperty("armed", on);
	};
	connect(toggle, &QPushButton::clicked, this, [this, refresh]() {
		if (Active()) {
			OBSMessageBox::information(this, QStringLiteral("Audio tracks"),
						   QStringLiteral("Stop streaming and recording first, then change this."));
			return;
		}
		CoalSetSplitAudio(!SplitOn());
		refresh();
		ShowStatusBarMessage(SplitOn() ? QStringLiteral("Split audio tracks on") : QStringLiteral("Split audio tracks off"));
	});
	refresh();

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
	connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	root->addWidget(buttons);
	dlg.exec();
}
