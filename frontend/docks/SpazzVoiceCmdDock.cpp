#include "SpazzVoiceCmdDock.hpp"

#include <OBSApp.hpp>
#include <qt-wrappers.hpp>
#include <utility/SpazzListenCore.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTimer>
#include <QVBoxLayout>

#include <QCoreApplication>

#include <algorithm>
#include <cstring>
#include <thread>

#include "moc_SpazzVoiceCmdDock.cpp"

static const char *kSection = "SpazzVoiceCmd";
static const qint64 kCooldownMs = 4000;

struct ModelInfo {
	const char *key, *file, *label;
};
static const ModelInfo kModels[] = {
	{"base", "ggml-base.en.bin", "SpazzVoiceCmd.ModelAccurate"},
	{"tiny", "ggml-tiny.en.bin", "SpazzVoiceCmd.ModelFast"},
};

static config_t *Cfg()
{
	return App()->GetUserConfig();
}

static const char *ActionKey(int a)
{
	static const char *keys[] = {"SpazzVoiceCmd.Act.Scene",  "SpazzVoiceCmd.Act.Back",   "SpazzVoiceCmd.Act.Show",
				     "SpazzVoiceCmd.Act.Hide",   "SpazzVoiceCmd.Act.Mute",   "SpazzVoiceCmd.Act.Unmute",
				     "SpazzVoiceCmd.Act.RecOn",  "SpazzVoiceCmd.Act.RecOff", "SpazzVoiceCmd.Act.Replay"};
	return a >= 0 && a < (int)(sizeof(keys) / sizeof(keys[0])) ? keys[a] : keys[0];
}

/* ------------------------------------------------------------------ */

