/* Modified by Coal (https://coalstudio.gg), December 2026. See NOTICE. */
/******************************************************************************
    Copyright (C) 2023 by Lain Bailey <lain@obsproject.com>
                          Zachary Lund <admin@computerquip.com>
                          Philippe Groarke <philippe.groarke@gmail.com>

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
******************************************************************************/

#include "OBSBasic.hpp"

#include <components/ApplicationAudioCaptureToolbar.hpp>
#include <components/AudioCaptureToolbar.hpp>
#include <components/BrowserToolbar.hpp>
#include <components/ColorSourceToolbar.hpp>
#include <components/DeviceCaptureToolbar.hpp>
#include <components/DisplayCaptureToolbar.hpp>
#include <components/GameCaptureToolbar.hpp>
#include <components/ImageSourceToolbar.hpp>
#include <components/MediaControls.hpp>
#include <components/TextSourceToolbar.hpp>
#include <components/WindowCaptureToolbar.hpp>

#include <qt-wrappers.hpp>

#include <QHBoxLayout>
#include <QPushButton>

/* ---- Coal Enhance: one-click webcam clean-up (plugins/obs-filters/coal-enhance-filter.c) ---- */
static constexpr const char *kCoalEnhanceId = "coal_enhance_filter";

bool CoalIsCameraSource(obs_source_t *source)
{
	const char *id = source ? obs_source_get_unversioned_id(source) : nullptr;
	return id && (strcmp(id, "dshow_input") == 0 || strcmp(id, "av_capture_input") == 0 ||
		      strcmp(id, "macos-avcapture") == 0 || strcmp(id, "v4l2_input") == 0);
}

/* The Enhance filter on this source (a new reference), or nullptr. */
obs_source_t *CoalFindEnhance(obs_source_t *source)
{
	if (!source)
		return nullptr;
	obs_source_t *found = nullptr;
	obs_source_enum_filters(
		source,
		[](obs_source_t *, obs_source_t *filter, void *param) {
			auto **out = static_cast<obs_source_t **>(param);
			if (!*out && strcmp(obs_source_get_unversioned_id(filter), kCoalEnhanceId) == 0)
				*out = obs_source_get_ref(filter);
		},
		&found);
	return found;
}

bool CoalEnhanceOn(obs_source_t *source)
{
	OBSSourceAutoRelease f = CoalFindEnhance(source);
	if (!f || !obs_source_enabled(f))
		return false;
	OBSDataAutoRelease s = obs_source_get_settings(f);
	return !obs_data_get_bool(s, "bypass");
}

/* Turn Enhance on (adds the filter the first time, keeps the user's slider tweaks after that) or off. */
bool CoalSetEnhance(obs_source_t *source, bool on, double strength)
{
	if (!source)
		return false;
	OBSSourceAutoRelease f = CoalFindEnhance(source);
	if (!f) {
		if (!on)
			return true;
		OBSDataAutoRelease s = obs_data_create();
		if (strength >= 0.0)
			obs_data_set_double(s, "strength", strength);
		f = obs_source_create(kCoalEnhanceId, "Enhance", s, nullptr);
		if (!f)
			return false;
		obs_source_filter_add(source, f);
		return true;
	}
	if (on) {
		OBSDataAutoRelease s = obs_data_create();
		if (strength >= 0.0)
			obs_data_set_double(s, "strength", strength);
		obs_data_set_bool(s, "bypass", false);
		obs_source_update(f, s);
	}
	obs_source_set_enabled(f, on);
	return true;
}

void OBSBasic::copyActionsDynamicProperties()
{
	// Themes need the QAction dynamic properties
	for (QAction *x : ui->scenesToolbar->actions()) {
		QWidget *temp = ui->scenesToolbar->widgetForAction(x);

		if (!temp) {
			continue;
		}

		for (QByteArray &y : x->dynamicPropertyNames()) {
			temp->setProperty(y.constData(), x->property(y.constData()));
		}
	}

	for (QAction *x : ui->sourcesToolbar->actions()) {
		QWidget *temp = ui->sourcesToolbar->widgetForAction(x);

		if (!temp) {
			continue;
		}

		for (QByteArray &y : x->dynamicPropertyNames()) {
			temp->setProperty(y.constData(), x->property(y.constData()));
		}
	}
}

