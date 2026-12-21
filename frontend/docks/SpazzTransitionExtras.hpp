#pragma once

/* SPAZZbs: the bottom of the Scene Transitions dock.
 *
 * "More transition settings" folds open to show the current transition's
 * own settings right there (stinger file, SPAZZ Stinger style and words,
 * colours...), and a picker for the transition that plays when switching
 * INTO the current scene. That uses OBS's per-scene Transition Override, so
 * every scene can have its own stinger. */

#include <obs.hpp>
#include <obs-frontend-api.h>

#include <QWidget>
#include <string>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QVBoxLayout;
class OBSPropertiesView;

class SpazzTransitionExtras : public QWidget {
public:
	explicit SpazzTransitionExtras(QWidget *parent);
	~SpazzTransitionExtras() override;

private:
	static void OnEvent(enum obs_frontend_event event, void *data);

	void SetOpen(bool open);
	void RefreshSettings(bool force);
	void RefreshScene();
	void UpdateDurationEnabled();
	OBSSource CurrentScene() const;

	QPushButton *toggle = nullptr;
	QWidget *body = nullptr;

	QLabel *settingsTitle = nullptr;
	QVBoxLayout *settingsLayout = nullptr;
	OBSPropertiesView *view = nullptr;
	QLabel *noSettings = nullptr;
	QPushButton *studioButton = nullptr;
	std::string shownUuid;

	QLabel *sceneTitle = nullptr;
	QComboBox *sceneTransition = nullptr;
	QSpinBox *sceneDuration = nullptr;
	QLabel *fixedNote = nullptr;
	bool filling = false;
	bool shuttingDown = false;
};
