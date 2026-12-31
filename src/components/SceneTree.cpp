#include "SceneTree.hpp"

#include <QPainter>
#include <QScrollBar>
#include <QTimer>

#include "moc_SceneTree.cpp"

SceneTree::SceneTree(QWidget *parent_) : QListWidget(parent_)
{
	installEventFilter(this);
	setDragDropMode(InternalMove);
	setMovement(QListView::Snap);
	setSelectionMode(ExtendedSelection);
}

void SceneTree::SetGridMode(bool grid)
{
	parent()->setProperty("class", grid ? "list-grid" : "");
	gridMode = grid;

	if (gridMode) {
		setResizeMode(QListView::Adjust);
		setViewMode(QListView::IconMode);
		setStyleSheet("*{padding: 0; margin: 0;}");
	} else {
		setViewMode(QListView::ListMode);
		setResizeMode(QListView::Fixed);
		setStyleSheet("");
	}

	QResizeEvent event(size(), size());
	resizeEvent(&event);
}

bool SceneTree::GetGridMode()
{
	return gridMode;
}

void SceneTree::SetGridItemWidth(int width)
{
	maxWidth = width;
}

void SceneTree::SetGridItemHeight(int height)
{
	itemHeight = height;
}

int SceneTree::GetGridItemWidth()
{
	return maxWidth;
}

int SceneTree::GetGridItemHeight()
{
	return itemHeight;
}

bool SceneTree::eventFilter(QObject *obj, QEvent *event)
{
	return QObject::eventFilter(obj, event);
}

/* The grid: tiles of the same size, and each group starts on a new line under
 * its header. The last tile of a line that ends early takes what is left of
 * it, so that the next one goes below; only its tile part is drawn. */
void SceneTree::layoutGrid()
{
	if (!gridMode) {
		for (int i = 0; i < count(); i++)
			if (item(i)->data(Qt::SizeHintRole).isValid())
				item(i)->setData(Qt::SizeHintRole, QVariant());
		return;
	}

	QFontMetrics fm(font());
	const int tileHeight = fm.height() * 2 + 34, headerHeight = fm.height() + 12;
	QList<QListWidgetItem *> shown;
	for (int i = 0; i < count(); i++)
		if (!item(i)->isHidden())
			shown << item(i);

	auto place = [&](int width, bool apply) {
		int columns = std::max(1, width / MinTileWidth);
		int tile = width / columns, column = 0, height = 0;
		for (int i = 0; i < shown.size(); i++) {
			QListWidgetItem *it = shown[i], *next = i + 1 < shown.size() ? shown[i + 1] : nullptr;
			QSize size(width, headerHeight);
			if (it->data(HeaderRole).toBool()) {
				height += headerHeight;
			} else {
				bool last = !next || next->data(HeaderRole).toBool() ||
					    next->data(MemberRole).toString() != it->data(MemberRole).toString();
				if (column == 0)
					height += tileHeight;
				size = QSize(last ? width - column * tile : tile, tileHeight);
				column = last || column + 1 == columns ? 0 : column + 1;
			}
			if (apply && it->sizeHint() != size)
				it->setSizeHint(size);
		}
		if (apply)
			tileWidth = tile;
		return height;
	};

	int width = contentsRect().width() - 1;
	bool scroll = place(width, false) > contentsRect().height();
	setVerticalScrollBarPolicy(scroll ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAlwaysOff);
	if (scroll)
		width -= verticalScrollBar()->sizeHint().width();
	place(std::max(width, 40), true);
}

QRect SceneTree::itemRect(const QRect &cell, bool header) const
{
	QRect r = cell;
	if (!gridMode)
		r.setRight(std::min(r.right(), viewport()->width() - 1));
	else if (!header)
		r.setWidth(std::min(r.width(), tileWidth));
	return r;
}

QRect SceneTree::itemRect(const QListWidgetItem *item) const
{
	return itemRect(visualItemRect(item), item->data(HeaderRole).toBool());
}

QListWidgetItem *SceneTree::itemUnder(const QPoint &pos) const
{
	QListWidgetItem *item = itemAt(pos);
	return item && (!gridMode || itemRect(item).contains(pos)) ? item : nullptr;
}

void SceneTree::resizeEvent(QResizeEvent *event)
{
	layoutGrid();
	QListWidget::resizeEvent(event);
}

void SceneTree::startDrag(Qt::DropActions supportedActions)
{
	/* The grid can only move one item at a time. */
	if (gridMode && selectedIndexes().size() != 1)
		return;
	QListWidget::startDrag(supportedActions);
	showDropAt(-1);
}

void SceneTree::dropEvent(QDropEvent *event)
{
	if (event->source() != this) {
		QListWidget::dropEvent(event);
		return;
	}

	if (gridMode) {
		/* Moved here: Qt would only move the picture of the tile. */
		int from = selectedIndexes().isEmpty() ? -1 : selectedIndexes()[0].row(), to = dropRow;
		showDropAt(-1);
		event->setDropAction(Qt::IgnoreAction);
		event->accept();
		if (from >= 0 && to >= 0 && to != from && to != from + 1)
			model()->moveRow(QModelIndex(), from, QModelIndex(), to);
		return;
	}

	QListWidget::dropEvent(event);

	QTimer::singleShot(100, [this]() { emit scenesReordered(); });
}

/* Before which row the dragged tile goes. */
void SceneTree::showDropAt(int row)
{
	if (row == dropRow)
		return;
	dropRow = row;
	viewport()->update();
}

void SceneTree::dragMoveEvent(QDragMoveEvent *event)
{
	QListWidget::dragMoveEvent(event);
	if (!gridMode || event->source() != this)
		return;
	QPoint pos = event->position().toPoint();
	QListWidgetItem *under = itemAt(pos);
	if (!under) {
		showDropAt(count());
	} else {
		QRect r = itemRect(under);
		bool after = under->data(HeaderRole).toBool() ? pos.y() > r.center().y() : pos.x() > r.center().x();
		showDropAt(row(under) + (after ? 1 : 0));
	}
	event->accept();
}

void SceneTree::dragLeaveEvent(QDragLeaveEvent *event)
{
	showDropAt(-1);
	QListWidget::dragLeaveEvent(event);
}

void SceneTree::paintEvent(QPaintEvent *event)
{
	QListWidget::paintEvent(event);
	if (!gridMode || dropRow < 0 || !count())
		return;
	bool end = dropRow >= count();
	QListWidgetItem *it = item(end ? count() - 1 : dropRow);
	QRect r = itemRect(it);
	QPainter painter(viewport());
	QColor color = palette().color(QPalette::Text);
	if (it->data(HeaderRole).toBool())
		painter.fillRect(r.left() + 2, end ? r.bottom() - 1 : r.top(), r.width() - 4, 2, color);
	else
		painter.fillRect(end ? r.right() - 1 : r.left(), r.top() + 2, 2, r.height() - 4, color);
}

void SceneTree::rowsInserted(const QModelIndex &parent, int start, int end)
{
	QListWidget::rowsInserted(parent, start, end);
	layoutGrid();
}

#if QT_VERSION < QT_VERSION_CHECK(6, 4, 3)
// Workaround for QTBUG-105870. Remove once that is solved upstream.
void SceneTree::selectionChanged(const QItemSelection &selected, const QItemSelection &deselected)
{
	QListWidget::selectionChanged(selected, deselected);
	if (selectedIndexes().isEmpty() && selected.count() == 0 && deselected.count() > 0 &&
	    !property("clearing").toBool())
		setCurrentRow(deselected.indexes().front().row());
}
#endif