SpazzVoiceCmdDock::SpazzVoiceCmdDock(QWidget *parent) : OBSDock(parent)
{
	setObjectName("spazzVoiceCmdDock");
	setWindowTitle(QTStr("SpazzVoiceCmd.DockTitle"));
	setMinimumWidth(260);

	config_set_default_int(Cfg(), kSection, "Strict", 80);
	config_set_default_string(Cfg(), kSection, "Model", "base");

	QScrollArea *scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	QWidget *body = new QWidget(scroll);
	scroll->setWidget(body);
	setWidget(scroll);
	body->setStyleSheet("QPushButton, QLineEdit, QPlainTextEdit, QComboBox, QListWidget, QProgressBar { border-radius: 0px; }"
			    "QPushButton { padding: 5px 8px; }"
			    "QPushButton#spazzVoiceCmdPower { font-weight: bold; padding: 10px; }"
			    "QPushButton#spazzVoiceCmdPower:checked { background: #15803d; color: white; border: 1px solid #4ade80; }");

	QVBoxLayout *v = new QVBoxLayout(body);
	v->setContentsMargins(8, 8, 8, 8);
	v->setSpacing(8);

	power = new QPushButton(body);
	power->setObjectName("spazzVoiceCmdPower");
	power->setCheckable(true);
	v->addWidget(power);

	QGridLayout *g = new QGridLayout();
	g->setHorizontalSpacing(6);
	g->addWidget(new QLabel(QTStr("SpazzVoiceCmd.Mic"), body), 0, 0);
	mic = new QComboBox(body);
	g->addWidget(mic, 0, 1, 1, 2);
	g->addWidget(new QLabel(QTStr("SpazzVoiceCmd.Model"), body), 1, 0);
	model = new QComboBox(body);
	for (const ModelInfo &m : kModels)
		model->addItem(QTStr(m.label), QString(m.key));
	model->setCurrentIndex(std::max(0, model->findData(QT_UTF8(config_get_string(Cfg(), kSection, "Model")))));
	g->addWidget(model, 1, 1);
	download = new QPushButton(QTStr("SpazzVoiceCmd.Download"), body);
	g->addWidget(download, 1, 2);
	g->setColumnStretch(1, 1);
	v->addLayout(g);

	modelState = new QLabel(body);
	modelState->setWordWrap(true);
	v->addWidget(modelState);
	progress = new QProgressBar(body);
	progress->setVisible(false);
	v->addWidget(progress);

	/* what it heard */
	meter = new QProgressBar(body);
	meter->setRange(0, 100);
	meter->setTextVisible(false);
	meter->setMaximumHeight(6);
	v->addWidget(meter);
	heard = new QLabel(QTStr("SpazzVoiceCmd.HeardNothing"), body);
	heard->setWordWrap(true);
	v->addWidget(heard);
	did = new QLabel(body);
	did->setWordWrap(true);
	did->setStyleSheet("color: #4ade80; font-weight: bold;");
	v->addWidget(did);

	/* the commands */
	QLabel *cmdTitle = new QLabel(QTStr("SpazzVoiceCmd.Commands"), body);
	cmdTitle->setStyleSheet("font-weight: bold;");
	v->addWidget(cmdTitle);
	list = new QListWidget(body);
	list->setMinimumHeight(90);
	v->addWidget(list);
	QHBoxLayout *lb = new QHBoxLayout();
	QPushButton *add = new QPushButton(QTStr("SpazzVoiceCmd.Add"), body);
	QPushButton *remove = new QPushButton(QTStr("SpazzVoiceCmd.Remove"), body);
	lb->addWidget(add);
	lb->addWidget(remove);
	lb->addStretch(1);
	v->addLayout(lb);

	cmdOn = new QCheckBox(QTStr("SpazzVoiceCmd.CmdOn"), body);
	v->addWidget(cmdOn);
	v->addWidget(new QLabel(QTStr("SpazzVoiceCmd.SayAny"), body));
	phrases = new QPlainTextEdit(body);
	phrases->setPlaceholderText(QTStr("SpazzVoiceCmd.SayPlaceholder"));
	phrases->setMaximumHeight(80);
	v->addWidget(phrases);
	QGridLayout *ag = new QGridLayout();
	ag->addWidget(new QLabel(QTStr("SpazzVoiceCmd.Then"), body), 0, 0);
	action = new QComboBox(body);
	for (int a = 0; a < ActionCount; a++)
		action->addItem(QTStr(ActionKey(a)), a);
	ag->addWidget(action, 0, 1);
	targetLabel = new QLabel(body);
	ag->addWidget(targetLabel, 1, 0);
	target = new QComboBox(body);
	ag->addWidget(target, 1, 1);
	ag->setColumnStretch(1, 1);
	v->addLayout(ag);

	/* how picky */
	QHBoxLayout *sr = new QHBoxLayout();
	sr->addWidget(new QLabel(QTStr("SpazzVoiceCmd.Strict"), body));
	strict = new QSlider(Qt::Horizontal, body);
	strict->setRange(60, 95);
	strict->setValue((int)config_get_int(Cfg(), kSection, "Strict"));
	strict->setToolTip(QTStr("SpazzVoiceCmd.StrictTip"));
	sr->addWidget(strict, 1);
	strictVal = new QLabel(body);
	strictVal->setMinimumWidth(40);
	sr->addWidget(strictVal);
	v->addLayout(sr);

	/* try a sentence without talking */
	test = new QLineEdit(body);
	test->setPlaceholderText(QTStr("SpazzVoiceCmd.TestPlaceholder"));
	v->addWidget(test);
	testResult = new QLabel(body);
	testResult->setWordWrap(true);
	v->addWidget(testResult);

	QLabel *note = new QLabel(QTStr("SpazzVoiceCmd.Note"), body);
	note->setWordWrap(true);
	note->setStyleSheet("color: palette(mid);");
	v->addWidget(note);
	v->addStretch(1);

	net = new QNetworkAccessManager(this);
	meterTimer = new QTimer(this);
	meterTimer->setInterval(60);
	connect(meterTimer, &QTimer::timeout, this, [this]() {
		meter->setValue(core ? (int)(core->Level() * 100.0f) : 0);
	});

	LoadCommands();
	RefreshList();
	strictVal->setText(QString("%1 %").arg(strict->value()));

	connect(power, &QPushButton::toggled, this, [this](bool on) {
		power->setText(on ? QTStr("SpazzVoiceCmd.On") : QTStr("SpazzVoiceCmd.Off"));
		if (!syncing)
			SetOn(on);
	});
	connect(mic, &QComboBox::currentIndexChanged, this, [this]() {
		if (syncing)
			return;
		config_set_string(Cfg(), kSection, "Source", QT_TO_UTF8(mic->currentData().toString()));
		if (power->isChecked()) {
			StopListening();
			StartListening();
		}
	});
	connect(model, &QComboBox::currentIndexChanged, this, [this]() {
		config_set_string(Cfg(), kSection, "Model", QT_TO_UTF8(model->currentData().toString()));
		if (core)
			core->UnloadModel();
		UpdateModelState();
		if (power->isChecked()) {
			StopListening();
			StartListening();
		}
	});
	connect(download, &QPushButton::clicked, this, [this]() { Download(); });

	connect(list, &QListWidget::currentRowChanged, this, [this](int row) { ShowCommand(row); });
	connect(add, &QPushButton::clicked, this, [this]() {
		Command c;
		commands.push_back(c);
		SaveCommands();
		RefreshList();
		list->setCurrentRow((int)commands.size() - 1);
		phrases->setFocus();
	});
	connect(remove, &QPushButton::clicked, this, [this]() {
		const int row = list->currentRow();
		if (row < 0 || row >= (int)commands.size())
			return;
		commands.erase(commands.begin() + row);
		SaveCommands();
		RefreshList();
		list->setCurrentRow(std::min(row, (int)commands.size() - 1));
	});
	connect(cmdOn, &QCheckBox::toggled, this, [this]() { EditorChanged(); });
	connect(phrases, &QPlainTextEdit::textChanged, this, [this]() { EditorChanged(); });
	connect(action, &QComboBox::currentIndexChanged, this, [this]() {
		if (syncing)
			return;
		FillTargets();
		EditorChanged();
	});
	connect(target, &QComboBox::currentIndexChanged, this, [this]() { EditorChanged(); });
	connect(strict, &QSlider::valueChanged, this, [this](int val) {
		strictVal->setText(QString("%1 %").arg(val));
		config_set_int(Cfg(), kSection, "Strict", val);
	});
	connect(test, &QLineEdit::textChanged, this, [this](const QString &t) {
		if (t.trimmed().isEmpty()) {
			testResult->clear();
			return;
		}
		double score = 0.0;
		const int idx = BestMatch(t, &score);
		if (idx < 0)
			testResult->setText(QTStr("SpazzVoiceCmd.TestNone").arg(qRound(score * 100)));
		else
			testResult->setText(QTStr("SpazzVoiceCmd.TestHit")
						    .arg(Describe(commands[(size_t)idx]))
						    .arg(qRound(score * 100)));
	});

	obs_frontend_add_event_callback(OnEvent, this);

	syncing = true;
	power->setChecked(config_get_bool(Cfg(), kSection, "On"));
	syncing = false;
	power->setText(power->isChecked() ? QTStr("SpazzVoiceCmd.On") : QTStr("SpazzVoiceCmd.Off"));
	UpdateModelState();
}

