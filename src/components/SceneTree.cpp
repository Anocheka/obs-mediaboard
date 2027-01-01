#include "SceneTree.hpp"

#include "MediaStrips.hpp"

#include <QLabel>
#include <QPainter>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollBar>
#include <QStyleOptionSlider>
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

#include "moc_SceneTree.cpp"

/* A scroll bar with a handle at each end of its slider, like the timeline
 * of a video editor: pull them to see more, or less, of the list. */
class ZoomBar : public QScrollBar {
public:
	explicit ZoomBar(QWidget *parent) : QScrollBar(Qt::Vertical, parent) { setMouseTracking(true); }

	std::function<void()> grabbed;                       /* a handle is pressed */
	std::function<void(double factor, bool top)> pulled; /* since then */
	std::function<void()> reset;

	void setHandles(bool on)
	{
		handles = on;
		/* Room for both, and for moving it. */
		setStyleSheet(on ? "QScrollBar::handle:vertical { min-height: 44px; }" : "");
		update();
	}

protected:
	void paintEvent(QPaintEvent *event) override
	{
		if (!handles) {
			QScrollBar::paintEvent(event);
			return;
		}
		/* A round bar, with a round handle at each end. */
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(Qt::NoPen);
		const QRectF bar = capsule();
		QColor back = palette().color(QPalette::Text);
		back.setAlpha(isSliderDown() ? 95 : underMouse() ? 80 : 60);
		p.setBrush(back);
		p.drawRoundedRect(bar, bar.width() / 2, bar.width() / 2);
		for (bool top : {true, false}) {
			QColor color = palette().color(QPalette::Text);
			color.setAlpha((held && top == heldTop) || isOver(top) ? 255 : 165);
			p.setBrush(color);
			const double size = bar.width() - 3;
			p.drawEllipse(QRectF(bar.left() + 1.5, top ? bar.top() + 1.5 : bar.bottom() - 1.5 - size, size,
					     size));
		}
	}
	void mousePressEvent(QMouseEvent *event) override
	{
		QPoint pos = event->position().toPoint();
		int which = handles && event->button() == Qt::LeftButton ? at(pos) : 0;
		if (!which) {
			QScrollBar::mousePressEvent(event);
			return;
		}
		held = true;
		heldTop = which < 0;
		from = event->globalPosition().y();
		length = std::max(60, slider().height());
		grabbed();
		update();
	}
	void mouseMoveEvent(QMouseEvent *event) override
	{
		if (!held) {
			setCursor(handles && !isSliderDown() && at(event->position().toPoint()) ? Qt::SizeVerCursor
												: Qt::ArrowCursor);
			QScrollBar::mouseMoveEvent(event);
			update();
			return;
		}
		/* A longer slider: more of the list, so smaller items. */
		double out = event->globalPosition().y() - from;
		if (heldTop)
			out = -out;
		pulled(length / std::max(length * 0.1, length + out), heldTop);
	}
	void mouseReleaseEvent(QMouseEvent *event) override
	{
		if (held) {
			held = false;
			update();
			return;
		}
		QScrollBar::mouseReleaseEvent(event);
	}
	void mouseDoubleClickEvent(QMouseEvent *event) override
	{
		if (handles && at(event->position().toPoint()))
			reset();
		else
			QScrollBar::mouseDoubleClickEvent(event);
	}
	void leaveEvent(QEvent *event) override
	{
		QScrollBar::leaveEvent(event);
		update();
	}

private:
	bool handles = false, held = false, heldTop = false;
	double from = 0, length = 0;

	QRect slider() const
	{
		QStyleOptionSlider option;
		initStyleOption(&option);
		return style()->subControlRect(QStyle::CC_ScrollBar, &option, QStyle::SC_ScrollBarSlider, this);
	}
	QRectF capsule() const
	{
		const QRectF r = slider();
		const double w = std::clamp(width() - 2.0, 7.0, 11.0);
		return QRectF((width() - w) / 2, r.top() + 1, w, std::max(w * 2, r.height() - 2));
	}
	/* -1: the top one, 1: the bottom one */
	int at(const QPoint &pos) const
	{
		QRect r = slider();
		if (pos.y() >= r.top() - 2 && pos.y() <= r.top() + 13)
			return -1;
		return pos.y() >= r.bottom() - 13 && pos.y() <= r.bottom() + 2 ? 1 : 0;
	}
	bool isOver(bool top) const { return underMouse() && at(mapFromGlobal(QCursor::pos())) == (top ? -1 : 1); }
};

