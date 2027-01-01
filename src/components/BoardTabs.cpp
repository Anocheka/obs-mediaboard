#include "BoardTabs.hpp"

#include <QApplication>
#include <QDrag>
#include <QDragEnterEvent>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleOptionTab>
#include <QScrollBar>
#include <QSignalBlocker>

#include <algorithm>

#include "moc_BoardTabs.cpp"

BoardTabs::BoardTabs(QWidget *list_, QWidget *parent) : QTabBar(parent), list(list_)
{
	setMovable(true);
	setExpanding(false);
	setDrawBase(false);
	setUsesScrollButtons(false); /* see BoardTabsView */
	setAcceptDrops(true);
	setFocusPolicy(Qt::NoFocus);
	setContextMenuPolicy(Qt::CustomContextMenu);
	setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
	setMouseTracking(true);
}

void BoardTabs::setTabs(const QList<Tab> &tabs_, const QString &current)
{
	QSignalBlocker block(this);
	tabs = tabs_;
	while (count() > tabs.size())
		removeTab(count() - 1);
	while (count() < tabs.size())
		addTab(QString());
	for (int i = 0; i < tabs.size(); i++) {
		setTabText(i, QString(tabs[i].name).replace("&", "&&"));
		if (tabs[i].id == current)
			setCurrentIndex(i);
	}
	updateGeometry();
	update();
}

/* The tabs move instead of changing. */
void BoardTabs::wheelEvent(QWheelEvent *event)
{
	event->ignore();
}

void BoardTabs::setMarks(const QSet<QString> &playing_, const QSet<QString> &sounding_, const QSet<QString> &monitored_,
			 const QSet<QString> &muted_)
{
	if (playing_ == playing && sounding_ == sounding && monitored_ == monitored && muted_ == muted)
		return;
	playing = playing_;
	sounding = sounding_;
	monitored = monitored_;
	muted = muted_;
	update();
}

/* The mute button of a tab, when there are several: only there while it is
 * muted, or while a sound plays. */
QRect BoardTabs::speakerRect(int index) const
{
	QRect r = tabRect(index);
	QString id = tabs.value(index).id;
	return count() > 1 && (muted.contains(id) || sounding.contains(id))
		       ? QRect(r.right() - 24, r.top(), 22, r.height())
		       : QRect();
}

int BoardTabs::speakerAt(const QPoint &pos) const
{
	int index = tabAt(pos);
	return index >= 0 && speakerRect(index).contains(pos) ? index : -1;
}

/* As in the theme of OBS: it follows its font and its density. */
int BoardTabs::tabHeight() const
{
	QStyleOptionTab option;
	option.initFrom(this);
	option.shape = shape();
	option.text = "Xg";
	const QFontMetrics fm(font());
	const QSize text(fm.horizontalAdvance(option.text), fm.height());
	return std::max(fm.height() + 6, style()->sizeFromContents(QStyle::CT_TabBarTab, &option, text, this).height());
}

QSize BoardTabs::tabSizeHint(int index) const
{
	QFontMetrics fm(font());
	QString name = index >= 0 && index < tabs.size() ? tabs[index].name : QString();
	return QSize(std::clamp(fm.horizontalAdvance(name) + (tabs.size() > 1 ? 52 : 46), 64, 200), tabHeight());
}

/* As wide as its tabs, for the + button to come right after the last. */
QSize BoardTabs::sizeHint() const
{
	QSize size(0, tabHeight());
	for (int i = 0; i < count(); i++)
		size.rwidth() += tabSizeHint(i).width();
	return size;
}

QSize BoardTabs::minimumSizeHint() const
{
	QSize size = sizeHint();
	return QSize(std::min(size.width(), 120), size.height());
}

QSize BoardTabs::minimumTabSizeHint(int index) const
{
	return tabSizeHint(index);
}