void OBSBasic::ClearContextBar()
{
	QLayoutItem *la = ui->emptySpace->layout()->itemAt(0);
	if (la) {
		delete la->widget();
		ui->emptySpace->layout()->removeItem(la);
	}
}

void OBSBasic::UpdateContextBarVisibility()
{
	int width = ui->centralwidget->size().width();

	ContextBarSize contextBarSizeNew;
	if (width >= 740) {
		contextBarSizeNew = ContextBarSize_Normal;
	} else if (width >= 600) {
		contextBarSizeNew = ContextBarSize_Reduced;
	} else {
		contextBarSizeNew = ContextBarSize_Minimized;
	}

	if (contextBarSize == contextBarSizeNew) {
		return;
	}

	contextBarSize = contextBarSizeNew;
	UpdateContextBarDeferred();
}

static bool is_network_media_source(obs_source_t *source, const char *id)
{
	if (strcmp(id, "ffmpeg_source") != 0) {
		return false;
	}

	OBSDataAutoRelease s = obs_source_get_settings(source);
	bool is_local_file = obs_data_get_bool(s, "is_local_file");

	return !is_local_file;
}

void OBSBasic::UpdateContextBarDeferred(bool force)
{
	QMetaObject::invokeMethod(this, &OBSBasic::UpdateContextBar, Qt::QueuedConnection, force);
}

void OBSBasic::SourceToolBarActionsSetEnabled()
{
	bool enable = false;
	bool disableProps = false;

	OBSSceneItem item = GetCurrentSceneItem();

	if (item) {
		OBSSource source = obs_sceneitem_get_source(item);
		disableProps = !obs_source_configurable(source);

		enable = true;
	}

	if (disableProps) {
		ui->actionSourceProperties->setEnabled(false);
	} else {
		ui->actionSourceProperties->setEnabled(enable);
	}

	ui->actionRemoveSource->setEnabled(enable);
	ui->actionSourceUp->setEnabled(enable);
	ui->actionSourceDown->setEnabled(enable);

	RefreshToolBarStyling(ui->sourcesToolbar);
}

std::optional<QWidget *> OBSBasic::createContextBarWidget(obs_source_t *source)
{
	uint32_t flags = obs_source_get_output_flags(source);
	const char *id = obs_source_get_unversioned_id(source);

	if (obs_source_load_state(id) != OBS_MODULE_ENABLED) {
		return std::nullopt;
	}

	if (flags & OBS_SOURCE_CONTROLLABLE_MEDIA) {
		if (!is_network_media_source(source, id)) {
			MediaControls *contextBarWidget = new MediaControls(ui->emptySpace);
			contextBarWidget->SetSource(source);
			return contextBarWidget;
		}
	} else if (strcmp(id, "browser_source") == 0) {
		BrowserToolbar *contextBarWidget = new BrowserToolbar(ui->emptySpace, source);
		return contextBarWidget;

	} else if (strcmp(id, "wasapi_input_capture") == 0 || strcmp(id, "wasapi_output_capture") == 0 ||
		   strcmp(id, "coreaudio_input_capture") == 0 || strcmp(id, "coreaudio_output_capture") == 0 ||
		   strcmp(id, "pulse_input_capture") == 0 || strcmp(id, "pulse_output_capture") == 0 ||
		   strcmp(id, "alsa_input_capture") == 0) {
		AudioCaptureToolbar *contextBarWidget = new AudioCaptureToolbar(ui->emptySpace, source);
		contextBarWidget->Init();
		return contextBarWidget;

	} else if (strcmp(id, "wasapi_process_output_capture") == 0) {
		ApplicationAudioCaptureToolbar *contextBarWidget =
			new ApplicationAudioCaptureToolbar(ui->emptySpace, source);
		contextBarWidget->Init();
		return contextBarWidget;

	} else if (strcmp(id, "window_capture") == 0 || strcmp(id, "xcomposite_input") == 0) {
		WindowCaptureToolbar *contextBarWidget = new WindowCaptureToolbar(ui->emptySpace, source);
		contextBarWidget->Init();
		return contextBarWidget;

	} else if (strcmp(id, "monitor_capture") == 0 || strcmp(id, "display_capture") == 0 ||
		   strcmp(id, "xshm_input") == 0) {
		DisplayCaptureToolbar *contextBarWidget = new DisplayCaptureToolbar(ui->emptySpace, source);
		contextBarWidget->Init();
		return contextBarWidget;

	} else if (strcmp(id, "dshow_input") == 0) {
		DeviceCaptureToolbar *contextBarWidget = new DeviceCaptureToolbar(ui->emptySpace, source);
		return contextBarWidget;

	} else if (strcmp(id, "game_capture") == 0) {
		GameCaptureToolbar *contextBarWidget = new GameCaptureToolbar(ui->emptySpace, source);
		return contextBarWidget;

	} else if (strcmp(id, "image_source") == 0) {
		ImageSourceToolbar *contextBarWidget = new ImageSourceToolbar(ui->emptySpace, source);
		return contextBarWidget;

	} else if (strcmp(id, "color_source") == 0) {
		ColorSourceToolbar *contextBarWidget = new ColorSourceToolbar(ui->emptySpace, source);
		return contextBarWidget;

	} else if (strcmp(id, "text_ft2_source") == 0 || strcmp(id, "text_gdiplus") == 0) {
		TextSourceToolbar *contextBarWidget = new TextSourceToolbar(ui->emptySpace, source);
		return contextBarWidget;
	}
	return std::nullopt;
}

