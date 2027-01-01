#pragma once

#include <QColor>
#include <QLineEdit>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QScrollArea>
#include <QTabBar>

#include <functional>

/* The tabs at the top of a Mediaboard. */
class BoardTabs : public QTabBar {
	Q_OBJECT

public:
	explicit BoardTabs(QWidget *list, QWidget *parent = nullptr);

	struct Tab {
		QString id;
		QString name;
		QColor color;
	};
	void setTabs(const QList<Tab> &tabs, const QString &current);
	/* The tabs where a media plays, where a sound is heard, the monitored and the
	 * muted ones. */
	void setMarks(const QSet<QString> &playing, const QSet<QString> &sounding, const QSet<QString> &monitored,
		      const QSet<QString> &muted);
	void rename(int index);
	/* A frame around the bar: a tab of another board can be dropped here. */
	void setReceiving(bool on);
	/* Whether a tab can be dragged out, to another board. */
	std::function<bool()> canLeave;
	/* What a drag from this bar carries: the id of the tab. */
	static const char *mimeType() { return "application/x-obs-mediaboard-tab"; }
	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

signals:
	void renamed(int index, const QString &name);
	void mediaDropped(int index);
	void muteClicked(int index);

protected:
	int tabHeight() const;
	QSize tabSizeHint(int index) const override;
	QSize minimumTabSizeHint(int index) const override;
	void wheelEvent(QWheelEvent *event) override;
	bool event(QEvent *event) override;
	void keyPressEvent(QKeyEvent *event) override;
	bool eventFilter(QObject *object, QEvent *event) override;
	void paintEvent(QPaintEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void mouseReleaseEvent(QMouseEvent *event) override;
	void mouseDoubleClickEvent(QMouseEvent *event) override;
	void dragEnterEvent(QDragEnterEvent *event) override;
	void dragMoveEvent(QDragMoveEvent *event) override;
	void dragLeaveEvent(QDragLeaveEvent *event) override;
	void dropEvent(QDropEvent *event) override;

private:
	QWidget *list; /* where the dragged media come from */
	QList<Tab> tabs;
	QSet<QString> playing, sounding, monitored, muted;
	int dropIndex = -1;
	bool receiving = false;
	QPointer<QLineEdit> editor; /* renaming */
	QString pressed;            /* tab under the mouse button */
	void showDrop(int index);
	QRect speakerRect(int index) const;
	int speakerAt(const QPoint &pos) const;
};

/* Shows as many tabs as there is room for, the last one cut; the others come
 * with the wheel or the trackpad. */
class BoardTabsView : public QScrollArea {
	Q_OBJECT

public:
	explicit BoardTabsView(BoardTabs *bar, QWidget *parent = nullptr);
	/* After a change of the tabs. */
	void fit();
	void showCurrent();
	bool shows(int index) const; /* the whole tab */
	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

signals:
	void overflowChanged(bool overflow);

protected:
	void wheelEvent(QWheelEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;

private:
	BoardTabs *bar;
};