void BoardTabs::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	QPoint mouse = mapFromGlobal(QCursor::pos());
	QColor text = palette().color(QPalette::Text);

	for (int i = 0; i < count() && i < tabs.size(); i++) {
		QRectF r = QRectF(tabRect(i)).adjusted(1, 2, -1, 0);
		bool current = i == currentIndex(), hover = underMouse() && tabRect(i).contains(mouse);
		const QColor &own = tabs[i].color;

		QColor back = own.isValid() ? own : text;
		if (own.isValid())
			back.setAlpha(current ? 255 : hover ? 130 : 85);
		else
			back.setAlpha(current ? 70 : hover ? 40 : 18);
		QColor fore = text;
		/* On its own color: black or white, the one that can be read. */
		if (own.isValid() && current)
			fore = qGray(own.rgb()) > 140 ? Qt::black : Qt::white;
		else if (!current)
			fore.setAlpha(190);

		p.setPen(Qt::NoPen);
		p.setBrush(back);
		p.drawRoundedRect(r, 4, 4);
		if (i == dropIndex) {
			p.setBrush(Qt::NoBrush);
			p.setPen(QPen(text, 2));
			p.drawRoundedRect(r.adjusted(1, 1, -1, -1), 4, 4);
		}
		if (playing.contains(tabs[i].id)) {
			QPolygonF mark;
			qreal y = r.center().y();
			mark << QPointF(r.left() + 8, y - 4) << QPointF(r.left() + 14.5, y)
			     << QPointF(r.left() + 8, y + 4);
			p.setPen(Qt::NoPen);
			p.setBrush(fore);
			p.drawPolygon(mark);
		}
		p.setPen(fore);
		QRectF area = r.adjusted(21, 0, count() > 1 ? -27 : -21, 0);
		p.drawText(area, Qt::AlignCenter,
			   fontMetrics().elidedText(tabs[i].name, Qt::ElideRight, (int)area.width() + 2));
		QRect button = speakerRect(i);
		if (button.isEmpty())
			continue;
		/* Red and crossed out when muted; green, like the headphones,
		 * when it is monitored. */
		bool off = muted.contains(tabs[i].id), listen = monitored.contains(tabs[i].id);
		QColor quiet = own.isValid() && current ? fore : text;
		quiet.setAlpha(120); /* the same under the mouse */
		QColor ink = off ? QColor(0xF0, 0x55, 0x55) : listen ? QColor(0x2F, 0xBF, 0x3F) : quiet;
		QPointF c = QRectF(button).center() + QPointF(0, 0.5);
		if (own.isValid() && (off || listen)) { /* readable on any color */
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 170));
			p.drawRoundedRect(QRectF(c.x() - 8, c.y() - 8, 19, 16), 4, 4);
		}
		QPolygonF speaker;
		speaker << c + QPointF(-5, -2) << c + QPointF(-2.5, -2) << c + QPointF(1, -5) << c + QPointF(1, 5)
			<< c + QPointF(-2.5, 2) << c + QPointF(-5, 2);
		p.setPen(Qt::NoPen);
		p.setBrush(ink);
		p.drawPolygon(speaker);
		p.setPen(QPen(ink, 1.4, Qt::SolidLine, Qt::RoundCap));
		p.setBrush(Qt::NoBrush);
		if (off) {
			p.drawLine(c + QPointF(3.5, -2.5), c + QPointF(8, 2.5));
			p.drawLine(c + QPointF(8, -2.5), c + QPointF(3.5, 2.5));
		} else {
			p.drawArc(QRectF(c.x() - 1, c.y() - 3, 6, 6), -50 * 16, 100 * 16);
			p.drawArc(QRectF(c.x() - 3, c.y() - 5.5, 11, 11), -50 * 16, 100 * 16);
		}
	}
	if (receiving) {
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(palette().color(QPalette::Highlight), 2));
		p.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 4, 4);
	}
}

void BoardTabs::rename(int index)
{
	if (index < 0 || index >= tabs.size())
		return;
	QRect r = tabRect(index);
	r.setWidth(std::max(r.width(), 110));
	QLineEdit *edit = new QLineEdit(tabs[index].name, parentWidget());
	edit->setGeometry(QRect(mapToParent(r.topLeft()), r.size()));
	edit->setStyleSheet("QLineEdit { padding: 0 4px; margin: 0; min-height: 0; }");
	edit->selectAll();
	edit->show();
	edit->setFocus();
	/* Enter or a click elsewhere: done. Esc: as before. */
	connect(edit, &QLineEdit::editingFinished, this, [this, edit, index]() {
		if (edit->property("done").toBool())
			return;
		edit->setProperty("done", true);
		QString name = edit->text().trimmed();
		if (edit->hasFocus())
			setFocus();
		edit->deleteLater();
		if (!name.isEmpty())
			emit renamed(index, name);
	});
	edit->installEventFilter(this);
	/* Few widgets here take the focus: a click elsewhere is watched. */
	editor = edit;
	qApp->installEventFilter(this);
}