SpazzVoiceCmdDock::~SpazzVoiceCmdDock()
{
	obs_frontend_remove_event_callback(OnEvent, this);
	StopListening();
	if (reply)
		reply->abort();
}

/* ------------------------------------------------------------------ */
/* events                                                              */

void SpazzVoiceCmdDock::OnEvent(enum obs_frontend_event event, void *data)
{
	SpazzVoiceCmdDock *self = static_cast<SpazzVoiceCmdDock *>(data);
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		self->RefreshSources();
		self->FillTargets();
		if (self->power->isChecked())
			self->StartListening();
		break;
	case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
		self->FillTargets();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		self->StopListening();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		self->exiting = true;
		self->StopListening();
		break;
	default:
		break;
	}
}

/* audio thread: hand the mic's sound to the listener */
void SpazzVoiceCmdDock::OnAudio(void *param, obs_source_t *, const struct audio_data *audio, bool)
{
	SpazzListenCore *core = static_cast<SpazzListenCore *>(param);
	if (!audio || !audio->frames || !audio->data[0])
		return;
	thread_local std::vector<float> mono;
	mono.resize(audio->frames);
	const float *l = (const float *)audio->data[0];
	const float *r = audio->data[1] ? (const float *)audio->data[1] : nullptr;
	for (uint32_t i = 0; i < audio->frames; i++)
		mono[i] = r ? 0.5f * (l[i] + r[i]) : l[i];
	core->PushAudio(mono.data(), audio->frames, audio_output_get_sample_rate(obs_get_audio()));
}

