#include "SpazzVoiceDock.hpp"

#include <OBSApp.hpp>
#include <qt-wrappers.hpp>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QStringList>
#include <QVBoxLayout>

#include <cmath>
#include <cstring>

#include "moc_SpazzVoiceDock.cpp"

static const char *kSection = "SpazzVoice";
static const char *kFilterName = "SPAZZ Voice";
static const char *kFilterId = "spazz_voice";

static config_t *Cfg()
{
	return App()->GetUserConfig();
}

SpazzVoiceDock::SpazzVoiceDock(QWidget *parent) : OBSDock(parent)
{
	setObjectName("spazzVoiceDock");
	setWindowTitle(QTStr("SpazzVoice.DockTitle"));
	setMinimumWidth(240);

	config_set_default_string(Cfg(), kSection, "Style", "newscaster50");
	config_set_default_int(Cfg(), kSection, "Amount", 100);
	config_set_default_int(Cfg(), kSection, "Space", 100);
	config_set_default_int(Cfg(), kSection, "Extras", 100);
	config_set_default_int(Cfg(), kSection, "Volume", 0); /* tenths of a dB */
	style = QT_UTF8(config_get_string(Cfg(), kSection, "Style"));

	QScrollArea *scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	QWidget *body = new QWidget(scroll);
	scroll->setWidget(body);
	setWidget(scroll);

	body->setStyleSheet("QPushButton { border-radius: 0px; padding: 6px 8px; }"
			    "QPushButton#spazzVoicePower { font-weight: bold; padding: 10px; }"
			    "QPushButton#spazzVoicePower:checked { background: #c81e2b; color: white; border: 1px solid #ff5a66; }"
			    "QPushButton[voiceStyle=\"true\"]:checked { background: #1d4ed8; color: white; border: 1px solid #6ea8ff; }");

	QVBoxLayout *v = new QVBoxLayout(body);
	v->setContentsMargins(8, 8, 8, 8);
	v->setSpacing(8);

	/* which mic */
	QHBoxLayout *micRow = new QHBoxLayout();
	micRow->addWidget(new QLabel(QTStr("SpazzVoice.Mic"), body));
	mic = new QComboBox(body);
	mic->setToolTip(QTStr("SpazzVoice.MicTip"));
	micRow->addWidget(mic, 1);
	v->addLayout(micRow);

	/* the big switch */
	power = new QPushButton(body);
	power->setObjectName("spazzVoicePower");
	power->setCheckable(true);
	v->addWidget(power);

	/* a button per style */
	missing = new QLabel(QTStr("SpazzVoice.Missing"), body);
	missing->setWordWrap(true);
	missing->setVisible(false);
	v->addWidget(missing);

	grid = new QGridLayout();
	grid->setSpacing(4);
	v->addLayout(grid);
	group = new QButtonGroup(this);
	group->setExclusive(true);

	about = new QLabel(body);
	about->setWordWrap(true);
	about->setStyleSheet("font-style: italic;");
	about->setMinimumHeight(36);
	v->addWidget(about);

	/* sliders */
	QGridLayout *sl = new QGridLayout();
	sl->setHorizontalSpacing(6);
	auto addSlider = [&](int row, const char *label, int lo, int hi, QSlider *&s, QLabel *&val) {
		sl->addWidget(new QLabel(QTStr(label), body), row, 0);
		s = new QSlider(Qt::Horizontal, body);
		s->setRange(lo, hi);
		sl->addWidget(s, row, 1);
		val = new QLabel(body);
		val->setMinimumWidth(52);
		val->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		sl->addWidget(val, row, 2);
	};
	addSlider(0, "SpazzVoice.Amount", 0, 100, amount, amountVal);
	addSlider(1, "SpazzVoice.Space", 0, 200, space, spaceVal);
	addSlider(2, "SpazzVoice.Extras", 0, 200, extras, extrasVal);
	addSlider(3, "SpazzVoice.Volume", -120, 120, volume, volumeVal);
	sl->setColumnStretch(1, 1);
	v->addLayout(sl);

	amount->setValue((int)config_get_int(Cfg(), kSection, "Amount"));
	space->setValue((int)config_get_int(Cfg(), kSection, "Space"));
	extras->setValue((int)config_get_int(Cfg(), kSection, "Extras"));
	volume->setValue((int)config_get_int(Cfg(), kSection, "Volume"));

	monitor = new QCheckBox(QTStr("SpazzVoice.Monitor"), body);
	monitor->setToolTip(QTStr("SpazzVoice.MonitorTip"));
	v->addWidget(monitor);

	QLabel *note = new QLabel(QTStr("SpazzVoice.Note"), body);
	note->setWordWrap(true);
	note->setStyleSheet("color: palette(mid);");
	v->addWidget(note);
	v->addStretch(1);

	LoadStyles();
	UpdateLook();

	connect(mic, &QComboBox::currentIndexChanged, this, [this]() {
		if (syncing) {
			return;
		}
		config_set_string(Cfg(), kSection, "Source", QT_TO_UTF8(mic->currentData().toString()));
		SourceChanged();
	});
	connect(power, &QPushButton::toggled, this, [this](bool on) {
		if (!syncing) {
			SetOn(on);
		}
		UpdateLook();
	});
	connect(group, &QButtonGroup::idClicked, this, [this](int id) {
		if (id < 0 || id >= (int)styles.size()) {
			return;
		}
		style = styles[(size_t)id].id;
		config_set_string(Cfg(), kSection, "Style", QT_TO_UTF8(style));
		PushSettings();
		/* picking a style means you want to hear it */
		if (!power->isChecked()) {
			power->setChecked(true);
		}
		UpdateLook();
	});
	for (QSlider *s : {amount, space, extras, volume}) {
		connect(s, &QSlider::valueChanged, this, [this]() {
			UpdateLook();
			if (syncing) {
				return;
			}
			config_set_int(Cfg(), kSection, "Amount", amount->value());
			config_set_int(Cfg(), kSection, "Space", space->value());
			config_set_int(Cfg(), kSection, "Extras", extras->value());
			config_set_int(Cfg(), kSection, "Volume", volume->value());
			PushSettings();
		});
	}
	connect(monitor, &QCheckBox::toggled, this, [this](bool on) {
		if (!syncing) {
			SetMonitor(on);
		}
	});

	obs_frontend_add_event_callback(OnEvent, this);
	signal_handler_t *sh = obs_get_signal_handler();
	signal_handler_connect(sh, "source_create", OnSourceSignal, this);
	signal_handler_connect(sh, "source_remove", OnSourceSignal, this);
	signal_handler_connect(sh, "source_rename", OnSourceSignal, this);

	RefreshSources();
}

