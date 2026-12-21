#include "SpazzTransitionExtras.hpp"

#include <OBSApp.hpp>
#include <dialogs/SpazzStingerStudio.hpp>
#include <properties-view.hpp>
#include <qt-wrappers.hpp>

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <cstring>

static const char *kSection = "SpazzTransitions";

SpazzTransitionExtras::SpazzTransitionExtras(QWidget *parent) : QWidget(parent)
{
	QVBoxLayout *root = new QVBoxLayout(this);
	root->setContentsMargins(0, 4, 0, 0);
	root->setSpacing(4);

	toggle = new QPushButton(this);
	toggle->setCheckable(true);
	toggle->setFlat(true);
	toggle->setStyleSheet("QPushButton { text-align: left; padding: 4px 6px; border-radius: 0px; }");
	root->addWidget(toggle);

	body = new QWidget(this);
	QVBoxLayout *bl = new QVBoxLayout(body);
	bl->setContentsMargins(0, 0, 0, 0);
	bl->setSpacing(6);
	root->addWidget(body);

	/* ---- this scene's own transition ---- */
	sceneTitle = new QLabel(body);
	sceneTitle->setWordWrap(true);
	sceneTitle->setStyleSheet("font-weight: bold;");
	sceneTitle->setToolTip(QTStr("SpazzTrExtras.SceneTip"));
	bl->addWidget(sceneTitle);

	QHBoxLayout *sl = new QHBoxLayout();
	sl->setSpacing(4);
	sceneTransition = new QComboBox(body);
	sceneTransition->setToolTip(QTStr("SpazzTrExtras.SceneTip"));
	sceneTransition->setMinimumWidth(120);
	sceneDuration = new QSpinBox(body);
	sceneDuration->setRange(50, 20000);
	sceneDuration->setSingleStep(50);
	sceneDuration->setSuffix(" ms");
	sl->addWidget(sceneTransition, 1);
	sl->addWidget(sceneDuration);
	bl->addLayout(sl);

	fixedNote = new QLabel(QTStr("SpazzTrExtras.Fixed"), body);
	fixedNote->setStyleSheet("color: palette(mid);");
	bl->addWidget(fixedNote);

	QPushButton *addButton = new QPushButton(QTStr("SpazzTrExtras.Add"), body);
	bl->addWidget(addButton);

	QFrame *line = new QFrame(body);
	line->setFrameShape(QFrame::HLine);
	line->setFrameShadow(QFrame::Sunken);
	bl->addWidget(line);

	/* ---- the current transition's own settings ---- */
	settingsTitle = new QLabel(body);
	settingsTitle->setWordWrap(true);
	settingsTitle->setStyleSheet("font-weight: bold;");
	bl->addWidget(settingsTitle);

	studioButton = new QPushButton(QTStr("SpazzTrExtras.OpenStudio"), body);
	bl->addWidget(studioButton);

	noSettings = new QLabel(QTStr("SpazzTrExtras.NoSettings"), body);
	noSettings->setWordWrap(true);
	bl->addWidget(noSettings);

	settingsLayout = new QVBoxLayout();
	settingsLayout->setContentsMargins(0, 0, 0, 0);
	bl->addLayout(settingsLayout, 1);

	connect(toggle, &QPushButton::toggled, this, [this](bool on) { SetOpen(on); });

	connect(sceneTransition, &QComboBox::currentIndexChanged, this, [this]() {
		if (filling) {
			return;
		}
		OBSSource scene = CurrentScene();
		if (!scene) {
			return;
		}
		OBSDataAutoRelease data = obs_source_get_private_settings(scene);
		obs_data_set_string(data, "transition", QT_TO_UTF8(sceneTransition->currentData().toString()));
		UpdateDurationEnabled();
	});
	connect(sceneDuration, &QSpinBox::valueChanged, this, [this](int ms) {
		if (filling) {
			return;
		}
		OBSSource scene = CurrentScene();
		if (!scene) {
			return;
		}
		OBSDataAutoRelease data = obs_source_get_private_settings(scene);
		obs_data_set_int(data, "transition_duration", ms);
	});

	/* the dock's own + button already has every stinger preset in it */
	connect(addButton, &QPushButton::clicked, this, [this]() {
		QPushButton *add = window()->findChild<QPushButton *>("transitionAdd");
		if (add) {
			add->click();
		}
	});
	connect(studioButton, &QPushButton::clicked, this, [this]() {
		SpazzStingerStudio::Open(window(), QString::fromStdString(shownUuid));
	});

	obs_frontend_add_event_callback(OnEvent, this);

	const bool open = config_get_bool(App()->GetUserConfig(), kSection, "MoreOpen");
	toggle->blockSignals(true);
	toggle->setChecked(open);
	toggle->blockSignals(false);
	SetOpen(open);
}

SpazzTransitionExtras::~SpazzTransitionExtras()
{
	obs_frontend_remove_event_callback(OnEvent, this);
}