SceneTree::SceneTree(QWidget *parent_) : QListWidget(parent_)
{
	zoomBar = new ZoomBar(this);
	setVerticalScrollBar(zoomBar);
	zoomBar->grabbed = [this]() {
		grabbedSize = gridMode ? padWidth : std::max(stripHeight, MinStrip);
	};
	/* What is at the other end of the slider stays there. */
	zoomBar->pulled = [this](double factor, bool top) {
		resizeItems(grabbedSize * factor, top ? viewport()->height() - 1 : 0);
	};
	zoomBar->reset = [this]() {
		resizeItems(gridMode ? MinTileWidth : DefaultStrip, 0);
	};
	connect(&MediaStrips::instance(), &MediaStrips::ready, this, [this]() {
		if (stripsShown())
			viewport()->update();
	});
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

void SceneTree::SetStripMode(bool strip)
{
	if (strip == stripMode)
		return;
	stripMode = strip;
	layoutGrid();
	viewport()->update();
}

void SceneTree::SetSizes(int strip, int pad)
{
	strip = std::clamp(strip, MinStrip, MaxStrip);
	pad = std::clamp(pad, MinPad, MaxPad);
	if (strip == stripHeight && pad == padWidth)
		return;
	stripHeight = strip;
	padWidth = pad;
	layoutGrid();
	viewport()->update();
}

/* anchor: the height in the view where nothing moves. */
void SceneTree::resizeItems(double size, int anchor)
{
	if (preview)
		preview->hide();
	QListWidgetItem *still = itemAt(QPoint(8, anchor));
	double place = 0;
	if (still) {
		QRect r = visualItemRect(still);
		place = (double)(anchor - r.top()) / std::max(1, r.height());
	}
	int before[] = {stripHeight, padWidth};
	SetSizes(gridMode ? stripHeight : (int)std::lround(size), gridMode ? (int)std::lround(size) : padWidth);
	if (before[0] == stripHeight && before[1] == padWidth)
		return;
	if (still) {
		doItemsLayout();
		QRect r = visualItemRect(still);
		verticalScrollBar()->setValue(verticalScrollBar()->value() +
					      (int)std::lround(r.top() + place * r.height() - anchor));
	}
	emit sizesChanged(stripHeight, padWidth);
}

void SceneTree::wheelEvent(QWheelEvent *event)
{
	if (!(event->modifiers() & Qt::ControlModifier) || (!gridMode && !stripMode)) {
		QListWidget::wheelEvent(event);
		return;
	}
	double size = gridMode ? padWidth : std::max(stripHeight, MinStrip);
	double step = size * (std::pow(1.0015, event->angleDelta().y()) - 1);
	if (step != 0) /* at least a little */
		step = step > 0 ? std::max(step, 1.0) : std::min(step, -1.0);
	resizeItems(size + step, event->position().toPoint().y());
	event->accept();
}

void SceneTree::SetLine(bool over, bool names)
{
	if (over == fullHeight && names == showNames)
		return;
	fullHeight = over;
	showNames = names;
	layoutGrid();
	viewport()->update();
}

int SceneTree::themeLine() const
{
	QStyleOptionViewItem option;
	initViewItemOption(&option);
	option.features |= QStyleOptionViewItem::HasDisplay;
	option.text = "Xg";
	return std::max(fontMetrics().height() + 4,
			style()->sizeFromContents(QStyle::CT_ItemViewItem, &option, QSize(), this).height());
}

/* Another theme, font size or density in the settings of OBS. */
void SceneTree::changeEvent(QEvent *event)
{
	QListWidget::changeEvent(event);
	if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange)
		QTimer::singleShot(0, this, [this]() {
			layoutGrid();
			viewport()->update();
		});
}

int SceneTree::stripPixels() const
{
	return lineOver() ? std::max(stripHeight, themeLine()) : stripHeight;
}

QRect SceneTree::lineRect(const QRect &row) const
{
	if (!stripsShown())
		return row;
	/* At the bottom, as when it is under the filmstrip. */
	return lineOver() ? QRect(row.left(), row.top() + 3 + stripPixels() - themeLine(), row.width(), themeLine())
			  : row.adjusted(0, stripHeight + 3, 0, 0);
}

QRect SceneTree::stripRect(const QRect &row, int indent) const
{
	/* With a line under it: inside the frame that goes around both. */
	const int side = lineOver() ? 1 : 3;
	return QRect(QPoint(row.left() + side + indent, row.top() + 3),
		     QPoint(row.right() - side, row.top() + 2 + stripPixels()));
}

bool SceneTree::previewShown() const
{
	return preview && preview->isVisible();
}