/* ------------------------------------------------------------------ */
/* commands                                                            */

void SpazzVoiceCmdDock::LoadCommands()
{
	commands.clear();
	const char *json = config_get_string(Cfg(), kSection, "Commands");
	if (json && *json) {
		const QJsonArray arr = QJsonDocument::fromJson(QByteArray(json)).array();
		for (const QJsonValue &it : arr) {
			const QJsonObject o = it.toObject();
			Command c;
			c.on = o["on"].toBool(true);
			for (const QJsonValue &p : o["phrases"].toArray())
				c.phrases << p.toString();
			c.action = std::clamp(o["action"].toInt(), 0, (int)ActionCount - 1);
			c.target = o["target"].toString();
			commands.push_back(c);
		}
		return;
	}

	/* first time: the examples she asked for */
	Command brb;
	brb.phrases << "I have to let Bear outside" << "let Bear out" << "take Bear out";
	brb.action = SwitchScene;
	commands.push_back(brb);
	Command back;
	back.phrases << "I'm back" << "okay I'm back";
	back.action = GoBack;
	commands.push_back(back);
	SaveCommands();
}

void SpazzVoiceCmdDock::SaveCommands()
{
	QJsonArray arr;
	for (const Command &c : commands) {
		QJsonObject o;
		o["on"] = c.on;
		o["phrases"] = QJsonArray::fromStringList(c.phrases);
		o["action"] = c.action;
		o["target"] = c.target;
		arr.append(o);
	}
	config_set_string(Cfg(), kSection, "Commands", QJsonDocument(arr).toJson(QJsonDocument::Compact).constData());
	config_save_safe(Cfg(), "tmp", nullptr);
	UpdatePrompt();
}

QString SpazzVoiceCmdDock::Describe(const Command &c) const
{
	const QString say = c.phrases.isEmpty() ? QTStr("SpazzVoiceCmd.NoPhrase") : QString("\u201c%1\u201d").arg(c.phrases[0]);
	QString act = QTStr(ActionKey(c.action));
	if (c.action == SwitchScene || (c.action >= ShowSource && c.action <= UnmuteSource))
		act += QString(": %1").arg(c.target.isEmpty() ? QTStr("SpazzVoiceCmd.PickOne") : c.target);
	return QString("%1 \u2192 %2").arg(say, act);
}

void SpazzVoiceCmdDock::RefreshList()
{
	const int row = list->currentRow();
	syncing = true;
	list->clear();
	for (const Command &c : commands) {
		QListWidgetItem *it = new QListWidgetItem(Describe(c), list);
		if (!c.on)
			it->setForeground(palette().color(QPalette::Disabled, QPalette::Text));
	}
	syncing = false;
	if (!commands.empty())
		list->setCurrentRow(std::clamp(row, 0, (int)commands.size() - 1));
	else
		ShowCommand(-1);
}

void SpazzVoiceCmdDock::ShowCommand(int row)
{
	const bool ok = row >= 0 && row < (int)commands.size();
	syncing = true;
	cmdOn->setEnabled(ok);
	phrases->setEnabled(ok);
	action->setEnabled(ok);
	target->setEnabled(ok);
	if (ok) {
		const Command &c = commands[(size_t)row];
		cmdOn->setChecked(c.on);
		phrases->setPlainText(c.phrases.join("\n"));
		action->setCurrentIndex(c.action);
	} else {
		cmdOn->setChecked(false);
		phrases->clear();
	}
	syncing = false;
	FillTargets();
}