bool BoardTabs::eventFilter(QObject *object, QEvent *event)
{
	if (!editor || editor->property("done").toBool()) {
		qApp->removeEventFilter(this);
		editor = nullptr;
	} else if (event->type() == QEvent::MouseButtonPress ||
		   event->type() == QEvent::NonClientAreaMouseButtonPress) {
		QPoint at = static_cast<QMouseEvent *>(event)->globalPosition().toPoint();
		if (!editor->rect().contains(editor->mapFromGlobal(at)))
			emit editor->editingFinished();
	}
	QLineEdit *edit = qobject_cast<QLineEdit *>(object);
	if (edit != editor)
		edit = nullptr;
	if (edit && event->type() == QEvent::ShortcutOverride) {
		event->accept(); /* the keys are for the name, not for the media */
		return true;
	}
	if (edit && event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
		edit->setProperty("done", true);
		edit->deleteLater();
		return true;
	}
	return QTabBar::eventFilter(object, event);
}

void BoardTabs::setReceiving(bool on)
{
	receiving = on;
	update();
}

/* Enter or F2 on the tab that was clicked: its name. */
static bool renameKey(QEvent *event)
{
	int key = static_cast<QKeyEvent *>(event)->key();
	return key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_F2;
}

bool BoardTabs::event(QEvent *event)
{
	if (event->type() == QEvent::ShortcutOverride) {
		int key = static_cast<QKeyEvent *>(event)->key();
		/* These ones are for the media of the list. */
		if (renameKey(event) || key == Qt::Key_Backspace || key == Qt::Key_Delete) {
			event->accept();
			return true;
		}
	}
	return QTabBar::event(event);
}

void BoardTabs::keyPressEvent(QKeyEvent *event)
{
	if (renameKey(event))
		rename(currentIndex());
	else
		QTabBar::keyPressEvent(event);
}

void BoardTabs::mousePressEvent(QMouseEvent *event)
{
	int speaker = speakerAt(event->position().toPoint());
	if (event->button() == Qt::LeftButton && speaker >= 0) {
		pressed.clear();
		emit muteClicked(speaker);
		return;
	}
	int index = tabAt(event->position().toPoint());
	pressed = event->button() == Qt::LeftButton && index >= 0 && index < tabs.size() ? tabs[index].id : QString();
	QTabBar::mousePressEvent(event);
	if (index >= 0)
		setFocus();
}

void BoardTabs::mouseReleaseEvent(QMouseEvent *event)
{
	pressed.clear();
	QTabBar::mouseReleaseEvent(event);
}

/* Along the bar: another place. Out of the bar: to another board. */
void BoardTabs::mouseMoveEvent(QMouseEvent *event)
{
	QPoint pos = event->position().toPoint();
	if (pressed.isEmpty() || !(event->buttons() & Qt::LeftButton) ||
	    rect().adjusted(-30, -14, 30, 14).contains(pos) || !canLeave || !canLeave()) {
		QTabBar::mouseMoveEvent(event);
		return;
	}

	QString id = pressed;
	pressed.clear();
	QMouseEvent release(QEvent::MouseButtonRelease, event->position(), event->globalPosition(), Qt::LeftButton,
			    Qt::NoButton, Qt::NoModifier);
	QTabBar::mouseReleaseEvent(&release);

	int index = 0;
	while (index < tabs.size() && tabs[index].id != id)
		index++;
	if (index >= tabs.size())
		return;

	QSize size = tabSizeHint(index);
	QPixmap picture(size * devicePixelRatioF());
	picture.setDevicePixelRatio(devicePixelRatioF());
	picture.fill(Qt::transparent);
	{
		QPainter p(&picture);
		p.setRenderHint(QPainter::Antialiasing);
		QColor back = tabs[index].color.isValid() ? tabs[index].color : palette().color(QPalette::Highlight);
		p.setPen(Qt::NoPen);
		p.setBrush(back);
		p.drawRoundedRect(QRectF(QPointF(0, 0), size), 4, 4);
		p.setPen(qGray(back.rgb()) > 140 ? Qt::black : Qt::white);
		p.setFont(font());
		p.drawText(QRect(QPoint(10, 0), size - QSize(20, 0)), Qt::AlignCenter,
			   fontMetrics().elidedText(tabs[index].name, Qt::ElideRight, size.width() - 20));
	}
	QMimeData *data = new QMimeData;
	data->setData(mimeType(), id.toUtf8());
	QDrag *drag = new QDrag(this);
	drag->setMimeData(data);
	drag->setPixmap(picture);
	drag->setHotSpot(QPoint(size.width() / 2, size.height() / 2));
	drag->exec(Qt::MoveAction);
}

