#pragma once

#include <QListWidget>
#include <QObject>
#include <QResizeEvent>
#include <QWidget>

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

private:
	int tileWidth = MinTileWidth;
	int dropRow = -1;
	void showDropAt(int row);

protected:
	virtual bool eventFilter(QObject *obj, QEvent *event) override;
	virtual void resizeEvent(QResizeEvent *event) override;
	virtual void startDrag(Qt::DropActions supportedActions) override;
	virtual void dropEvent(QDropEvent *event) override;
	virtual void dragMoveEvent(QDragMoveEvent *event) override;
	virtual void paintEvent(QPaintEvent *event) override;
	virtual void dragLeaveEvent(QDragLeaveEvent *event) override;
	virtual void rowsInserted(const QModelIndex &parent, int start, int end) override;
#if QT_VERSION < QT_VERSION_CHECK(6, 4, 3)
	virtual void selectionChanged(const QItemSelection &selected, const QItemSelection &deselected) override;
#endif

signals:
	void scenesReordered();
};
