/******************************************************************************
    SPAZZbs - SpazzNews editor
    Copyright (C) 2026 SPAZZbs contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

#include "SpazzNewsEditor.hpp"

#include <OBSApp.hpp>
#include <widgets/OBSBasic.hpp>
#include <qt-wrappers.hpp>

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <map>

namespace {

enum FieldKind { Line, Lines, Number };

struct FieldSpec {
	const char *key;
	const char *label;
	FieldKind kind;
};

struct PieceSpec {
	const char *id;
	const char *label;
	int w, h;
	QColor color;
	std::vector<FieldSpec> fields;
};

/* the sizes match the boxes in data/news/index.html at 100% */
const std::vector<PieceSpec> &Specs()
{
	static const std::vector<PieceSpec> specs = {
		{"bug", "Network logo", 560, 130, QColor(40, 90, 220), {{"name", "Network name", Line}, {"tag", "Slogan", Line}}},
		{"live", "LIVE + clock", 300, 100, QColor(212, 17, 31), {{"zone", "Time zone", Line}}},
		{"breaking",
		 "Breaking banner",
		 1400,
		 150,
		 QColor(212, 17, 31),
		 {{"label", "Banner", Line}, {"text", "Headline", Line}}},
		{"developing", "Developing tag", 440, 64, QColor(255, 194, 26), {{"text", "Text", Line}}},
		{"lower", "Lower third", 900, 150, QColor(8, 26, 77), {{"name", "Name", Line}, {"title", "Title", Line}}},
		{"ticker",
		 "News ticker",
		 1920,
		 64,
		 QColor(3, 11, 36),
		 {{"label", "Label", Line}, {"items", "Headlines (one per line)", Lines}, {"speed", "Speed", Number}}},
		{"markets", "Markets", 360, 250, QColor(8, 26, 77), {{"items", "Rows, e.g. VIBES ▲ 4.20%", Lines}}},
		{"weather",
		 "Weather",
		 320,
		 170,
		 QColor(43, 111, 224),
		 {{"temp", "Temperature", Line}, {"icon", "Icon (an emoji)", Line}, {"text", "Forecast", Line}}},
		{"expert",
		 "Experts say (and chat, with titles)",
		 540,
		 170,
		 QColor(230, 230, 235),
		 {{"text", "Your quote (Quote — Who)", Line}, {"every", "Seconds between quotes", Number}}},
		{"reactions",
		 "Viewer reactions (from chat)",
		 460,
		 320,
		 QColor(122, 6, 16),
		 {{"label", "Title", Line}, {"every", "Seconds between random reactions", Number}}},
	};
	return specs;
}

const PieceSpec *SpecFor(const QString &id)
{
	for (const PieceSpec &s : Specs()) {
		if (id == s.id) {
			return &s;
		}
	}
	return nullptr;
}

std::map<QString, QPointer<SpazzNewsEditor>> &OpenEditors()
{
	static std::map<QString, QPointer<SpazzNewsEditor>> open;
	return open;
}

} // namespace

/* ---------------------------------------------------------------- canvas */

SpazzNewsCanvas::SpazzNewsCanvas(std::vector<SpazzNewsPiece> &pieces_, QWidget *parent)
	: QWidget(parent),
	  pieces(pieces_)
{
	setMinimumSize(640, 360);
	setMouseTracking(true);
	QSizePolicy sp(QSizePolicy::Expanding, QSizePolicy::Expanding);
	sp.setHeightForWidth(true);
	setSizePolicy(sp);
}

void SpazzNewsCanvas::SetSelected(int index)
{
	selected = index;
	update();
}

QRectF SpazzNewsCanvas::Area() const
{
	double w = width(), h = width() * 9.0 / 16.0;
	if (h > height()) {
		h = height();
		w = h * 16.0 / 9.0;
	}
	return QRectF((width() - w) / 2.0, (height() - h) / 2.0, w, h);
}

QRectF SpazzNewsCanvas::PieceRect(const SpazzNewsPiece &p) const
{
	const QRectF a = Area();
	const double k = a.width() / 1920.0;
	return QRectF(a.left() + p.x * k, a.top() + p.y * k, p.w * p.s * k, p.h * p.s * k);
}