void BoardTabs::mouseDoubleClickEvent(QMouseEvent *event)
{
	int index = tabAt(event->position().toPoint());
	if (event->button() != Qt::LeftButton || index < 0)
		return;
	if (speakerAt(event->position().toPoint()) >= 0)
		emit muteClicked(index); /* a second quick click */
	else
		rename(index);
}

void BoardTabs::showDrop(int index)
{
	if (index == dropIndex)
		return;
	dropIndex = index;
	update();
}

void BoardTabs::dragEnterEvent(QDragEnterEvent *event)
{
	if (event->source() == list)
		event->acceptProposedAction();
}

void BoardTabs::dragMoveEvent(QDragMoveEvent *event)
{
	int index = event->source() == list ? tabAt(event->position().toPoint()) : -1;
	showDrop(index);
	if (index >= 0)
		event->acceptProposedAction();
	else
		event->ignore();
}

void BoardTabs::dragLeaveEvent(QDragLeaveEvent *)
{
	showDrop(-1);
}

void BoardTabs::dropEvent(QDropEvent *event)
{
	int index = tabAt(event->position().toPoint());
	showDrop(-1);
	/* The list moves its media itself. */
	event->setDropAction(Qt::IgnoreAction);
	event->accept();
	if (event->source() == list && index >= 0)
		QMetaObject::invokeMethod(
			this, [this, index]() { emit mediaDropped(index); }, Qt::QueuedConnection);
}

BoardTabsView::BoardTabsView(BoardTabs *bar_, QWidget *parent) : QScrollArea(parent), bar(bar_)
{
	setFrameShape(QFrame::NoFrame);
	setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	setFocusPolicy(Qt::NoFocus);
	setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
	setStyleSheet("BoardTabsView { background: transparent; border: none; padding: 0; margin: 0; }");
	setWidget(bar);
	viewport()->setAutoFillBackground(false);
	bar->setAutoFillBackground(false);
	fit();
}

QSize BoardTabsView::sizeHint() const
{
	return bar->sizeHint();
}

QSize BoardTabsView::minimumSizeHint() const
{
	return QSize(60, bar->sizeHint().height());
}

void BoardTabsView::fit()
{
	bar->resize(bar->sizeHint());
	updateGeometry();
	emit overflowChanged(bar->width() > width());
}

bool BoardTabsView::shows(int index) const
{
	QRect r = bar->tabRect(index).translated(bar->pos());
	return r.left() >= 0 && r.right() <= viewport()->width();
}

void BoardTabsView::showCurrent()
{
	QRect r = bar->tabRect(bar->currentIndex());
	ensureVisible(r.center().x(), 0, r.width() / 2 + 12, 0);
}

void BoardTabsView::resizeEvent(QResizeEvent *event)
{
	QScrollArea::resizeEvent(event);
	emit overflowChanged(bar->width() > width());
}

/* Sideways on a trackpad; a wheel only goes up and down. */
void BoardTabsView::wheelEvent(QWheelEvent *event)
{
	QPoint d = event->pixelDelta().isNull() ? event->angleDelta() / 3 : event->pixelDelta();
	int by = std::abs(d.x()) >= std::abs(d.y()) ? d.x() : d.y();
	horizontalScrollBar()->setValue(horizontalScrollBar()->value() - by);
	event->accept();
}