/* The "Enhance" toggle next to Effects: only for cameras. */
void OBSBasic::CoalUpdateEnhanceButton(obs_source_t *source)
{
	auto *btn = ui->contextContainer->findChild<QPushButton *>(QStringLiteral("coalEnhanceButton"));
	if (!btn) {
		auto *row = qobject_cast<QHBoxLayout *>(ui->sourceFiltersButton->parentWidget()
								? ui->sourceFiltersButton->parentWidget()->layout()
								: nullptr);
		if (!row)
			return;
		btn = new QPushButton(ui->sourceFiltersButton->parentWidget());
		btn->setObjectName(QStringLiteral("coalEnhanceButton"));
		btn->setCheckable(true);
		btn->setCursor(Qt::PointingHandCursor);
		btn->setToolTip(QStringLiteral("Enhance: measures your camera and cleans up grain, lifts a dark picture, fixes a "
					       "slight color tint and sharpens. A picture that already looks good is left almost "
					       "alone. Fine-tune it in Effects, or ask Coaly."));
		btn->setStyleSheet(QStringLiteral(
			"QPushButton#coalEnhanceButton { padding: 2px 10px; }"
			"QPushButton#coalEnhanceButton:checked { color: #FF8A3D; border: 1px solid #FF6A1A; }"));
		row->insertWidget(row->indexOf(ui->sourceFiltersButton) + 1, btn);
		connect(btn, &QPushButton::clicked, this, [this, btn](bool on) {
			OBSSceneItem item = GetCurrentSceneItem();
			obs_source_t *src = item ? obs_sceneitem_get_source(item) : nullptr;
			if (!src || !CoalSetEnhance(src, on, -1.0))
				btn->setChecked(false);
			btn->setText(btn->isChecked() ? QStringLiteral("Enhanced") : QStringLiteral("Enhance"));
		});
	}
	const bool camera = CoalIsCameraSource(source);
	btn->setVisible(camera);
	if (camera) {
		const bool on = CoalEnhanceOn(source);
		btn->setChecked(on);
		btn->setText(on ? QStringLiteral("Enhanced") : QStringLiteral("Enhance"));
	}
}