void SpazzTransitionExtras::OnEvent(enum obs_frontend_event event, void *data)
{
	SpazzTransitionExtras *self = static_cast<SpazzTransitionExtras *>(data);
	QPointer<SpazzTransitionExtras> guard(self);

	switch (event) {
	case OBS_FRONTEND_EVENT_EXIT:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		/* the transitions are about to go away; drop the settings view */
		self->shuttingDown = event == OBS_FRONTEND_EVENT_EXIT;
		if (self->view) {
			self->view->deleteLater();
			self->view = nullptr;
		}
		self->shownUuid.clear();
		break;
	case OBS_FRONTEND_EVENT_TRANSITION_CHANGED:
	case OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED:
		QMetaObject::invokeMethod(
			self,
			[guard, event]() {
				if (!guard || guard->shuttingDown) {
					return;
				}
				guard->RefreshSettings(event == OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED);
				guard->RefreshScene();
			},
			Qt::QueuedConnection);
		break;
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
	case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
	case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
	case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		QMetaObject::invokeMethod(
			self,
			[guard]() {
				if (!guard || guard->shuttingDown) {
					return;
				}
				guard->RefreshScene();
				guard->RefreshSettings(false);
			},
			Qt::QueuedConnection);
		break;
	default:
		break;
	}
}

void SpazzTransitionExtras::SetOpen(bool open)
{
	toggle->setText(QString::fromUtf8(open ? "\xE2\x96\xBE  " : "\xE2\x96\xB8  ") + QTStr("SpazzTrExtras.More"));
	body->setVisible(open);
	config_set_bool(App()->GetUserConfig(), kSection, "MoreOpen", open);
	if (open) {
		RefreshScene();
		RefreshSettings(true);
	}
}

OBSSource SpazzTransitionExtras::CurrentScene() const
{
	obs_source_t *scene = obs_frontend_preview_program_mode_active() ? obs_frontend_get_current_preview_scene()
									  : obs_frontend_get_current_scene();
	OBSSource out = scene;
	obs_source_release(scene);
	return out;
}

void SpazzTransitionExtras::RefreshSettings(bool force)
{
	if (!toggle->isChecked()) {
		return;
	}
	OBSSourceAutoRelease tr = obs_frontend_get_current_transition();
	const std::string uuid = tr ? obs_source_get_uuid(tr) : "";
	if (!force && uuid == shownUuid && (view || !tr)) {
		return;
	}
	shownUuid = uuid;

	if (view) {
		view->deleteLater();
		view = nullptr;
	}

	if (!tr) {
		settingsTitle->setText(QString());
		studioButton->setVisible(false);
		noSettings->setVisible(false);
		return;
	}

	settingsTitle->setText(QTStr("SpazzTrExtras.SettingsFor").arg(QT_UTF8(obs_source_get_name(tr))));
	studioButton->setVisible(strcmp(obs_source_get_unversioned_id(tr), "spazz_stinger") == 0);

	if (!obs_source_configurable(tr)) {
		noSettings->setVisible(true);
		return;
	}
	noSettings->setVisible(false);

	OBSDataAutoRelease settings = obs_source_get_settings(tr);
	view = new OBSPropertiesView(settings.Get(), tr.Get(), (PropertiesReloadCallback)obs_source_properties,
				     (PropertiesUpdateCallback) nullptr, (PropertiesVisualUpdateCb)obs_source_update);
	view->setMinimumHeight(300);
	settingsLayout->addWidget(view, 1);
}

void SpazzTransitionExtras::RefreshScene()
{
	if (!toggle->isChecked()) {
		return;
	}
	OBSSource scene = CurrentScene();

	filling = true;
	sceneTransition->clear();
	sceneTransition->addItem(QTStr("SpazzTrExtras.UseMain"), QString());

	struct obs_frontend_source_list list = {};
	obs_frontend_get_transitions(&list);
	for (size_t i = 0; i < list.sources.num; i++) {
		const char *name = obs_source_get_name(list.sources.array[i]);
		sceneTransition->addItem(QT_UTF8(name), QT_UTF8(name));
	}
	obs_frontend_source_list_free(&list);

	if (!scene) {
		sceneTitle->setText(QTStr("SpazzTrExtras.NoScene"));
		sceneTransition->setEnabled(false);
		sceneDuration->setEnabled(false);
		fixedNote->setVisible(false);
		filling = false;
		return;
	}

	sceneTitle->setText(QTStr("SpazzTrExtras.SceneFor").arg(QT_UTF8(obs_source_get_name(scene))));
	sceneTransition->setEnabled(true);

	OBSDataAutoRelease data = obs_source_get_private_settings(scene);
	obs_data_set_default_int(data, "transition_duration", 300);
	const QString cur = QT_UTF8(obs_data_get_string(data, "transition"));
	int idx = cur.isEmpty() ? 0 : sceneTransition->findData(cur);
	sceneTransition->setCurrentIndex(idx < 0 ? 0 : idx);
	sceneDuration->setValue((int)obs_data_get_int(data, "transition_duration"));
	filling = false;

	UpdateDurationEnabled();
}

void SpazzTransitionExtras::UpdateDurationEnabled()
{
	const QString name = sceneTransition->currentData().toString();
	bool fixed = false;
	if (!name.isEmpty()) {
		struct obs_frontend_source_list list = {};
		obs_frontend_get_transitions(&list);
		for (size_t i = 0; i < list.sources.num; i++) {
			obs_source_t *tr = list.sources.array[i];
			if (name == QT_UTF8(obs_source_get_name(tr))) {
				fixed = obs_transition_fixed(tr);
			}
		}
		obs_frontend_source_list_free(&list);
	}
	sceneDuration->setEnabled(!name.isEmpty() && !fixed);
	fixedNote->setVisible(fixed);
}