int SpazzNewsCanvas::HitTest(const QPointF &pos, bool *onHandle) const
{
	*onHandle = false;
	/* the selected one first, then from the top down */
	if (selected >= 0 && pieces[selected].on) {
		const QRectF r = PieceRect(pieces[selected]);
		if (QRectF(r.right() - 12, r.bottom() - 12, 16, 16).contains(pos)) {
			*onHandle = true;
			return selected;
		}
		if (r.contains(pos)) {
			return selected;
		}
	}
	for (int i = (int)pieces.size() - 1; i >= 0; i--) {
		if (pieces[i].on && PieceRect(pieces[i]).contains(pos)) {
			return i;
		}
	}
	return -1;
}

void SpazzNewsCanvas::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.fillRect(rect(), QColor(14, 14, 20));
	const QRectF a = Area();
	p.fillRect(a, QColor(30, 34, 44));

	/* a light grid and the title-safe area, to line things up */
	p.setPen(QColor(255, 255, 255, 18));
	for (int i = 1; i < 16; i++) {
		const double x = a.left() + a.width() * i / 16.0;
		p.drawLine(QPointF(x, a.top()), QPointF(x, a.bottom()));
	}
	for (int i = 1; i < 9; i++) {
		const double y = a.top() + a.height() * i / 9.0;
		p.drawLine(QPointF(a.left(), y), QPointF(a.right(), y));
	}
	p.setPen(QPen(QColor(255, 194, 26, 60), 1, Qt::DashLine));
	p.drawRect(a.adjusted(a.width() * 0.05, a.height() * 0.05, -a.width() * 0.05, -a.height() * 0.05));

	QFont f = font();
	f.setBold(true);
	p.setFont(f);
	for (int i = 0; i < (int)pieces.size(); i++) {
		const SpazzNewsPiece &pc = pieces[i];
		if (!pc.on) {
			continue;
		}
		const QRectF r = PieceRect(pc);
		QColor fill = pc.color;
		fill.setAlpha(i == selected ? 220 : 170);
		p.fillRect(r, fill);
		p.setPen(QPen(i == selected ? QColor(255, 194, 26) : QColor(255, 255, 255, 90), i == selected ? 2 : 1));
		p.drawRect(r.adjusted(0.5, 0.5, -0.5, -0.5));
		p.setPen(pc.color.lightness() > 150 ? QColor(10, 10, 20) : QColor(255, 255, 255));
		p.drawText(r.adjusted(6, 2, -4, -2), Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap, pc.label);
		if (i == selected) {
			p.fillRect(QRectF(r.right() - 10, r.bottom() - 10, 10, 10), QColor(255, 194, 26));
		}
	}
}

void SpazzNewsCanvas::mousePressEvent(QMouseEvent *e)
{
	bool handle = false;
	const int hit = HitTest(e->position(), &handle);
	selected = hit;
	emit Selected(hit);
	if (hit >= 0) {
		dragging = hit;
		resizing = handle;
		grab = e->position();
		startScale = pieces[hit].s;
	}
	update();
}

void SpazzNewsCanvas::mouseMoveEvent(QMouseEvent *e)
{
	if (dragging < 0) {
		bool handle = false;
		HitTest(e->position(), &handle);
		setCursor(handle ? Qt::SizeFDiagCursor : Qt::ArrowCursor);
		return;
	}
	SpazzNewsPiece &pc = pieces[dragging];
	const double k = Area().width() / 1920.0;
	const QPointF d = (e->position() - grab) / k;
	if (resizing) {
		const double w0 = pc.w * startScale;
		pc.s = std::clamp((w0 + d.x()) / pc.w, 0.25, 3.0);
	} else {
		grab = e->position();
		pc.x = std::clamp(pc.x + d.x(), -pc.w * pc.s * 0.9, 1920.0 - 20.0);
		pc.y = std::clamp(pc.y + d.y(), -pc.h * pc.s * 0.9, 1080.0 - 20.0);
		/* hold Shift to snap to a 10 px grid */
		if (e->modifiers() & Qt::ShiftModifier) {
			pc.x = std::round(pc.x / 10.0) * 10.0;
			pc.y = std::round(pc.y / 10.0) * 10.0;
		}
	}
	emit Moved(dragging);
	update();
}