/* scenes or sources, depending on what the command does */
void SpazzVoiceCmdDock::FillTargets()
{
	const int row = list->currentRow();
	const int act = action->currentData().toInt();
	const bool needsScene = act == SwitchScene;
	const bool needsSource = act >= ShowSource && act <= UnmuteSource;
	targetLabel->setVisible(needsScene || needsSource);
	target->setVisible(needsScene || needsSource);
	targetLabel->setText(needsScene ? QTStr("SpazzVoiceCmd.TargetScene") : QTStr("SpazzVoiceCmd.TargetSource"));

	QString want = row >= 0 && row < (int)commands.size() ? commands[(size_t)row].target : QString();
	QStringList names;
	if (needsScene) {
		struct obs_frontend_source_list scenes = {};
		obs_frontend_get_scenes(&scenes);
		for (size_t i = 0; i < scenes.sources.num; i++)
			names << QT_UTF8(obs_source_get_name(scenes.sources.array[i]));
		obs_frontend_source_list_free(&scenes);
		/* a new BRB command picks the BRB scene by itself */
		if (want.isEmpty()) {
			for (const QString &n : names) {
				const QString l = n.toLower();
				if (l.contains("brb") || l.contains("be right back") || l.contains("break") ||
				    l.contains("away")) {
					want = n;
					break;
				}
			}
		}
	} else if (needsSource) {
		obs_enum_sources(
			[](void *param, obs_source_t *src) {
				QStringList *n = static_cast<QStringList *>(param);
				n->append(QT_UTF8(obs_source_get_name(src)));
				return true;
			},
			&names);
		names.sort(Qt::CaseInsensitive);
	}

	syncing = true;
	target->clear();
	target->addItem(QTStr("SpazzVoiceCmd.PickOne"), QString());
	for (const QString &n : names)
		target->addItem(n, n);
	const int idx = target->findData(want);
	target->setCurrentIndex(idx < 0 ? 0 : idx);
	syncing = false;

	/* keep an auto-picked BRB scene */
	if (row >= 0 && row < (int)commands.size() && (needsScene || needsSource) &&
	    commands[(size_t)row].target != target->currentData().toString() && !want.isEmpty() && idx >= 0) {
		commands[(size_t)row].target = want;
		SaveCommands();
		if (QListWidgetItem *it = list->item(row))
			it->setText(Describe(commands[(size_t)row]));
	}
}

void SpazzVoiceCmdDock::EditorChanged()
{
	if (syncing)
		return;
	const int row = list->currentRow();
	if (row < 0 || row >= (int)commands.size())
		return;
	Command &c = commands[(size_t)row];
	c.on = cmdOn->isChecked();
	c.phrases.clear();
	for (const QString &line : phrases->toPlainText().split('\n')) {
		const QString t = line.trimmed();
		if (!t.isEmpty())
			c.phrases << t;
	}
	c.action = action->currentData().toInt();
	c.target = !target->isHidden() ? target->currentData().toString() : QString();
	SaveCommands();
	if (QListWidgetItem *it = list->item(row)) {
		it->setText(Describe(c));
		it->setForeground(c.on ? palette().color(QPalette::Text)
				       : palette().color(QPalette::Disabled, QPalette::Text));
	}
}

int SpazzVoiceCmdDock::BestMatch(const QString &text, double *scoreOut) const
{
	const std::string heardText = text.toStdString();
	int best = -1;
	double bestScore = 0.0;
	for (size_t i = 0; i < commands.size(); i++) {
		if (!commands[i].on)
			continue;
		for (const QString &p : commands[i].phrases) {
			const double s = SpazzListenMatch::Score(heardText, p.toStdString());
			if (s > bestScore) {
				bestScore = s;
				best = (int)i;
			}
		}
	}
	if (scoreOut)
		*scoreOut = bestScore;
	return bestScore * 100.0 >= strict->value() ? best : -1;
}

