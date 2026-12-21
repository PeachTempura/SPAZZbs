/******************************************************************************
    SPAZZbs - SpazzNews editor: turn the news pieces on and off, change their
    words, drag them around a 16:9 canvas, then Apply to the real overlay.
    Copyright (C) 2026 SPAZZbs contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

#pragma once

#include <obs.hpp>

#include <QColor>
#include <QDialog>
#include <QJsonObject>
#include <QPointer>
#include <QWidget>

#include <vector>

class QComboBox;
class QFormLayout;
class QLabel;
class QListWidget;
class QSpinBox;
class SpazzNewsCanvas;

/* one news piece: where it is and what it says */
struct SpazzNewsPiece {
	QString id;
	QString label;
	int w = 100, h = 50; /* size at 100%, in the 1920x1080 design space */
	QColor color;
	bool on = false;
	double x = 0, y = 0, s = 1;
	QJsonObject values; /* its words (and the ticker speed) */
};

class SpazzNewsEditor : public QDialog {
	Q_OBJECT

public:
	static void RegisterOpenProc(QWidget *mainWindow);
	static void Open(QWidget *parent, const QString &uuid);

private:
	SpazzNewsEditor(QWidget *parent, obs_source_t *source);

	void Load(const QJsonObject &config);
	QJsonObject Defaults() const;
	QJsonObject Build() const;
	void Apply();
	void Select(int index);
	void ShowFields();

	OBSWeakSource weak;
	std::vector<SpazzNewsPiece> pieces;
	int current = -1;

	SpazzNewsCanvas *canvas = nullptr;
	QListWidget *list = nullptr;
	QComboBox *theme = nullptr;
	QWidget *fieldsBox = nullptr;
	QFormLayout *fields = nullptr;
	QSpinBox *scale = nullptr;
	QLabel *where = nullptr;
	bool filling = false;
};

/* the 16:9 layout canvas: drag a piece to move it, drag its corner to
 * resize it */
class SpazzNewsCanvas : public QWidget {
	Q_OBJECT

public:
	SpazzNewsCanvas(std::vector<SpazzNewsPiece> &pieces, QWidget *parent);
	void SetSelected(int index);

signals:
	void Selected(int index);
	void Moved(int index);

protected:
	void paintEvent(QPaintEvent *) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	int heightForWidth(int w) const override { return w * 9 / 16; }
	bool hasHeightForWidth() const override { return true; }

private:
	QRectF Area() const;
	QRectF PieceRect(const SpazzNewsPiece &p) const;
	int HitTest(const QPointF &pos, bool *onHandle) const;

	std::vector<SpazzNewsPiece> &pieces;
	int selected = -1;
	int dragging = -1;
	bool resizing = false;
	QPointF grab;
	double startScale = 1;
};