void OBSBasic::UpdateContextBar(bool force)
{
	SourceToolBarActionsSetEnabled();

	if (!ui->contextContainer->isVisible() && !force) {
		return;
	}

	OBSSceneItem item = GetCurrentSceneItem();

	if (item) {
		obs_source_t *source = obs_sceneitem_get_source(item);

		bool updateNeeded = true;
		QLayoutItem *la = ui->emptySpace->layout()->itemAt(0);
		if (la) {
			if (SourceToolbar *toolbar = dynamic_cast<SourceToolbar *>(la->widget())) {
				if (toolbar->GetSource() == source) {
					updateNeeded = false;
				}
			} else if (MediaControls *toolbar = dynamic_cast<MediaControls *>(la->widget())) {
				if (toolbar->GetSource() == source) {
					updateNeeded = false;
				}
			}
		}

		const char *id = obs_source_get_unversioned_id(source);
		uint32_t flags = obs_source_get_output_flags(source);
		ui->sourceInteractButton->setVisible(flags & OBS_SOURCE_INTERACTION);
		ui->sourceInteractButton->setToolTip(QStringLiteral(
			"Open this web page so you can click, scroll and type in it (log in, press its buttons)"));
		ui->sourceFiltersButton->setToolTip((flags & OBS_SOURCE_VIDEO)
							    ? QStringLiteral("Visual effects for this layer")
							    : QStringLiteral("Audio effects for this layer"));
		ui->sourcePropertiesButton->setToolTip(QStringLiteral("This layer's settings"));

		if (contextBarSize >= ContextBarSize_Reduced && (updateNeeded || force)) {
			ClearContextBar();
			std::optional<QWidget *> contextBarWidget = createContextBarWidget(source);
			if (contextBarWidget.has_value()) {
				ui->emptySpace->layout()->addWidget(contextBarWidget.value());
			}
		} else if (contextBarSize == ContextBarSize_Minimized) {
			ClearContextBar();
		}

		QIcon icon;

		if (strcmp(id, "scene") == 0) {
			icon = GetSceneIcon();
		} else if (strcmp(id, "group") == 0) {
			icon = GetGroupIcon();
		} else {
			icon = GetSourceIcon(id);
		}

		QPixmap pixmap = icon.pixmap(QSize(16, 16));
		ui->contextSourceIcon->setPixmap(pixmap);
		ui->contextSourceIconSpacer->hide();
		ui->contextSourceIcon->show();

		const char *name = obs_source_get_name(source);
		ui->contextSourceLabel->setText(name);

		ui->sourceFiltersButton->setEnabled(true);
		ui->sourcePropertiesButton->setEnabled(obs_source_configurable(source));
		CoalUpdateEnhanceButton(source);
	} else {
		CoalUpdateEnhanceButton(nullptr);
		ClearContextBar();
		ui->contextSourceIcon->hide();
		ui->contextSourceIconSpacer->show();
		ui->contextSourceLabel->setText(QTStr("ContextBar.NoSelectedSource"));

		ui->sourceFiltersButton->setEnabled(false);
		ui->sourcePropertiesButton->setEnabled(false);
		ui->sourceInteractButton->setVisible(false);
	}

	if (contextBarSize == ContextBarSize_Normal) {
		// Coal: plain words. "Use page" only shows on web-page layers.
		ui->sourcePropertiesButton->setText(QStringLiteral("Settings"));
		ui->sourceFiltersButton->setText(QStringLiteral("Effects"));
		ui->sourceInteractButton->setText(QStringLiteral("Use page"));
	} else {
		ui->sourcePropertiesButton->setText("");
		ui->sourceFiltersButton->setText("");
		ui->sourceInteractButton->setText("");
	}
}

void OBSBasic::ShowContextBar()
{
	on_toggleContextBar_toggled(true);
	ui->toggleContextBar->setChecked(true);
}

void OBSBasic::HideContextBar()
{
	on_toggleContextBar_toggled(false);
	ui->toggleContextBar->setChecked(false);
}

void OBSBasic::on_toggleContextBar_toggled(bool visible)
{
	config_set_bool(App()->GetUserConfig(), "BasicWindow", "ShowContextToolbars", visible);
	this->ui->contextContainer->setVisible(visible);
	UpdateContextBar(true);
}