void SpazzVoiceCmdDock::UpdatePrompt()
{
	if (!core)
		return;
	/* Hint only at names in your phrases (capitalised words past the
	 * first). Hinting at whole phrases makes it imagine them in noise. */
	QStringList names;
	std::vector<std::string> phraseList;
	for (const Command &c : commands) {
		if (!c.on)
			continue;
		for (const QString &p : c.phrases) {
			phraseList.push_back(p.toStdString());
			const QStringList words = p.split(' ', Qt::SkipEmptyParts);
			for (qsizetype i = 1; i < words.size(); i++) {
				const QString &w = words[i];
				if (w.size() > 2 && w[0].isUpper() && !w.startsWith("I'") && !names.contains(w))
					names << w;
			}
		}
	}
	core->SetPhrases(phraseList);
	core->SetPrompt(names.isEmpty() ? std::string() : (names.join(", ") + ".").toStdString());
}

void SpazzVoiceCmdDock::Heard(const QString &text)
{
	heard->setText(QTStr("SpazzVoiceCmd.HeardText").arg(text.toHtmlEscaped()));
	double score = 0.0;
	const int idx = BestMatch(text, &score);
	if (idx < 0)
		return;
	Command &c = commands[(size_t)idx];
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (now - c.lastFired < kCooldownMs)
		return;
	c.lastFired = now;
	Run(c);
}

void SpazzVoiceCmdDock::Run(Command &c)
{
	auto findSource = [](const QString &name) -> OBSSource {
		OBSSourceAutoRelease s = obs_get_source_by_name(QT_TO_UTF8(name));
		return s.Get();
	};
	const QString time = QTime::currentTime().toString("h:mm:ss");
	QString done;

	switch (c.action) {
	case SwitchScene: {
		OBSSource scene = findSource(c.target);
		if (!scene || !obs_source_is_scene(scene)) {
			done = QTStr("SpazzVoiceCmd.NoTarget");
			break;
		}
		OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
		if (cur && cur.Get() != scene.Get()) {
			cameFrom = QT_UTF8(obs_source_get_name(cur));
			movedTo = c.target;
		}
		obs_frontend_set_current_scene(scene);
		done = QTStr("SpazzVoiceCmd.DidScene").arg(c.target);
		break;
	}
	case GoBack: {
		OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
		const QString curName = cur ? QT_UTF8(obs_source_get_name(cur)) : QString();
		OBSSource back = cameFrom.isEmpty() ? OBSSource() : findSource(cameFrom);
		/* only undo a move a voice command made, so saying "I'm back"
		 * mid-stream never yanks you somewhere */
		if (!back || curName != movedTo) {
			done = QTStr("SpazzVoiceCmd.AlreadyBack");
			break;
		}
		obs_frontend_set_current_scene(back);
		done = QTStr("SpazzVoiceCmd.DidScene").arg(cameFrom);
		movedTo.clear();
		break;
	}
	case ShowSource:
	case HideSource: {
		OBSSourceAutoRelease cur = obs_frontend_get_current_scene();
		obs_scene_t *scene = cur ? obs_scene_from_source(cur) : nullptr;
		obs_sceneitem_t *item = scene ? obs_scene_find_source_recursive(scene, QT_TO_UTF8(c.target)) : nullptr;
		if (!item) {
			done = QTStr("SpazzVoiceCmd.NotInScene").arg(c.target);
			break;
		}
		obs_sceneitem_set_visible(item, c.action == ShowSource);
		done = QTStr(c.action == ShowSource ? "SpazzVoiceCmd.DidShow" : "SpazzVoiceCmd.DidHide").arg(c.target);
		break;
	}
	case MuteSource:
	case UnmuteSource: {
		OBSSource s = findSource(c.target);
		if (!s) {
			done = QTStr("SpazzVoiceCmd.NoTarget");
			break;
		}
		obs_source_set_muted(s, c.action == MuteSource);
		done = QTStr(c.action == MuteSource ? "SpazzVoiceCmd.DidMute" : "SpazzVoiceCmd.DidUnmute").arg(c.target);
		break;
	}
	case StartRecording:
		if (!obs_frontend_recording_active())
			obs_frontend_recording_start();
		done = QTStr("SpazzVoiceCmd.Act.RecOn");
		break;
	case StopRecording:
		if (obs_frontend_recording_active())
			obs_frontend_recording_stop();
		done = QTStr("SpazzVoiceCmd.Act.RecOff");
		break;
	case SaveReplay:
		if (obs_frontend_replay_buffer_active())
			obs_frontend_replay_buffer_save();
		done = QTStr("SpazzVoiceCmd.Act.Replay");
		break;
	default:
		break;
	}
	did->setText(QString("%1  %2").arg(time, done));
	blog(LOG_INFO, "[SPAZZ voice commands] %s", QT_TO_UTF8(done));
}