/* The picture under the mouse, larger, with its time. */
void SceneTree::showPreview(const QPoint &pos)
{
	QListWidgetItem *under = stripsShown() && viewport()->rect().contains(pos) ? itemUnder(pos) : nullptr;
	QString path;
	qint64 start = 0, end = 0;
	int indent = 0;
	QRect r;
	std::shared_ptr<const MediaStrip> strip;
	if (under && mediaOf && mediaOf(indexFromItem(under), &path, &start, &end, &indent)) {
		r = stripRect(itemRect(under), indent);
		if (r.contains(pos))
			strip = MediaStrips::instance().get(path);
	}
	const bool still = strip && strip->length <= 0;
	if (!strip || strip->count < (still ? 1 : 2)) {
		if (preview)
			preview->hide();
		return;
	}
	if (!preview) {
		preview = new QLabel(this, Qt::ToolTip | Qt::FramelessWindowHint);
		preview->setAttribute(Qt::WA_TransparentForMouseEvents);
		preview->setAttribute(Qt::WA_ShowWithoutActivating);
		preview->setStyleSheet("QLabel { padding: 0; margin: 0; border: none; background: black; }");
	}
	if (end <= 0 || end > strip->length)
		end = strip->length;
	double at = start + (double)(end - start) * (pos.x() - r.left()) / std::max(1, r.width());
	/* A piece of picture: with some room around it. */
	const bool piece = strip->sheet.hasAlphaChannel();
	const int room = piece ? 10 : 0;
	QSize shown = still ? strip->pictureSize().scaled(360, 200, Qt::KeepAspectRatio) : strip->pictureSize() * 5 / 4;
	QSize size = shown + QSize(2 * room, 2 * room);
	qreal ratio = devicePixelRatioF();
	QPixmap picture(size * ratio);
	picture.setDevicePixelRatio(ratio);
	picture.fill(piece ? MediaStrip::behind() : QColor(Qt::black));
	{
		QPainter p(&picture);
		p.setRenderHints(QPainter::SmoothPixmapTransform | QPainter::Antialiasing);
		p.drawImage(QRectF(QPointF(room, room), shown), strip->sheet, QRectF(strip->pictureAt(at)));
		if (!still) {
			int s = (int)(at / 1000);
			QString time = QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
			QRect box = p.fontMetrics().boundingRect(time).adjusted(-5, -2, 5, 2);
			box.moveBottomRight(QPoint(size.width() - 4, size.height() - 4));
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 170));
			p.drawRoundedRect(box, 3, 3);
			p.setPen(Qt::white);
			p.drawText(box, Qt::AlignCenter, time);
		}
	}
	preview->setPixmap(picture);
	preview->resize(size);
	QPoint place = viewport()->mapToGlobal(QPoint(pos.x() - size.width() / 2, r.top() - size.height() - 6));
	if (QScreen *screen = this->screen()) {
		QRect all = screen->availableGeometry();
		place.setX(std::clamp(place.x(), all.left(), std::max(all.left(), all.right() - size.width())));
		if (place.y() < all.top())
			place.setY(viewport()->mapToGlobal(itemRect(under).bottomLeft()).y() + 6);
	}
	preview->move(place);
	preview->show();
}

void SceneTree::mouseMoveEvent(QMouseEvent *event)
{
	QListWidget::mouseMoveEvent(event);
	if (!stripsShown())
		return;
	showPreview(event->buttons() ? QPoint(-1, -1) : event->position().toPoint());
	viewport()->update(); /* the line under the mouse */
}

void SceneTree::mousePressEvent(QMouseEvent *event)
{
	if (preview)
		preview->hide();
	QListWidget::mousePressEvent(event);
}

bool SceneTree::viewportEvent(QEvent *event)
{
	if (preview && (event->type() == QEvent::Leave || event->type() == QEvent::Hide))
		preview->hide();
	return QListWidget::viewportEvent(event);
}

void SceneTree::scrollContentsBy(int dx, int dy)
{
	if (preview)
		preview->hide();
	QListWidget::scrollContentsBy(dx, dy);
}

void SceneTree::SetHideExtensions(bool hide)
{
	if (hide == hideExtensions)
		return;
	hideExtensions = hide;
	viewport()->update();
}

/* A copy is named "clip.mp4 2". */
QString SceneTree::shownName(const QString &name) const
{
	static const QRegularExpression extension(
		"\\.(mp3|aac|ogg|opus|wav|flac|m4a|mp4|mov|mkv|webm|avi|gif|png|jpg|jpeg|bmp|webp|tga)(?= \\d+$|$)",
		QRegularExpression::CaseInsensitiveOption);
	if (!hideExtensions)
		return name;
	QString out = name;
	out.remove(extension);
	return out.trimmed().isEmpty() ? name : out;
}