SpazzVoiceDock::~SpazzVoiceDock()
{
	obs_frontend_remove_event_callback(OnEvent, this);
	signal_handler_t *sh = obs_get_signal_handler();
	signal_handler_disconnect(sh, "source_create", OnSourceSignal, this);
	signal_handler_disconnect(sh, "source_remove", OnSourceSignal, this);
	signal_handler_disconnect(sh, "source_rename", OnSourceSignal, this);
}

void SpazzVoiceDock::OnEvent(enum obs_frontend_event event, void *data)
{
	SpazzVoiceDock *self = static_cast<SpazzVoiceDock *>(data);
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		self->LoadStyles();
		self->RefreshSources();
		break;
	case OBS_FRONTEND_EVENT_EXIT: {
		/* stop listening before everything gets torn down */
		signal_handler_t *sh = obs_get_signal_handler();
		signal_handler_disconnect(sh, "source_create", OnSourceSignal, self);
		signal_handler_disconnect(sh, "source_remove", OnSourceSignal, self);
		signal_handler_disconnect(sh, "source_rename", OnSourceSignal, self);
		self->exiting = true;
		break;
	}
	default:
		break;
	}
}

/* sources come and go (and get renamed) from any thread: refresh the list
 * once, later, on the UI thread */
void SpazzVoiceDock::OnSourceSignal(void *data, calldata_t *cd)
{
	SpazzVoiceDock *self = static_cast<SpazzVoiceDock *>(data);
	obs_source_t *src = (obs_source_t *)calldata_ptr(cd, "source");
	if (src && obs_source_get_type(src) != OBS_SOURCE_TYPE_INPUT) {
		return;
	}
	QPointer<SpazzVoiceDock> guard(self);
	QMetaObject::invokeMethod(
		self,
		[guard]() {
			if (!guard || guard->refreshQueued) {
				return;
			}
			guard->refreshQueued = true;
			QMetaObject::invokeMethod(
				guard,
				[guard]() {
					if (guard) {
						guard->refreshQueued = false;
						if (!guard->exiting && obs_initialized()) {
							guard->RefreshSources();
						}
					}
				},
				Qt::QueuedConnection);
		},
		Qt::QueuedConnection);
}