void SpazzNewsCanvas::mouseReleaseEvent(QMouseEvent *)
{
	dragging = -1;
	resizing = false;
}

/* ---------------------------------------------------------------- editor */

void SpazzNewsEditor::RegisterOpenProc(QWidget *mainWindow)
{
	static QPointer<QWidget> owner;
	owner = mainWindow;
	auto open = [](void *, calldata_t *cd) {
		const QString uuid = QString::fromUtf8(calldata_string(cd, "uuid"));
		QMetaObject::invokeMethod(
			qApp,
			[uuid]() {
				if (owner) {
					SpazzNewsEditor::Open(owner, uuid);
				}
			},
			Qt::QueuedConnection);
	};
	proc_handler_add(obs_get_proc_handler(), "void spazz_news_edit(in string uuid)", open, nullptr);
}

void SpazzNewsEditor::Open(QWidget *parent, const QString &uuid)
{
	QPointer<SpazzNewsEditor> &open = OpenEditors()[uuid];
	if (open) {
		open->show();
		open->raise();
		open->activateWindow();
		return;
	}
	OBSSourceAutoRelease source = obs_get_source_by_uuid(uuid.toUtf8().constData());
	if (!source) {
		return;
	}
	open = new SpazzNewsEditor(parent, source);
	open->setAttribute(Qt::WA_DeleteOnClose);
	open->show();
}

