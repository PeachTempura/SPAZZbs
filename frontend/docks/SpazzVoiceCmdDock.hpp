#pragma once

/* SPAZZbs: Voice Commands. Say a phrase you've set ("I have to let Bear
 * outside") and SPAZZbs does something (go to the BRB scene). Speech is
 * recognised on this PC by whisper.cpp; nothing is sent anywhere. */

#include "OBSDock.hpp"

#include <obs.hpp>
#include <obs-frontend-api.h>

#include <QDateTime>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <memory>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QNetworkAccessManager;
class QNetworkReply;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSlider;
class QTimer;
class SpazzListenCore;

class SpazzVoiceCmdDock : public OBSDock {
	Q_OBJECT

public:
	explicit SpazzVoiceCmdDock(QWidget *parent = nullptr);
	~SpazzVoiceCmdDock() override;

private:
	enum Action {
		SwitchScene = 0,
		GoBack,
		ShowSource,
		HideSource,
		MuteSource,
		UnmuteSource,
		StartRecording,
		StopRecording,
		SaveReplay,
		ActionCount
	};

	struct Command {
		bool on = true;
		QStringList phrases;
		int action = SwitchScene;
		QString target;
		qint64 lastFired = 0;
	};

	static void OnEvent(enum obs_frontend_event event, void *data);
	static void OnAudio(void *param, obs_source_t *source, const struct audio_data *audio, bool muted);

	/* commands */
	void LoadCommands();
	void SaveCommands();
	void RefreshList();
	void ShowCommand(int row);
	void EditorChanged();
	void FillTargets();
	QString Describe(const Command &c) const;
	int BestMatch(const QString &text, double *score) const;
	void Heard(const QString &text);
	void Run(Command &c);
	void UpdatePrompt();

	/* listening */
	QString ModelPath() const;
	void UpdateModelState();
	void Download();
	void SetOn(bool on);
	void StartListening();
	void StopListening();
	void RefreshSources();

	std::vector<Command> commands;

	QPushButton *power = nullptr;
	QComboBox *mic = nullptr;
	QComboBox *model = nullptr;
	QLabel *modelState = nullptr;
	QPushButton *download = nullptr;
	QProgressBar *progress = nullptr;
	QProgressBar *meter = nullptr;
	QLabel *heard = nullptr;
	QLabel *did = nullptr;
	QListWidget *list = nullptr;
	QCheckBox *cmdOn = nullptr;
	QPlainTextEdit *phrases = nullptr;
	QComboBox *action = nullptr;
	QComboBox *target = nullptr;
	QLabel *targetLabel = nullptr;
	QSlider *strict = nullptr;
	QLabel *strictVal = nullptr;
	QLineEdit *test = nullptr;
	QLabel *testResult = nullptr;
	QTimer *meterTimer = nullptr;

	QNetworkAccessManager *net = nullptr;
	QPointer<QNetworkReply> reply;

	std::shared_ptr<SpazzListenCore> core;
	OBSSource listening; /* the mic we're hooked into */
	bool loading = false;
	bool syncing = false;
	bool exiting = false;

	/* "go back": only undoes a move a voice command made */
	QString movedTo, cameFrom;
};