void SpazzVoiceDock::LoadStyles()
{
	if (!styles.empty()) {
		return;
	}
	calldata_t cd = {0};
	if (proc_handler_call(obs_get_proc_handler(), "spazz_voice_styles", &cd)) {
		const char *json = calldata_string(&cd, "json");
		const QJsonArray arr = QJsonDocument::fromJson(QByteArray(json ? json : "[]")).array();
		for (const QJsonValue &it : arr) {
			const QJsonObject o = it.toObject();
			styles.push_back({o["id"].toString(), o["name"].toString(), o["about"].toString()});
		}
	}
	calldata_free(&cd);

	missing->setVisible(styles.empty());
	power->setEnabled(!styles.empty());
	for (size_t i = 0; i < styles.size(); i++) {
		QPushButton *b = new QPushButton(styles[i].name, grid->parentWidget());
		b->setCheckable(true);
		b->setProperty("voiceStyle", true);
		b->setToolTip(styles[i].about);
		b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		group->addButton(b, (int)i);
		grid->addWidget(b, (int)i / 2, (int)i % 2);
	}
	UpdateLook();
}

void SpazzVoiceDock::RefreshSources()
{
	struct Found {
		QStringList names;
		QString firstMic;
	} found;

	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			Found *f = static_cast<Found *>(param);
			if (!(obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO)) {
				return true;
			}
			const QString name = QT_UTF8(obs_source_get_name(src));
			f->names << name;
			const char *id = obs_source_get_unversioned_id(src);
			if (f->firstMic.isEmpty() && id && strstr(id, "input_capture")) {
				f->firstMic = name;
			}
			return true;
		},
		&found);

	QString want = mic->currentData().toString();
	if (want.isEmpty()) {
		want = QT_UTF8(config_get_string(Cfg(), kSection, "Source"));
	}
	if (want.isEmpty() || !found.names.contains(want)) {
		want = !found.firstMic.isEmpty() ? found.firstMic : (found.names.isEmpty() ? QString() : found.names[0]);
	}

	syncing = true;
	mic->clear();
	for (const QString &n : found.names) {
		mic->addItem(n, n);
	}
	if (found.names.isEmpty()) {
		mic->addItem(QTStr("SpazzVoice.NoMic"), QString());
	}
	const int idx = mic->findData(want);
	mic->setCurrentIndex(idx < 0 ? 0 : idx);
	syncing = false;

	SourceChanged();
}

OBSSource SpazzVoiceDock::Mic() const
{
	const QString name = mic->currentData().toString();
	if (name.isEmpty()) {
		return nullptr;
	}
	OBSSourceAutoRelease src = obs_get_source_by_name(QT_TO_UTF8(name));
	return src.Get();
}

OBSSource SpazzVoiceDock::Filter(bool create)
{
	OBSSource src = Mic();
	if (!src) {
		return nullptr;
	}
	OBSSourceAutoRelease f = obs_source_get_filter_by_name(src, kFilterName);
	if (f || !create) {
		return f.Get();
	}
	OBSDataAutoRelease s = obs_data_create();
	obs_data_set_string(s, "style", QT_TO_UTF8(style));
	obs_data_set_int(s, "amount", amount->value());
	obs_data_set_int(s, "space", space->value());
	obs_data_set_int(s, "extras", extras->value());
	obs_data_set_double(s, "volume", volume->value() / 10.0);
	OBSSourceAutoRelease nf = obs_source_create(kFilterId, kFilterName, s, nullptr);
	if (!nf) {
		return nullptr;
	}
	obs_source_filter_add(src, nf);
	return nf.Get();
}