SpazzNewsEditor::SpazzNewsEditor(QWidget *parent, obs_source_t *source) : QDialog(parent)
{
	weak = OBSGetWeakRef(source);
	setWindowTitle(QString("SpazzNews editor — %1").arg(QString::fromUtf8(obs_source_get_name(source))));
	resize(1280, 640);

	for (const PieceSpec &spec : Specs()) {
		SpazzNewsPiece p;
		p.id = spec.id;
		p.label = spec.label;
		p.w = spec.w;
		p.h = spec.h;
		p.color = spec.color;
		pieces.push_back(p);
	}

	canvas = new SpazzNewsCanvas(pieces, this);

	QWidget *side = new QWidget(this);
	side->setFixedWidth(380);
	QVBoxLayout *sl = new QVBoxLayout(side);
	sl->setContentsMargins(0, 0, 0, 0);

	QFormLayout *top = new QFormLayout();
	theme = new QComboBox(side);
	theme->addItem("Classic (red and gold)", "classic");
	theme->addItem("Serious (navy and white)", "navy");
	theme->addItem("Neon (pink and cyan)", "neon");
	top->addRow("Look", theme);
	sl->addLayout(top);

	QLabel *hint = new QLabel("Tick the pieces you want. Drag them on the canvas; drag the yellow corner to resize "
				  "(hold Shift to snap). Then press Apply.",
				  side);
	hint->setWordWrap(true);
	sl->addWidget(hint);

	list = new QListWidget(side);
	list->setMaximumHeight(250);
	for (const SpazzNewsPiece &p : pieces) {
		QListWidgetItem *it = new QListWidgetItem(p.label, list);
		it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
		it->setCheckState(Qt::Unchecked);
	}
	sl->addWidget(list);

	fieldsBox = new QWidget(side);
	fields = new QFormLayout(fieldsBox);
	fields->setContentsMargins(0, 6, 0, 0);
	sl->addWidget(fieldsBox, 1);

	QHBoxLayout *sizeRow = new QHBoxLayout();
	scale = new QSpinBox(side);
	scale->setRange(25, 300);
	scale->setSuffix("%");
	where = new QLabel(side);
	sizeRow->addWidget(new QLabel("Size", side));
	sizeRow->addWidget(scale);
	sizeRow->addStretch(1);
	sizeRow->addWidget(where);
	sl->addLayout(sizeRow);

	QPushButton *stinger = new QPushButton("Add the SPAZZ News stinger to my transitions", side);
	sl->addWidget(stinger);

	QDialogButtonBox *buttons = new QDialogButtonBox(this);
	QPushButton *reset = buttons->addButton("Reset to the default layout", QDialogButtonBox::ResetRole);
	QPushButton *apply = buttons->addButton(QDialogButtonBox::Apply);
	QPushButton *ok = buttons->addButton(QDialogButtonBox::Ok);
	buttons->addButton(QDialogButtonBox::Close);

	QHBoxLayout *body = new QHBoxLayout();
	body->addWidget(canvas, 1);
	body->addWidget(side);
	QVBoxLayout *outer = new QVBoxLayout(this);
	outer->addLayout(body, 1);
	outer->addWidget(buttons);

	/* load what the source has now, over the defaults */
	OBSDataAutoRelease settings = obs_source_get_settings(source);
	QJsonObject cfg = QJsonDocument::fromJson(QByteArray(obs_data_get_string(settings, "config"))).object();
	Load(cfg);

	connect(list, &QListWidget::currentRowChanged, this, [this](int row) {
		canvas->SetSelected(row);
		Select(row);
	});
	connect(list, &QListWidget::itemChanged, this, [this](QListWidgetItem *it) {
		if (filling) {
			return;
		}
		const int row = list->row(it);
		pieces[row].on = it->checkState() == Qt::Checked;
		canvas->update();
	});
	connect(canvas, &SpazzNewsCanvas::Selected, this, [this](int i) {
		if (i >= 0) {
			list->setCurrentRow(i);
		}
		Select(i);
	});
	connect(canvas, &SpazzNewsCanvas::Moved, this, [this](int i) {
		if (i == current) {
			filling = true;
			scale->setValue((int)std::lround(pieces[i].s * 100.0));
			filling = false;
			where->setText(QString("x %1, y %2").arg((int)pieces[i].x).arg((int)pieces[i].y));
		}
	});
	connect(scale, &QSpinBox::valueChanged, this, [this](int v) {
		if (!filling && current >= 0) {
			pieces[current].s = v / 100.0;
			canvas->update();
		}
	});
	connect(reset, &QPushButton::clicked, this, [this]() {
		Load(QJsonObject());
		Select(current);
	});
	connect(apply, &QPushButton::clicked, this, &SpazzNewsEditor::Apply);
	connect(ok, &QPushButton::clicked, this, [this]() {
		Apply();
		close();
	});
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
	connect(stinger, &QPushButton::clicked, this, [this]() {
		OBSBasic *basic = OBSBasic::Get();
		const bool added = basic && basic->AddSpazzNewsStinger();
		OBSMessageBox::information(this, "SPAZZ News stinger",
					   added ? "Added. \"SPAZZ News Stinger\" is now your transition, in the Scene "
						"Transitions list."
					      : "Couldn't find the stinger video. Try updating SPAZZbs.");
	});

	list->setCurrentRow(2);
}

QJsonObject SpazzNewsEditor::Defaults() const
{
	obs_module_t *mod = obs_get_module("spazz-news");
	char *path = mod ? obs_find_module_file(mod, "news/defaults.json") : nullptr;
	QJsonObject out;
	if (path) {
		QFile f(QString::fromUtf8(path));
		if (f.open(QIODevice::ReadOnly)) {
			out = QJsonDocument::fromJson(f.readAll()).object();
		}
		bfree(path);
	}
	return out;
}