/* ------------------------------------------------------------------ */
/* the speech model                                                    */

QString SpazzVoiceCmdDock::ModelPath() const
{
	char path[512];
	if (GetAppConfigPath(path, sizeof(path), "spazzbs/models") <= 0)
		return QString();
	const QString key = model->currentData().toString();
	for (const ModelInfo &m : kModels)
		if (key == m.key)
			return QT_UTF8(path) + "/" + m.file;
	return QString();
}

void SpazzVoiceCmdDock::UpdateModelState()
{
	if (reply) {
		modelState->setText(QTStr("SpazzVoiceCmd.Downloading"));
		download->setEnabled(false);
		return;
	}
	const bool have = QFileInfo(ModelPath()).size() > 20 * 1024 * 1024;
	download->setVisible(!have);
	download->setEnabled(true);
	if (!have)
		modelState->setText(QTStr("SpazzVoiceCmd.NeedModel"));
	else if (loading)
		modelState->setText(QTStr("SpazzVoiceCmd.Loading"));
	else if (core && core->HasModel() && listening)
		modelState->setText(QTStr("SpazzVoiceCmd.Listening").arg(mic->currentText()));
	else
		modelState->setText(QTStr("SpazzVoiceCmd.Ready"));
}

void SpazzVoiceCmdDock::Download()
{
	if (reply)
		return;
	const QString path = ModelPath();
	if (path.isEmpty())
		return;
	QDir().mkpath(QFileInfo(path).absolutePath());
	const QString file = QFileInfo(path).fileName();
	QNetworkRequest req(QUrl("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/" + file));
	req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
	req.setHeader(QNetworkRequest::UserAgentHeader, "SPAZZbs");

	QFile *out = new QFile(path + ".part", this);
	if (!out->open(QIODevice::WriteOnly)) {
		modelState->setText(QTStr("SpazzVoiceCmd.SaveFailed"));
		out->deleteLater();
		return;
	}
	reply = net->get(req);
	progress->setValue(0);
	progress->setVisible(true);
	UpdateModelState();

	connect(reply, &QNetworkReply::readyRead, this, [this, out]() { out->write(reply->readAll()); });
	connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 got, qint64 total) {
		progress->setRange(0, total > 0 ? 1000 : 0);
		if (total > 0)
			progress->setValue((int)(got * 1000 / total));
	});
	connect(reply, &QNetworkReply::finished, this, [this, out, path]() {
		QNetworkReply *r = reply;
		out->write(r->readAll());
		out->close();
		const bool ok = r->error() == QNetworkReply::NoError && out->size() > 20 * 1024 * 1024;
		if (ok) {
			QFile::remove(path);
			QFile::rename(path + ".part", path);
		} else {
			out->remove();
		}
		out->deleteLater();
		r->deleteLater();
		reply = nullptr;
		progress->setVisible(false);
		UpdateModelState();
		if (!ok) {
			modelState->setText(QTStr("SpazzVoiceCmd.DownloadFailed"));
			return;
		}
		if (power->isChecked())
			StartListening();
	});
}

/* ------------------------------------------------------------------ */
/* listening                                                           */

