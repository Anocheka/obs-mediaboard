#pragma once

#include <QListWidget>
#include <QObject>
#include <QResizeEvent>
#include <QWidget>

#include <functional>

class QLabel;
class ZoomBar;

class SceneTree : public QListWidget {
	Q_OBJECT
	Q_PROPERTY(int gridItemWidth READ GetGridItemWidth WRITE SetGridItemWidth DESIGNABLE true)
	Q_PROPERTY(int gridItemHeight READ GetGridItemHeight WRITE SetGridItemHeight DESIGNABLE true)

	bool gridMode = false;
	int maxWidth = 150;
	int itemHeight = 24;

public:
	void SetGridMode(bool grid);
	bool GetGridMode();
	/* A filmstrip above the name of each media. */
	void SetStripMode(bool strip);
	bool GetStripMode() const { return stripMode && !gridMode; }
	/* The height of the filmstrips, and about
	 * the width of the pads. */
	void SetSizes(int strip, int pad);
	static constexpr int MinStrip = 18, MaxStrip = 240, MinPad = 60, MaxPad = 420;
	static constexpr int DefaultStrip = 72;
	/* Is there a filmstrip, where, and the line under it. */
	bool stripsShown() const { return GetStripMode(); }
	/* over: the filmstrips have the whole height, with the names and the
	 * buttons on them, instead of a line under each. */
	void SetLine(bool over, bool names);
	bool lineOver() const { return stripsShown() && (fullHeight || !showNames); } /* no empty line */
	bool namesShown() const { return !stripsShown() || showNames; }
	/* A line of text in the theme of OBS, with its font and its density. */
	int themeLine() const;
	QRect stripRect(const QRect &row, int indent) const;
	QRect lineRect(const QRect &row) const;
	/* What to show for an item: false if it is not a media. */
	std::function<bool(const QModelIndex &, QString *path, qint64 *start, qint64 *end, int *indent)> mediaOf;
	bool previewShown() const;
	/* The names without .mp4, .wav... */
	void SetHideExtensions(bool hide);
	QString shownName(const QString &name) const;
	/* Smaller in narrow pads. */
	QFont padFont() const;

	void SetGridItemWidth(int width);
	void SetGridItemHeight(int height);
	int GetGridItemWidth();
	int GetGridItemHeight();

	explicit SceneTree(QWidget *parent = nullptr);

	/* Same values as in MediaRenameDelegate. */
	static constexpr int HeaderRole = Qt::UserRole + 4; /* bool: header of a group */
	static constexpr int MemberRole = Qt::UserRole + 8; /* QString: group of a media */
	static constexpr int MinTileWidth = 132;

	void layoutGrid();
	/* The part of an item that is drawn, and the item there. */
	QRect itemRect(const QRect &cell, bool header) const;
	QRect itemRect(const QListWidgetItem *item) const;
	QListWidgetItem *itemUnder(const QPoint &pos) const;
	/* What comes from elsewhere goes after this item, or in this group;
	 * nullptr: at the end. */
	QListWidgetItem *insertionAt(const QPoint &pos) const;
	void showInsertion(QListWidgetItem *after);

private:
	int tileWidth = MinTileWidth;
	bool stripMode = false;
	int stripHeight = DefaultStrip, padWidth = MinTileWidth;
	bool fullHeight = true, showNames = true;
	int stripPixels() const; /* there is always room for the buttons on it */
	ZoomBar *zoomBar;
	QLabel *preview = nullptr;
	int grabbedSize = 0;
	void resizeItems(double size, int anchor);
	void showPreview(const QPoint &pos);
	bool hideExtensions = false;
	QFont fontFor(int tile) const;
	int dropRow = -1;
	int insertRow = -1;
	void showDropAt(int row);

protected:
	virtual bool eventFilter(QObject *obj, QEvent *event) override;
	virtual void changeEvent(QEvent *event) override;
	virtual void resizeEvent(QResizeEvent *event) override;
	virtual void startDrag(Qt::DropActions supportedActions) override;
	virtual void dropEvent(QDropEvent *event) override;
	virtual void dragMoveEvent(QDragMoveEvent *event) override;
	virtual void paintEvent(QPaintEvent *event) override;
	virtual void wheelEvent(QWheelEvent *event) override;
	virtual void mouseMoveEvent(QMouseEvent *event) override;
	virtual void mousePressEvent(QMouseEvent *event) override;
	virtual bool viewportEvent(QEvent *event) override;
	virtual void scrollContentsBy(int dx, int dy) override;
	virtual void dragLeaveEvent(QDragLeaveEvent *event) override;
	virtual void rowsInserted(const QModelIndex &parent, int start, int end) override;
#if QT_VERSION < QT_VERSION_CHECK(6, 4, 3)
	virtual void selectionChanged(const QItemSelection &selected, const QItemSelection &deselected) override;
#endif

signals:
	void scenesReordered();
	/* With the handles of the scroll bar, or the wheel. */
	void sizesChanged(int strip, int pad);
};
