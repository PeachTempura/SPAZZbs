#pragma once

/* SPAZZbs: Audio Overlays. Puts a broadcaster voice style (the SPAZZ Voice
 * Style filter) on your mic, so viewers hear it: big on/off, a button per
 * style, a few sliders, and "let me hear it" monitoring. */

#include "OBSDock.hpp"

#include <obs.hpp>
#include <obs-frontend-api.h>

#include <QString>
#include <vector>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QGridLayout;
class QLabel;
class QPushButton;
class QSlider;

class SpazzVoiceDock : public OBSDock {
	Q_OBJECT

public:
	explicit SpazzVoiceDock(QWidget *parent = nullptr);
	~SpazzVoiceDock() override;

private:
	struct Style {
		QString id, name, about;
	};

	static void OnEvent(enum obs_frontend_event event, void *data);
	static void OnSourceSignal(void *data, calldata_t *cd);

	void LoadStyles();
	void RefreshSources();
	void SourceChanged();
	OBSSource Mic() const;
	OBSSource Filter(bool create);
	void PushSettings();
	void SyncFromFilter();
	void UpdateLook();
	void SetOn(bool on);
	void SetMonitor(bool on);

	std::vector<Style> styles;
	QString style;

	QComboBox *mic = nullptr;
	QPushButton *power = nullptr;
	QButtonGroup *group = nullptr;
	QGridLayout *grid = nullptr;
	QLabel *about = nullptr;
	QLabel *missing = nullptr;
	QSlider *amount = nullptr, *space = nullptr, *extras = nullptr, *volume = nullptr;
	QLabel *amountVal = nullptr, *spaceVal = nullptr, *extrasVal = nullptr, *volumeVal = nullptr;
	QCheckBox *monitor = nullptr;

	bool syncing = false;
	bool refreshQueued = false;
	bool exiting = false;
};