void SpazzVoiceDock::SourceChanged()
{
	SyncFromFilter();
	OBSSource src = Mic();
	syncing = true;
	monitor->setEnabled(src.Get() != nullptr);
	monitor->setChecked(src.Get() && obs_source_get_monitoring_type(src) == OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT);
	syncing = false;
	UpdateLook();
}

/* the filter on this mic is the truth: show what it's set to */
void SpazzVoiceDock::SyncFromFilter()
{
	OBSSource f = Filter(false);
	syncing = true;
	if (f) {
		OBSDataAutoRelease s = obs_source_get_settings(f);
		const QString st = QT_UTF8(obs_data_get_string(s, "style"));
		if (!st.isEmpty()) {
			style = st;
		}
		if (obs_data_has_user_value(s, "amount")) {
			amount->setValue((int)obs_data_get_int(s, "amount"));
		}
		if (obs_data_has_user_value(s, "space")) {
			space->setValue((int)obs_data_get_int(s, "space"));
		}
		if (obs_data_has_user_value(s, "extras")) {
			extras->setValue((int)obs_data_get_int(s, "extras"));
		}
		if (obs_data_has_user_value(s, "volume")) {
			volume->setValue((int)std::lround(obs_data_get_double(s, "volume") * 10.0));
		}
		power->setChecked(obs_source_enabled(f));
	} else {
		power->setChecked(false);
	}
	syncing = false;
}

void SpazzVoiceDock::PushSettings()
{
	OBSSource f = Filter(false);
	if (!f) {
		return;
	}
	OBSDataAutoRelease s = obs_data_create();
	obs_data_set_string(s, "style", QT_TO_UTF8(style));
	obs_data_set_int(s, "amount", amount->value());
	obs_data_set_int(s, "space", space->value());
	obs_data_set_int(s, "extras", extras->value());
	obs_data_set_double(s, "volume", volume->value() / 10.0);
	obs_source_update(f, s);
}

void SpazzVoiceDock::SetOn(bool on)
{
	OBSSource f = Filter(on);
	if (!f) {
		if (on) {
			/* no mic to put it on */
			syncing = true;
			power->setChecked(false);
			syncing = false;
		}
		return;
	}
	PushSettings();
	obs_source_set_enabled(f, on);
}

void SpazzVoiceDock::SetMonitor(bool on)
{
	OBSSource src = Mic();
	if (!src) {
		return;
	}
	if (on) {
		config_set_int(Cfg(), kSection, "PrevMonitor", (int)obs_source_get_monitoring_type(src));
		obs_source_set_monitoring_type(src, OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT);
	} else {
		int prev = (int)config_get_int(Cfg(), kSection, "PrevMonitor");
		if (prev == OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT) {
			prev = OBS_MONITORING_TYPE_NONE;
		}
		obs_source_set_monitoring_type(src, (obs_monitoring_type)prev);
	}
}

void SpazzVoiceDock::UpdateLook()
{
	const bool on = power->isChecked();
	power->setText(on ? QTStr("SpazzVoice.On") : QTStr("SpazzVoice.Off"));

	int sel = -1;
	for (size_t i = 0; i < styles.size(); i++) {
		if (styles[i].id == style) {
			sel = (int)i;
		}
	}
	if (sel >= 0 && group->button(sel)) {
		group->button(sel)->setChecked(true);
		about->setText(styles[(size_t)sel].about);
	} else {
		about->setText(QString());
	}

	amountVal->setText(QString("%1 %").arg(amount->value()));
	spaceVal->setText(QString("%1 %").arg(space->value()));
	extrasVal->setText(QString("%1 %").arg(extras->value()));
	volumeVal->setText(QString("%1 dB").arg(volume->value() / 10.0, 0, 'f', 1));
}