void SpazzVoiceCmdDock::RefreshSources()
{
	QStringList names;
	QString firstMic;
	struct Found {
		QStringList *names;
		QString *firstMic;
	} found{&names, &firstMic};
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			Found *f = static_cast<Found *>(param);
			if (!(obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO))
				return true;
			const QString n = QT_UTF8(obs_source_get_name(src));
			f->names->append(n);
			const char *id = obs_source_get_unversioned_id(src);
			if (f->firstMic->isEmpty() && id && strstr(id, "input_capture"))
				*f->firstMic = n;
			return true;
		},
		&found);

	QString want = QT_UTF8(config_get_string(Cfg(), kSection, "Source"));
	if (want.isEmpty() || !names.contains(want))
		want = !firstMic.isEmpty() ? firstMic : (names.isEmpty() ? QString() : names[0]);

	syncing = true;
	mic->clear();
	for (const QString &n : names)
		mic->addItem(n, n);
	const int idx = mic->findData(want);
	mic->setCurrentIndex(idx < 0 ? 0 : idx);
	syncing = false;
}

void SpazzVoiceCmdDock::SetOn(bool on)
{
	config_set_bool(Cfg(), kSection, "On", on);
	if (on)
		StartListening();
	else
		StopListening();
}

void SpazzVoiceCmdDock::StartListening()
{
	if (exiting || listening || loading)
		return;
	if (mic->count() == 0)
		RefreshSources();
	const QString path = ModelPath();
	if (QFileInfo(path).size() <= 20 * 1024 * 1024) {
		/* first time: fetch the model, then start */
		Download();
		return;
	}

	if (!core) {
		core = std::make_shared<SpazzListenCore>();
		QPointer<SpazzVoiceCmdDock> guard(this);
		core->SetHeard([guard](const std::string &text) {
			const QString t = QString::fromStdString(text);
			QMetaObject::invokeMethod(
				QCoreApplication::instance(),
				[guard, t]() {
					if (guard && !guard->exiting)
						guard->Heard(t);
				},
				Qt::QueuedConnection);
		});
		UpdatePrompt();
	}

	auto hook = [this]() {
		OBSSourceAutoRelease src = obs_get_source_by_name(QT_TO_UTF8(mic->currentData().toString()));
		if (!src) {
			modelState->setText(QTStr("SpazzVoiceCmd.NoMic"));
			return;
		}
		core->ClearAudio();
		listening = src.Get();
		obs_source_add_audio_capture_callback(listening, OnAudio, core.get());
		blog(LOG_INFO, "[SPAZZ voice commands] listening to '%s', model '%s'", obs_source_get_name(listening),
		     QT_TO_UTF8(model->currentData().toString()));
		meterTimer->start();
		UpdateModelState();
	};

	if (core->HasModel()) {
		hook();
		return;
	}

	/* loading takes a second or two: do it off the UI thread */
	loading = true;
	UpdateModelState();
	std::shared_ptr<SpazzListenCore> c = core;
	const std::string p = path.toStdString();
	QPointer<SpazzVoiceCmdDock> guard(this);
	std::thread([c, p, guard, hook]() {
		std::string err;
		const bool ok = c->LoadModel(p, err);
		QMetaObject::invokeMethod(
			QCoreApplication::instance(),
			[guard, ok, err, hook]() {
				if (!guard)
					return;
				guard->loading = false;
				if (!ok) {
					guard->modelState->setText(QString::fromStdString(err));
					return;
				}
				if (guard->power->isChecked() && !guard->exiting)
					hook();
				guard->UpdateModelState();
			},
			Qt::QueuedConnection);
	}).detach();
}

void SpazzVoiceCmdDock::StopListening()
{
	if (listening && core)
		obs_source_remove_audio_capture_callback(listening, OnAudio, core.get());
	listening = nullptr;
	if (meterTimer)
		meterTimer->stop();
	if (meter)
		meter->setValue(0);
	if (core)
		core->ClearAudio();
	if (!exiting)
		UpdateModelState();
	else if (!loading)
		core.reset();
}