QFont SceneTree::fontFor(int tile) const
{
	QFont f = font();
	double scale = std::clamp(tile / 125.0, 0.7, 1.0);
	if (f.pointSizeF() > 0)
		f.setPointSizeF(f.pointSizeF() * scale);
	else
		f.setPixelSize(std::max(8, (int)std::lround(f.pixelSize() * scale)));
	return f;
}

QFont SceneTree::padFont() const
{
	return fontFor(tileWidth);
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
	QFontMetrics fm(font());
	zoomBar->setHandles(gridMode || stripMode);
	if (gridMode || stripMode)
		setVerticalScrollMode(ScrollPerPixel);
	else
		resetVerticalScrollMode();
	if (!gridMode) {
		bool sized = false;
		const QSize row(10, lineOver() ? stripPixels() + 6 : stripHeight + 3 + themeLine());
		for (int i = 0; i < count(); i++) {
			QVariant now = item(i)->data(Qt::SizeHintRole);
			bool strip = stripsShown() && !item(i)->data(HeaderRole).toBool();
			if (strip ? now.toSize() == row : !now.isValid())
				continue;
			item(i)->setData(Qt::SizeHintRole, strip ? QVariant(row) : QVariant());
			sized = true;
		}
		/* Always there with its handles. */
		setVerticalScrollBarPolicy(stripMode ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAsNeeded);
		if (sized)
			scheduleDelayedItemsLayout();
		return;
	}

	const int headerHeight = themeLine();
	QList<QListWidgetItem *> shown;
	for (int i = 0; i < count(); i++)
		if (!item(i)->isHidden())
			shown << item(i);

	bool changed = false;
	auto place = [&](int width) {
		int columns = std::max(1, width / padWidth);
		int tile = width / columns, column = 0;
		int text = QFontMetrics(fontFor(tile)).height();
		/* At least one line for the name, one for the buttons, and one
		 * for the time where it is above them. */
		int tileHeight = std::max((tile < 124 ? text * 2 : text) + 22 + themeLine() - fm.height(),
					  (int)(padWidth * 0.52));
		for (int i = 0; i < shown.size(); i++) {
			QListWidgetItem *it = shown[i], *next = i + 1 < shown.size() ? shown[i + 1] : nullptr;
			QSize size(width, headerHeight);
			if (it->data(HeaderRole).toBool()) {
				column = 0;
			} else {
				bool last = !next || next->data(HeaderRole).toBool() ||
					    next->data(MemberRole).toString() != it->data(MemberRole).toString();
				size = QSize(last ? width - column * tile : tile, tileHeight);
				column = last || column + 1 == columns ? 0 : column + 1;
			}
			if (it->sizeHint() != size) {
				it->setSizeHint(size);
				changed = true;
			}
		}
		tileWidth = tile;
	};

	int width = contentsRect().width() - 1;
	setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn); /* with its handles */
	width -= verticalScrollBar()->sizeHint().width();
	place(std::max(width, 40));
	if (changed) /* Qt changes the sizes, but would leave the pads where they are */
		scheduleDelayedItemsLayout();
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

QListWidgetItem *SceneTree::insertionAt(const QPoint &pos) const
{
	QListWidgetItem *under = itemUnder(pos);
	if (!under || under->data(HeaderRole).toBool())
		return under;
	QRect r = itemRect(under);
	bool before = gridMode ? pos.x() < r.center().x() : pos.y() < r.center().y();
	if (!before)
		return under;
	for (int i = row(under) - 1; i >= 0; i--)
		if (!item(i)->isHidden())
			return item(i);
	return under;
}

void SceneTree::showInsertion(QListWidgetItem *after)
{
	int at = after ? row(after) : -1;
	if (at == insertRow)
		return;
	insertRow = at;
	viewport()->update();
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
	if (QListWidgetItem *after = item(insertRow)) {
		QPainter p(viewport());
		p.setRenderHint(QPainter::Antialiasing);
		QRectF r = QRectF(itemRect(after)).adjusted(2, 1, -2, -1);
		p.setPen(QPen(palette().color(QPalette::Text), 2));
		if (after->data(HeaderRole).toBool())
			p.drawRoundedRect(r, 3, 3); /* in this group */
		else if (gridMode)
			p.drawLine(r.topRight(), r.bottomRight());
		else
			p.drawLine(QPointF(r.left() + (after->data(MemberRole).toString().isEmpty() ? 0 : 20),
					   r.bottom()),
				   r.bottomRight());
	}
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