void SpazzNewsEditor::Load(const QJsonObject &config)
{
	const QJsonObject def = Defaults();
	const QJsonObject defEl = def["el"].toObject();
	const QJsonObject cfgEl = config["el"].toObject();

	filling = true;
	const QString look = config["theme"].toString(def["theme"].toString("classic"));
	theme->setCurrentIndex(std::max(0, theme->findData(look)));

	for (int i = 0; i < (int)pieces.size(); i++) {
		SpazzNewsPiece &p = pieces[i];
		QJsonObject o = defEl[p.id].toObject();
		const QJsonObject mine = cfgEl[p.id].toObject();
		for (auto it = mine.begin(); it != mine.end(); ++it) {
			o[it.key()] = it.value();
		}
		p.on = o["on"].toBool();
		p.x = o["x"].toDouble();
		p.y = o["y"].toDouble();
		p.s = o["s"].toDouble(1.0);
		p.values = QJsonObject();
		for (auto it = o.begin(); it != o.end(); ++it) {
			if (it.key() != "on" && it.key() != "x" && it.key() != "y" && it.key() != "s") {
				p.values[it.key()] = it.value();
			}
		}
		list->item(i)->setCheckState(p.on ? Qt::Checked : Qt::Unchecked);
	}
	filling = false;
	canvas->update();
}

QJsonObject SpazzNewsEditor::Build() const
{
	QJsonObject el;
	for (const SpazzNewsPiece &p : pieces) {
		QJsonObject o = p.values;
		o["on"] = p.on;
		o["x"] = std::round(p.x);
		o["y"] = std::round(p.y);
		o["s"] = std::round(p.s * 100.0) / 100.0;
		el[p.id] = o;
	}
	QJsonObject cfg;
	cfg["theme"] = theme->currentData().toString();
	cfg["el"] = el;
	return cfg;
}

void SpazzNewsEditor::Apply()
{
	OBSSourceAutoRelease source = obs_weak_source_get_source(weak);
	if (!source) {
		return;
	}
	const QByteArray json = QJsonDocument(Build()).toJson(QJsonDocument::Compact);
	OBSDataAutoRelease update = obs_data_create();
	obs_data_set_string(update, "config", json.constData());
	obs_source_update(source, update);
}

void SpazzNewsEditor::Select(int index)
{
	current = index;
	ShowFields();
}

/* the word fields for the selected piece */
void SpazzNewsEditor::ShowFields()
{
	while (fields->rowCount() > 0) {
		fields->removeRow(0);
	}
	if (current < 0 || current >= (int)pieces.size()) {
		where->clear();
		return;
	}
	SpazzNewsPiece &p = pieces[current];
	const PieceSpec *spec = SpecFor(p.id);
	QLabel *title = new QLabel(QString("<b>%1</b>").arg(p.label.toHtmlEscaped()), fieldsBox);
	fields->addRow(title);
	if (spec) {
		for (const FieldSpec &f : spec->fields) {
			const QString key = QString::fromUtf8(f.key);
			if (f.kind == Lines) {
				QPlainTextEdit *edit = new QPlainTextEdit(p.values[key].toString(), fieldsBox);
				edit->setMinimumHeight(110);
				connect(edit, &QPlainTextEdit::textChanged, this, [this, edit, key, idx = current]() {
					pieces[idx].values[key] = edit->toPlainText();
				});
				fields->addRow(QString::fromUtf8(f.label), edit);
			} else if (f.kind == Number) {
				QDoubleSpinBox *spin = new QDoubleSpinBox(fieldsBox);
				const bool seconds = key == "every";
				spin->setRange(seconds ? 2.0 : 0.1, seconds ? 60.0 : 5.0);
				spin->setSingleStep(seconds ? 1.0 : 0.1);
				spin->setDecimals(seconds ? 0 : 1);
				spin->setValue(p.values[key].toDouble(seconds ? 5.0 : 1.0));
				connect(spin, &QDoubleSpinBox::valueChanged, this,
					[this, key, idx = current](double v) { pieces[idx].values[key] = v; });
				fields->addRow(QString::fromUtf8(f.label), spin);
			} else {
				QLineEdit *edit = new QLineEdit(p.values[key].toString(), fieldsBox);
				connect(edit, &QLineEdit::textChanged, this,
					[this, key, idx = current](const QString &v) { pieces[idx].values[key] = v; });
				fields->addRow(QString::fromUtf8(f.label), edit);
			}
		}
	}
	filling = true;
	scale->setValue((int)std::lround(p.s * 100.0));
	filling = false;
	where->setText(QString("x %1, y %2").arg((int)p.x).arg((int)p.y));
}
