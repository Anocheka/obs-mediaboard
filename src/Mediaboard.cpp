#include "Mediaboard.hpp"
#include "ui_Mediaboard.h"

#include <obs-frontend-api.h>
#include <obs-hotkey.h>
#include <obs-module.h>
#include <util/dstr.h>
#include <util/platform.h>
#include <util/util.hpp>

#include "plugin-support.h"

#include "audio/BoardOutput.hpp"
#include "components/SceneTree.hpp"
#include "components/MediaControls.hpp"
#include "dialogs/MediaEdit.hpp"
#include "midi/MidiControl.hpp"
#include "models/MediaData.hpp"
#include "PluginSettings.hpp"

#include <algorithm>
#include <QAction>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCollator>
#include <QHash>
#include <QLabel>
#include <QPainter>
#include <QStandardPaths>
#include <QTextLayout>
#include <QToolButton>
#include <QWidgetAction>
#include <QApplication>
#include <QHBoxLayout>
#include <QSlider>
#include <QSpinBox>
#include <cmath>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QScopeGuard>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QLocale>
#include <QVBoxLayout>
#include <QInputDialog>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QWheelEvent>
#include <functional>
#include <climits>
#include <memory>
#include <tuple>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QObject>

#include "moc_Mediaboard.cpp"
#include "obs-websocket-api.h"
#include <QThread>

#define QT_UTF8(str) QString::fromUtf8(str, -1)
#define QT_TO_UTF8(str) str.toUtf8().constData()
#define QTStr(str) QString(obs_module_text(str))
#define MainStr(str) QString(obs_frontend_get_locale_string(str))

#define PRIMARY_CHANNEL 63
#define LAST_CHANNEL 40
#define MAX_VOICES 8

/* Volume bar shown over a sound after a long press: drag left/right to
 * change the volume (0-200 %), double click = 100 %, mouse wheel = +/-5 %. */
class VolumeOverlay : public QWidget {
public:
	std::function<void(int)> onChange;
	std::function<void()> onInteract;
	int value = 100;
	int dragX = 0;
	int dragValue = 100;

	VolumeOverlay(QWidget *parent) : QWidget(parent)
	{
		setAttribute(Qt::WA_NoMousePropagation);
		setCursor(Qt::SizeHorCursor);
	}

	void setValue(int v, bool notify = true)
	{
		v = std::clamp(v, 0, 200);
		if (std::abs(v - 100) <= 2 && std::abs(value - 100) > 2)
			v = 100; /* small magnet on 100 % */
		if (v == value)
			return;
		value = v;
		update();
		if (notify && onChange)
			onChange(v);
	}

	void beginDrag(int globalX)
	{
		dragX = globalX;
		dragValue = value;
	}

	void dragTo(int globalX)
	{
		/* The whole width of the bar = 200 %, relative to where the drag
		 * started (no jump when the bar appears). */
		double perPixel = 200.0 / std::max(60, width());
		setValue(dragValue + (int)std::lround((globalX - dragX) * perPixel));
		if (onInteract)
			onInteract();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);

		QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		QColor accent = palette().color(QPalette::Highlight);
		QColor bg = palette().color(QPalette::Base);
		bg.setAlpha(250);

		p.setPen(QPen(accent, 1));
		p.setBrush(bg);
		p.drawRoundedRect(r, 4, 4);

		QRectF inner = r.adjusted(2, 2, -2, -2);
		QRectF fill = inner;
		fill.setWidth(inner.width() * value / 200.0);
		QColor f = accent;
		f.setAlpha(value > 100 ? 150 : 110);
		p.setPen(Qt::NoPen);
		p.setBrush(f);
		p.drawRoundedRect(fill, 3, 3);

		/* 100 % mark */
		qreal x = inner.left() + inner.width() / 2.0;
		QColor mark = palette().color(QPalette::Text);
		mark.setAlpha(120);
		p.setPen(QPen(mark, 1));
		p.drawLine(QPointF(x, inner.top() + 1), QPointF(x, inner.top() + 4));
		p.drawLine(QPointF(x, inner.bottom() - 4), QPointF(x, inner.bottom() - 1));

		p.setPen(palette().color(QPalette::Text));
		QString text = QString("%1  %2 %").arg(QString(obs_module_text("SoundVolume"))).arg(value);
		QFontMetrics fm(font());
		if (fm.horizontalAdvance(text) > inner.width() - 4)
			text = QString("%1 %").arg(value);
		p.drawText(inner, Qt::AlignCenter, text);
	}

	void mousePressEvent(QMouseEvent *e) override
	{
		beginDrag((int)e->globalPosition().x());
		if (onInteract)
			onInteract();
	}

	void mouseMoveEvent(QMouseEvent *e) override
	{
		if (e->buttons() & Qt::LeftButton)
			dragTo((int)e->globalPosition().x());
	}

	void mouseDoubleClickEvent(QMouseEvent *) override
	{
		setValue(100);
		if (onInteract)
			onInteract();
	}

	void wheelEvent(QWheelEvent *e) override
	{
		int delta = e->angleDelta().y() != 0 ? e->angleDelta().y() : e->angleDelta().x();
		if (delta != 0)
			setValue(value + (delta > 0 ? 5 : -5));
		if (onInteract)
			onInteract();
		e->accept();
	}
};

static bool isAudioFile(const QString &path)
{
	static const QStringList audio = {"mp3",  "aac", "ogg", "oga", "opus", "wav",
					  "flac", "m4a", "wma", "aif", "aiff"};
	return audio.contains(QFileInfo(path).suffix().toLower());
}

static bool isImageFile(const QString &path)
{
	static const QStringList images = {"png", "jpg", "jpeg", "bmp", "webp", "tga", "psd", "jxr"};
	return images.contains(QFileInfo(path).suffix().toLower());
}

/* Video formats that (in practice) have no transparency. */
/* Lengths already read, in ms (0: none), with the date of the file. */
struct MediaLength {
	qint64 modified = 0;
	int64_t length = 0;
	bool seekable = true;
};
static QHash<QString, MediaLength> lengthCache;

/* Group rows linked to a folder */
enum {
	FolderRole = Qt::UserRole + 100,
	FolderAutoRole,
	FolderKnownRole, /* files already seen */
};

static bool isSupportedFile(const QString &path)
{
	static const QStringList formats = {"mp3",  "aac", "ogg", "opus", "wav", "flac", "m4a", "mp4",  "mov", "mkv",
					    "webm", "avi", "gif", "png",  "jpg", "jpeg", "bmp", "webp", "tga"};
	return formats.contains(QFileInfo(path).suffix().toLower());
}

static bool isOpaqueVideo(const QString &path)
{
	static const QStringList formats = {"mp4",  "m4v", "mkv",  "avi", "ts", "mts",
					    "m2ts", "mpg", "mpeg", "wmv", "flv"};
	return formats.contains(QFileInfo(path).suffix().toLower());
}

namespace {
/* The whole line can be clicked, not only the text. */
class MenuBox : public QCheckBox {
public:
	using QCheckBox::QCheckBox;

protected:
	bool hitButton(const QPoint &pos) const override { return rect().contains(pos); }
};

/* A click inside a menu, but on nothing to choose, doesn't close it. */
class MenuGuard : public QObject {
public:
	static void watch(QMenu *menu)
	{
		static MenuGuard guard;
		menu->installEventFilter(&guard);
		for (QMenu *sub : menu->findChildren<QMenu *>())
			sub->installEventFilter(&guard);
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override
	{
		QMenu *menu = qobject_cast<QMenu *>(watched);
		if (!menu ||
		    (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonRelease &&
		     event->type() != QEvent::MouseButtonDblClick))
			return false;
		QPoint pos = static_cast<QMouseEvent *>(event)->position().toPoint();
		if (!menu->rect().contains(pos))
			return false;
		QAction *action = menu->actionAt(pos);
		return !action || action->isSeparator() || !action->isEnabled() ||
		       qobject_cast<QWidgetAction *>(action);
	}
};
} // namespace

namespace {
std::vector<Mediaboard *> boards;

Mediaboard *primaryBoard()
{
	for (Mediaboard *b : boards) {
		if (b->boardId.isEmpty())
			return b;
	}
	return nullptr;
}

/* Each mediaboard has its own output channel (63 for the first one). */
int allocateChannel()
{
	for (int ch = PRIMARY_CHANNEL - 1; ch >= LAST_CHANNEL; ch--) {
		bool used = false;
		for (Mediaboard *b : boards) {
			if (b->outputChannel == ch)
				used = true;
		}
		if (used)
			continue;

		/* Don't steal a channel used by another plugin. */
		obs_source_t *other = obs_get_output_source(ch);
		if (other) {
			obs_source_release(other);
			continue;
		}
		return ch;
	}
	return -1;
}

Mediaboard *createBoard(const QString &id, const QString &name)
{
	int channel = allocateChannel();
	if (channel < 0)
		return nullptr;

	obs_frontend_push_ui_translation(obs_module_get_string);
	Mediaboard *sb = new Mediaboard(id, name, channel);
	obs_frontend_pop_ui_translation();

	if (!obs_frontend_add_dock_by_id(QT_TO_UTF8(sb->dockId), QT_TO_UTF8(name), sb)) {
		delete sb;
		return nullptr;
	}
	return sb;
}

void addBoardInteractive()
{
	QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());

	QString suggestion = QTStr("Mediaboard") + " " + QString::number((int)Mediaboard::all().size() + 1);
	bool ok = false;
	QString name = QInputDialog::getText(window, QTStr("NewBoard.Title"), QTStr("NewBoard.Text"), QLineEdit::Normal,
					     suggestion, &ok)
			       .trimmed();
	if (!ok || name.isEmpty())
		return;

	BPtr<char> uuid = os_generate_uuid();
	QString id = QString(uuid.Get()).left(8);

	Mediaboard *sb = createBoard(id, name);
	if (!sb) {
		QMessageBox::warning(window, QTStr("NewBoard.Title"), QTStr("NewBoard.Failed"));
		return;
	}

	sb->applyDefaults();
	sb->createSource();

	QDockWidget *dock = qobject_cast<QDockWidget *>(sb->parentWidget());
	if (dock) {
		dock->setFloating(true);
		dock->resize(320, 420);
		dock->move(window->geometry().center() - QPoint(160, 210));
		dock->show();
		dock->raise();
	}
}

/* Data saved by the versions named "Soundboard": same content, older keys. */
static void migrateLegacyKeys(obs_data_t *data)
{
	if (!data)
		return;
	static const char *keys[][2] = {{"soundboard_array", "mediaboard_array"},
					{"soundboard_extras", "mediaboard_extras"},
					{"soundboard_source", "mediaboard_source"}};
	for (auto &k : keys) {
		if (obs_data_has_user_value(data, k[1]) || !obs_data_has_user_value(data, k[0]))
			continue;
		OBSDataArrayAutoRelease a = obs_data_get_array(data, k[0]);
		OBSDataAutoRelease o = obs_data_get_obj(data, k[0]);
		if (a)
			obs_data_set_array(data, k[1], a);
		else if (o)
			obs_data_set_obj(data, k[1], o);
		obs_data_erase(data, k[0]);
	}
}

/* Filters added by the older versions. */
static void removeLegacyFilter(obs_source_t *src, const char *name)
{
	if (obs_source_t *old = obs_source_get_filter_by_name(src, name)) {
		obs_source_filter_remove(src, old);
		obs_source_release(old);
	}
}

void onSave(obs_data_t *saveData, bool saving, void *)
{
	Mediaboard *primary = primaryBoard();

	if (saving) {
		if (primary)
			primary->save(saveData);

		OBSDataArrayAutoRelease extras = obs_data_array_create();
		for (Mediaboard *b : boards) {
			if (b->boardId.isEmpty())
				continue;
			OBSDataAutoRelease data = obs_data_create();
			b->save(data.Get());
			obs_data_set_string(data, "board_id", QT_TO_UTF8(b->boardId));
			obs_data_array_push_back(extras, data);
		}
		obs_data_set_array(saveData, "mediaboard_extras", extras);
		MidiControl::instance().saveMappings(saveData);
		return;
	}

	migrateLegacyKeys(saveData);
	if (primary) {
		primary->load(saveData);
		if (!obs_data_has_user_value(saveData, "mediaboard_array")) /* new collection */
			primary->applyDefaults();
	}

	OBSDataArrayAutoRelease extras = obs_data_get_array(saveData, "mediaboard_extras");
	for (size_t i = 0; i < obs_data_array_count(extras); i++) {
		OBSDataAutoRelease data = obs_data_array_item(extras, i);
		QString id = obs_data_get_string(data, "board_id");
		QString name = obs_data_get_string(data, "board_name");
		if (id.isEmpty())
			continue;
		if (name.isEmpty())
			name = QTStr("Mediaboard");

		Mediaboard *sb = createBoard(id, name);
		if (sb)
			sb->load(data.Get());
	}
	MidiControl::instance().loadMappings(saveData);
}

/* Remove the visible copies of hidden scenes left in a saved collection. */
void removeStaleShownScenes()
{
	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);

	std::vector<obs_source_t *> stale;
	for (size_t i = 0; i < scenes.sources.num; i++) {
		obs_source_t *src = scenes.sources.array[i];
		OBSDataAutoRelease priv = obs_source_get_private_settings(src);
		bool tagged = obs_data_get_bool(priv, "mediaboard_shown_scene") ||
			      obs_data_get_bool(priv, "soundboard_shown_scene");

		/* Older copies have no tag: an empty scene named "🔊 ...". */
		bool legacyEmpty = false;
		if (!tagged &&
		    QString::fromUtf8(obs_source_get_name(src)).startsWith(QString::fromUtf8("\U0001F50A "))) {
			int count = 0;
			obs_scene_enum_items(
				obs_scene_from_source(src),
				[](obs_scene_t *, obs_sceneitem_t *, void *p) {
					(*static_cast<int *>(p))++;
					return true;
				},
				&count);
			legacyEmpty = count == 0;
		}

		if (tagged || legacyEmpty)
			stale.push_back(src);
	}

	/* Don't leave the program (or studio preview) on a removed scene. */
	if (!stale.empty()) {
		obs_source_t *fallback = nullptr;
		for (size_t i = 0; i < scenes.sources.num && !fallback; i++) {
			obs_source_t *src = scenes.sources.array[i];
			if (std::find(stale.begin(), stale.end(), src) == stale.end())
				fallback = src;
		}

		OBSSourceAutoRelease program = obs_frontend_get_current_scene();
		if (fallback && std::find(stale.begin(), stale.end(), program.Get()) != stale.end())
			obs_frontend_set_current_scene(fallback);

		if (obs_frontend_preview_program_mode_active()) {
			OBSSourceAutoRelease preview = obs_frontend_get_current_preview_scene();
			if (fallback && std::find(stale.begin(), stale.end(), preview.Get()) != stale.end())
				obs_frontend_set_current_preview_scene(fallback);
		}
	}

	for (obs_source_t *src : stale) {
		blog(LOG_INFO, "[Mediaboard] removing leftover scene '%s'", obs_source_get_name(src));
		obs_source_remove(src);
	}

	obs_frontend_source_list_free(&scenes);
}

void onEvent(enum obs_frontend_event event, void *)
{
	std::vector<Mediaboard *> list = boards;

	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		removeStaleShownScenes();
		for (Mediaboard *b : list)
			b->createSource();
		break;
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		for (Mediaboard *b : list)
			b->sceneChanged();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		/* The extra mediaboards belong to the scene collection. */
		for (Mediaboard *b : list) {
			if (b->boardId.isEmpty()) {
				b->clear();
				b->setDeleted(false); /* nothing is loaded for a new collection */
			} else {
				b->destroyBoard();
			}
		}
		break;
	default:
		break;
	};
}

obs_sceneitem_t *findSceneItem(obs_scene_t *scene, obs_source_t *src)
{
	if (!scene || !src)
		return nullptr;

	struct Data {
		obs_source_t *src;
		obs_sceneitem_t *item;
	} data{src, nullptr};

	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			Data *d = static_cast<Data *>(param);
			if (obs_sceneitem_get_source(item) == d->src) {
				d->item = item;
				return false;
			}
			return true;
		},
		&data);

	return data.item;
}

void showAllItems(obs_scene_t *scene)
{
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *) {
			if (!obs_sceneitem_visible(item))
				obs_sceneitem_set_visible(item, true);
			return true;
		},
		nullptr);
}

void copyItemTransform(obs_sceneitem_t *from, obs_sceneitem_t *to)
{
	obs_transform_info info;
	obs_sceneitem_get_info2(from, &info);
	obs_sceneitem_set_info2(to, &info);

	obs_sceneitem_crop crop;
	obs_sceneitem_get_crop(from, &crop);
	obs_sceneitem_set_crop(to, &crop);
}

void saveItemTransform(obs_sceneitem_t *item, obs_data_t *data)
{
	obs_transform_info info;
	obs_sceneitem_get_info2(item, &info);
	obs_sceneitem_crop crop;
	obs_sceneitem_get_crop(item, &crop);

	obs_data_set_vec2(data, "pos", &info.pos);
	obs_data_set_vec2(data, "scale", &info.scale);
	obs_data_set_double(data, "rot", info.rot);
	obs_data_set_int(data, "alignment", info.alignment);
	obs_data_set_int(data, "bounds_type", info.bounds_type);
	obs_data_set_int(data, "bounds_alignment", info.bounds_alignment);
	obs_data_set_vec2(data, "bounds", &info.bounds);
	obs_data_set_bool(data, "crop_to_bounds", info.crop_to_bounds);
	obs_data_set_int(data, "crop_left", crop.left);
	obs_data_set_int(data, "crop_top", crop.top);
	obs_data_set_int(data, "crop_right", crop.right);
	obs_data_set_int(data, "crop_bottom", crop.bottom);
}

void loadItemTransform(obs_sceneitem_t *item, obs_data_t *data)
{
	obs_transform_info info;
	obs_sceneitem_get_info2(item, &info);

	obs_data_get_vec2(data, "pos", &info.pos);
	obs_data_get_vec2(data, "scale", &info.scale);
	info.rot = (float)obs_data_get_double(data, "rot");
	info.alignment = (uint32_t)obs_data_get_int(data, "alignment");
	info.bounds_type = (enum obs_bounds_type)obs_data_get_int(data, "bounds_type");
	info.bounds_alignment = (uint32_t)obs_data_get_int(data, "bounds_alignment");
	obs_data_get_vec2(data, "bounds", &info.bounds);
	info.crop_to_bounds = obs_data_get_bool(data, "crop_to_bounds");
	obs_sceneitem_set_info2(item, &info);

	obs_sceneitem_crop crop;
	crop.left = (int)obs_data_get_int(data, "crop_left");
	crop.top = (int)obs_data_get_int(data, "crop_top");
	crop.right = (int)obs_data_get_int(data, "crop_right");
	crop.bottom = (int)obs_data_get_int(data, "crop_bottom");
	obs_sceneitem_set_crop(item, &crop);
}

QByteArray itemPosition(obs_sceneitem_t *item)
{
	OBSDataAutoRelease data = obs_data_create();
	saveItemTransform(item, data);
	return QByteArray(obs_data_get_json(data));
}
} // namespace

MediaObj *Mediaboard::findByName(const QString &name)
{
	for (int i = 0; i < ui->list->count(); i++) {
		MediaObj *obj = MediaObj::findByUUID(ui->list->item(i)->data(Qt::UserRole).toString());
		if (obj && obj->getName() == name)
			return obj;
	}
	return nullptr;
}

QString Mediaboard::getDefaultString(QString name)
{
	if (name.isEmpty())
		name = QTStr("Sound");

	if (!findByName(name))
		return name;

	for (int i = 2;; i++) {
		QString out = name + " " + QString::number(i);
		if (!findByName(out))
			return out;
	}
}

QString Mediaboard::uniqueSourceName(const QString &base)
{
	QString name = base;
	for (int i = 2;; i++) {
		obs_source_t *existing = obs_get_source_by_name(QT_TO_UTF8(name));
		if (!existing)
			return name;
		obs_source_release(existing);
		name = QString("%1 %2").arg(base).arg(i);
	}
}

Mediaboard::Mediaboard(const QString &id, const QString &name, int channel, QWidget *parent)
	: QWidget(parent),
	  ui(new Ui_Mediaboard),
	  boardId(id),
	  boardName(name),
	  outputChannel(channel)
{
	dockId = id.isEmpty() ? QString("MediaboardDock") : QString("MediaboardDock_%1").arg(id);
	boards.push_back(this);

	ui->setupUi(this);
	ui->list->SetGridMode(true);
	ui->mediaControls->SetSource(nullptr);   /* idle state from the start */
	ui->mediaControls->SetBarVisible(false); /* only the seek bar, for some media */
	ui->mediaControls->SetSliderVisible(false);
	timeLabel = new QLabel(this);
	timeLabel->setContentsMargins(6, 0, 0, 0);
	addToolbarMenus();
	timeAction = ui->toolbar->addWidget(timeLabel);

	for (QAction *x : ui->toolbar->actions()) {
		QWidget *temp = ui->toolbar->widgetForAction(x);

		for (QByteArray &y : x->dynamicPropertyNames()) {
			temp->setProperty(y, x->property(y));
		}
	}

	ui->list->setItemDelegate(new MediaRenameDelegate(ui->list));

	renameMedia = new QAction(MainStr("Rename"), this);
	renameMedia->setShortcutContext(Qt::WidgetWithChildrenShortcut);
	connect(renameMedia, &QAction::triggered, this, &Mediaboard::editMediaName);

#ifdef __APPLE__
	renameMedia->setShortcuts({Qt::Key_Return, Qt::Key_F2});
#else
	renameMedia->setShortcut({Qt::Key_F2});
#endif

	addAction(renameMedia);

	QAction *removeKey = new QAction(this);
	removeKey->setShortcutContext(Qt::WidgetWithChildrenShortcut);
	removeKey->setShortcuts({Qt::Key_Backspace, Qt::Key_Delete});
	connect(removeKey, &QAction::triggered, this, [this]() {
		if (!selectedRows().isEmpty())
			on_actionRemove_triggered();
	});
	addAction(removeKey);

	connect(ui->list->itemDelegate(), &QAbstractItemDelegate::closeEditor, this, &Mediaboard::mediaNameEdited);

	/* Gear button: opens a menu (properties, filters, options) instead of
	 * directly opening the sound properties. */
	ui->actionEdit->setEnabled(true);
	gearMenu = new QMenu(this);
	gearMenu->setToolTipsVisible(true);
	connect(gearMenu, &QMenu::aboutToShow, this, &Mediaboard::buildGearMenu);
	QToolButton *gearButton = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(ui->actionEdit));
	if (gearButton) {
		gearButton->setMenu(gearMenu);
		gearButton->setPopupMode(QToolButton::InstantPopup);
		gearButton->setStyleSheet("QToolButton::menu-indicator { image: none; width: 0px; }");
	}

	addMenu = new QMenu(this);
	fillAddMenu(addMenu);
	if (QToolButton *addButton = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(ui->actionAdd))) {
		addButton->setMenu(addMenu);
		addButton->setPopupMode(QToolButton::InstantPopup);
		addButton->setStyleSheet("QToolButton::menu-indicator { image: none; width: 0px; }");
	}

	/* "N sounds playing" indicator + stop all, shown when several sounds
	 * play at the same time. */
	QWidget *spacer = new QWidget(ui->toolbar);
	spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	spacerAction = ui->toolbar->addWidget(spacer);

	playingLabel = new QLabel(ui->toolbar);
	playingLabel->setStyleSheet("QLabel { padding: 0px 4px; }");
	playingLabelAction = ui->toolbar->addWidget(playingLabel);
	playingLabelAction->setVisible(false);

	stopAllAction = new QAction(QString::fromUtf8("\u23F9"), this);
	stopAllAction->setToolTip(QTStr("StopAll"));
	connect(stopAllAction, &QAction::triggered, this, &Mediaboard::stopAll);
	ui->toolbar->addAction(stopAllAction);
	QToolButton *stopAllTb = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(stopAllAction));
	if (stopAllTb) {
		stopAllTb->setToolButtonStyle(Qt::ToolButtonTextOnly);
		stopAllTb->installEventFilter(this);
		stopAllButton = stopAllTb;
	}
	stopAllAction->setVisible(false);

	/* The playback bar controls the selected sound (left click = play +
	 * select, right click = select only). */
	connect(ui->list, &QListWidget::currentItemChanged, this, [this]() {
		selectionChangedAt = QDateTime::currentMSecsSinceEpoch();
		/* A playhead placed earlier is not kept for later: a hotkey would
		 * start the media in the middle. */
		MediaObj *now = getCurrentMediaObj();
		for (auto it = cues.begin(); it != cues.end();)
			it = (!now || it.key() != now->getUUID()) ? cues.erase(it) : ++it;
		updateSeekBar();
		bindControls();
	});
	connect(ui->mediaControls, &MediaControls::idleSeek, this, [this](qint64 ms) {
		if (MediaObj *obj = getCurrentMediaObj()) {
			cues[obj->getUUID()] = ms;
			updateSeekBar();
		}
	});
	connect(ui->mediaControls, &MediaControls::playRequested, this, [this]() { play(getCurrentMediaObj()); });

	/* Click-select mode: a double click starts the sound. */
	connect(ui->list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
		if (!clickSelectMode || !doubleClickToggle || !item ||
		    (QApplication::keyboardModifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier)))
			return;
		pendingSeekTimer.stop();
		lastDoubleClickAt = QDateTime::currentMSecsSinceEpoch();
		/* Double click: start the sound, or stop / pause it if it plays. */
		MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
		obs_source_t *src = obj && doubleClickPause ? sourceForUuid(obj->getUUID()) : nullptr;
		obs_media_state state = src && !isStillSource(src) ? obs_source_media_get_state(src)
								   : OBS_MEDIA_STATE_NONE;
		if (state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED)
			togglePause(obj);
		else
			toggle(obj);
	});
	pendingSeekTimer.setSingleShot(true);
	connect(&pendingSeekTimer, &QTimer::timeout, this, [this]() { doSeek(pendingSeekUuid, pendingSeekFraction); });
	ui->list->setMouseTracking(true);

	/* Long press on a sound: volume bar over it. */
	ui->list->viewport()->installEventFilter(this);
	longPressTimer.setSingleShot(true);
	longPressTimer.setInterval(450);
	connect(&longPressTimer, &QTimer::timeout, this, &Mediaboard::showVolumeOverlay);
	overlayHideTimer.setSingleShot(true);
	overlayHideTimer.setInterval(1500);
	connect(&overlayHideTimer, &QTimer::timeout, this, [this]() {
		if (volumeOverlay && (volumeOverlay->underMouse() || volumeDragging))
			overlayHideTimer.start();
		else
			hideVolumeOverlay();
	});
	connect(ui->list->verticalScrollBar(), &QScrollBar::valueChanged, this, &Mediaboard::hideVolumeOverlay);

	connect(&progressTimer, &QTimer::timeout, this, &Mediaboard::updateProgress);
	progressTimer.start(100);

	connect(ui->list->model(), &QAbstractItemModel::rowsAboutToBeMoved, this,
		[this](const QModelIndex &, int start, int) {
			if (!movedItems.contains(ui->list->item(start)))
				movedItems << ui->list->item(start);
		});
	connect(ui->list->model(), &QAbstractItemModel::rowsMoved, this,
		[this]() { QTimer::singleShot(0, this, &Mediaboard::handleDrop); });

	connect(&engineTimer, &QTimer::timeout, this, &Mediaboard::engineTick);
	engineTimer.start(20);

	connect(&lengthTimer, &QTimer::timeout, this, [this]() {
		qint64 now = QDateTime::currentMSecsSinceEpoch();
		if (lengthProbes.empty()) {
			if (lengthQueue.isEmpty()) {
				lengthTimer.stop();
				if (lengthSort) {
					lengthSort = false;
					sortMedia(lengthGroup, SortKey::Length);
				}
				return;
			}
			lengthSince = now;
			while (!lengthQueue.isEmpty() && lengthProbes.size() < 6) {
				QString path = lengthQueue.takeFirst();
				OBSDataAutoRelease s = obs_data_create();
				obs_data_set_bool(s, "is_local_file", true);
				obs_data_set_string(s, "local_file", QT_TO_UTF8(path));
				obs_data_set_bool(s, "restart_on_activate", false);
				OBSSourceAutoRelease probe =
					obs_source_create_private("ffmpeg_source", "mediaboard-length-probe", s);
				if (!probe)
					continue;
				obs_source_set_muted(probe, true);
				lengthProbes.emplace_back(path, std::move(probe));
			}
			return;
		}
		bool late = now - lengthSince > 4000;
		for (auto it = lengthProbes.begin(); it != lengthProbes.end();) {
			int64_t length = obs_source_media_get_duration(it->second);
			if (length <= 0 && !late) {
				++it;
				continue;
			}
			/* OBS can't seek in a sound with an embedded cover. */
			bool cover = isAudioFile(it->first) && obs_source_get_width(it->second) > 0;
			lengthCache[it->first] = {QFileInfo(it->first).lastModified().toMSecsSinceEpoch(),
						  std::max<int64_t>(0, length), !cover};
			it = lengthProbes.erase(it);
		}
		showLength(ui->list->itemUnder(ui->list->viewport()->mapFromGlobal(QCursor::pos())));
		updateSeekBar();
	});

	connect(&undoTimer, &QTimer::timeout, this, &Mediaboard::tickUndo);
	undoTimer.start(500);

	folderTimer.setSingleShot(true);
	folderTimer.setInterval(1500);
	connect(&folderTimer, &QTimer::timeout, this, &Mediaboard::refreshFolders);
	connect(&folderWatcher, &QFileSystemWatcher::directoryChanged, this, [this]() { folderTimer.start(); });
}

Mediaboard::~Mediaboard()
{
	progressTimer.stop();
	undoTimer.stop();
	listeners.clear();
	lengthTimer.stop();
	lengthProbes.clear();
	clearVoices();
	boards.erase(std::remove(boards.begin(), boards.end(), this), boards.end());
}

void Mediaboard::setBoardName(const QString &name)
{
	boardName = name;

	if (QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget()))
		dock->setWindowTitle(name);

	/* Keep the names of the sources in step (extra mediaboards only: the
	 * first one keeps the name the user may already rely on). */
	if (!boardId.isEmpty() && !obs_obj_invalid(source)) {
		QString wanted = QTStr("Mediaboard") + " - " + name;
		if (wanted != obs_source_get_name(source))
			obs_source_set_name(source, QT_TO_UTF8(uniqueSourceName(wanted)));
	}

	if (shownScene) {
		obs_source_t *ss = obs_scene_get_source(shownScene);
		QString wanted = shownSceneName();
		if (wanted != obs_source_get_name(ss))
			obs_source_set_name(ss, QT_TO_UTF8(uniqueSourceName(wanted)));
	}
}

MediaObj *Mediaboard::findSound(const QString &key)
{
	for (int i = 0; i < ui->list->count(); i++) {
		MediaObj *obj = MediaObj::findByUUID(ui->list->item(i)->data(Qt::UserRole).toString());
		if (obj && (obj->getUUID() == key || obj->getName() == key))
			return obj;
	}
	/* Second chance: case-insensitive name. */
	for (int i = 0; i < ui->list->count(); i++) {
		MediaObj *obj = MediaObj::findByUUID(ui->list->item(i)->data(Qt::UserRole).toString());
		if (obj && obj->getName().compare(key, Qt::CaseInsensitive) == 0)
			return obj;
	}
	return nullptr;
}

std::vector<Mediaboard *> Mediaboard::all()
{
	std::vector<Mediaboard *> list;
	for (Mediaboard *b : boards)
		if (!b->deleted)
			list.push_back(b);
	return list;
}

QList<MediaObj *> Mediaboard::mediaObjects()
{
	QList<MediaObj *> out;
	for (const QString &u : allMediaUuids())
		if (MediaObj *o = MediaObj::findByUUID(u))
			out << o;
	return out;
}

/* percent: position of a fader, for the volumes. */
bool Mediaboard::remoteCommand(const QString &command, MediaObj *obj, int percent)
{
	if (command == "StopAll") {
		stopAll();
		return true;
	}
	if (!obj) {
		if (obs_obj_invalid(source))
			return false;
		if (command == "BoardVolume")
			setBoardVolume(percent);
		else if (command == "BoardMute")
			obs_source_set_muted(source, !obs_source_muted(source));
		else if (command == "Monitoring")
			setMonitoring(!monitoring());
		else
			return false;
		updateToolbarIcons();
		return true;
	}

	if (command == "PlayMedia")
		play(obj);
	else if (command == "ToggleMedia")
		toggle(obj);
	else if (command == "StopMedia")
		stopSound(obj);
	else if (command == "PauseMedia")
		togglePause(obj);
	else if (command == "LoopMedia")
		setMediaLoop(obj, !obj->loopEnabled());
	else if (command == "MediaVolume") {
		setVolumes({obj->getUUID()}, percent);
		undoReady = false; /* a fader would fill the undo list */
	} else
		return false;
	return true;
}

void Mediaboard::describe(obs_data_t *out)
{
	obs_data_set_string(out, "name", QT_TO_UTF8(boardName));
	obs_data_set_string(out, "id", QT_TO_UTF8(boardId));

	OBSDataArrayAutoRelease sounds = obs_data_array_create();
	QString group;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		if (isGroupItem(item)) {
			continue;
		}
		group = item->data(MediaRenameDelegate::MemberRole).toString();
		MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
		if (!obj)
			continue;

		const char *state = "stopped";
		if (obs_source_t *src = sourceForUuid(obj->getUUID())) {
			obs_media_state st = obs_source_media_get_state(src);
			state = st == OBS_MEDIA_STATE_PLAYING  ? "playing"
				: st == OBS_MEDIA_STATE_PAUSED ? "paused"
							       : "stopped";
		}

		if (obs_source_t *src = sourceForUuid(obj->getUUID())) {
			if (isStillSource(src))
				state = "playing";
		}
		OBSDataAutoRelease d = obs_data_create();
		obs_data_set_string(d, "name", QT_TO_UTF8(obj->getName()));
		obs_data_set_string(d, "uuid", QT_TO_UTF8(obj->getUUID()));
		obs_data_set_bool(d, "loop", obj->loopEnabled());
		obs_data_set_string(d, "group", QT_TO_UTF8(group));
		obs_data_set_string(d, "state", state);
		obs_data_array_push_back(sounds, d);
	}
	obs_data_set_array(out, "sounds", sounds);
}

/* ---------- Export / import ----------
 * A .mediaboard file is JSON: the board as it is saved in the scene
 * collection, plus the path of each media relative to the file, so a
 * folder holding the file and its media can be moved to another computer. */
static QString fileName(QString name)
{
	return name.replace(QRegularExpression("[^\\w\\- ]", QRegularExpression::UseUnicodePropertiesOption), "_");
}

/* Nothing is overwritten. */
static QString freeFile(const QString &folder, const QString &name)
{
	QString file;
	for (int n = 1; file.isEmpty() || QFileInfo::exists(file); n++)
		file = QDir(folder).filePath(name + (n > 1 ? QString(" %1").arg(n) : QString()) + ".mediaboard");
	return file;
}

bool Mediaboard::exportBoard()
{
	QString suggestion = QDir::home().filePath(fileName(boardName) + ".mediaboard");
	QString file = QFileDialog::getSaveFileName(this, QTStr("ExportBoard"), suggestion,
						    QTStr("BoardFile") + " (*.mediaboard)");
	if (file.isEmpty())
		return false;
	if (!file.endsWith(".mediaboard", Qt::CaseInsensitive))
		file += ".mediaboard";

	if (writeBoard(file))
		return true;
	QMessageBox::warning(this, QTStr("ExportBoard"), QTStr("Import.Failed"));
	return false;
}

bool Mediaboard::writeBoard(const QString &file, const QString &collection)
{
	OBSDataAutoRelease board = obs_data_create();
	save(board.Get());
	for (const char *key : {"dock_visible", "dock_floating", "dock_geometry", "dock_area"})
		obs_data_erase(board, key);

	QDir base = QFileInfo(file).absoluteDir();
	migrateLegacyKeys(board);
	OBSDataArrayAutoRelease media = obs_data_get_array(board, "mediaboard_array");
	for (size_t i = 0; i < obs_data_array_count(media); i++) {
		OBSDataAutoRelease m = obs_data_array_item(media, i);
		QString path = QT_UTF8(obs_data_get_string(m, "path"));
		obs_data_set_string(m, "relative_path", QT_TO_UTF8(base.relativeFilePath(path)));
	}

	OBSDataAutoRelease root = obs_data_create();
	obs_data_set_string(root, "format", "obs-media-board");
	obs_data_set_int(root, "version", 1);
	obs_data_set_obj(root, "board", board);
	if (!collection.isEmpty())
		obs_data_set_string(root, "collection", QT_TO_UTF8(collection));

	return obs_data_save_json_pretty_safe(root, QT_TO_UTF8(file), "tmp", "bak");
}

/* One file for each ticked board. */
void Mediaboard::exportSeveral()
{
	QWidget *window = static_cast<QWidget *>(obs_frontend_get_main_window());
	QDialog dialog(window);
	dialog.setWindowTitle(QTStr("ExportBoards"));
	QVBoxLayout *layout = new QVBoxLayout(&dialog);
	std::vector<std::pair<QCheckBox *, QPointer<Mediaboard>>> boxes;
	for (Mediaboard *b : all()) {
		/* Closed with its cross: still there, in the Docks menu. */
		QDockWidget *dock = qobject_cast<QDockWidget *>(b->parentWidget());
		bool open = !dock || dock->toggleViewAction()->isChecked();
		QString text = open ? b->boardName : QTStr("BoardClosed").arg(b->boardName);
		QCheckBox *box = new QCheckBox(text.replace("&", "&&"), &dialog);
		box->setChecked(open);
		layout->addWidget(box);
		boxes.emplace_back(box, b);
	}
	QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);
	if (dialog.exec() != QDialog::Accepted)
		return;

	QList<Mediaboard *> chosen;
	for (auto &b : boxes)
		if (b.first->isChecked() && b.second)
			chosen << b.second.data();
	if (chosen.isEmpty())
		return;
	if (chosen.size() == 1) {
		chosen.first()->exportBoard();
		return;
	}
	QString folder = QFileDialog::getExistingDirectory(window, QTStr("ExportBoards"), QDir::homePath());
	if (folder.isEmpty())
		return;
	for (Mediaboard *b : chosen) {
		QString file = freeFile(folder, fileName(b->boardName));
		if (!b->writeBoard(file)) {
			QMessageBox::warning(window, QTStr("ExportBoards"), QTStr("Import.Failed"));
			return;
		}
	}
}

static QDir deletedBoards()
{
	BPtr<char> path = obs_module_config_path("deleted");
	QDir dir(QT_UTF8(path.Get()));
	dir.mkpath(".");
	return dir;
}

/* The deleted boards of all the scene collections: the ticked ones come back
 * in the current one. */
void Mediaboard::showTrash()
{
	QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	QDialog dialog(window);
	dialog.setWindowTitle(QTStr("DeletedBoards"));
	QVBoxLayout *layout = new QVBoxLayout(&dialog);
	QLabel *info = new QLabel(&dialog);
	layout->addWidget(info);
	QScrollArea *area = new QScrollArea(&dialog);
	area->setWidgetResizable(true);
	area->setMinimumSize(460, 220);
	layout->addWidget(area);
	QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
	QPushButton *restore = buttons->addButton(QTStr("RestoreBoard"), QDialogButtonBox::ActionRole);
	QPushButton *copy = buttons->addButton(MainStr("Export") + "...", QDialogButtonBox::ActionRole);
	QPushButton *erase = buttons->addButton(QTStr("EmptyTrash") + "...", QDialogButtonBox::ActionRole);
	layout->addWidget(buttons);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

	auto boxes = std::make_shared<std::vector<std::pair<QCheckBox *, QString>>>();
	auto chosen = [boxes]() {
		QStringList files;
		for (auto &b : *boxes)
			if (b.first->isChecked())
				files << b.second;
		return files;
	};
	auto refresh = [=]() {
		for (QPushButton *b : {restore, copy, erase})
			b->setEnabled(!chosen().isEmpty());
	};
	auto fill = [=]() {
		boxes->clear();
		QWidget *content = new QWidget();
		QVBoxLayout *rows = new QVBoxLayout(content);
		rows->setSpacing(8);
		QDir dir = deletedBoards();
		for (const QString &file : dir.entryList({"*.mediaboard"}, QDir::Files, QDir::Name | QDir::Reversed)) {
			QStringList text{QFileInfo(file).completeBaseName().mid(20),
					 QLocale().toString(QDateTime::fromString(file.left(19), "yyyy-MM-dd HH-mm-ss"),
							    QLocale::ShortFormat)};
			OBSDataAutoRelease root = obs_data_create_from_json_file(QT_TO_UTF8(dir.filePath(file)));
			QString collection = root ? QT_UTF8(obs_data_get_string(root, "collection")) : QString();
			if (!collection.isEmpty())
				text << collection;
			QCheckBox *box = new MenuBox(text.join("  \u2013  ").replace("&", "&&"), content);
			connect(box, &QCheckBox::toggled, area, refresh);
			rows->addWidget(box);
			boxes->emplace_back(box, dir.filePath(file));
		}
		rows->addStretch();
		area->setWidget(content); /* deletes the previous one */
		info->setText(QTStr(!boxes->empty() ? "Trash.Info" : "TrashIsEmpty"));
		refresh();
	};
	connect(restore, &QPushButton::clicked, &dialog, [=]() {
		for (const QString &file : chosen()) {
			size_t before = boards.size();
			primaryBoard()->importFile(file, true);
			if (boards.size() > before)
				QFile::remove(file);
		}
		fill();
	});
	connect(copy, &QPushButton::clicked, &dialog, [=, &dialog]() {
		QString folder = QFileDialog::getExistingDirectory(&dialog, QTStr("ExportBoards"), QDir::homePath());
		if (folder.isEmpty())
			return;
		for (const QString &file : chosen())
			if (!QFile::copy(file, freeFile(folder, QFileInfo(file).completeBaseName().mid(20)))) {
				QMessageBox::warning(&dialog, QTStr("ExportBoards"), QTStr("Import.Failed"));
				return;
			}
	});
	connect(erase, &QPushButton::clicked, &dialog, [=, &dialog]() {
		if (QMessageBox::question(&dialog, QTStr("EmptyTrash"), QTStr("EmptyTrash.Text")) != QMessageBox::Yes)
			return;
		for (const QString &file : chosen())
			QFile::remove(file);
		fill();
	});
	fill();
	dialog.exec();
}

void Mediaboard::backupBoard()
{
	if (!ui->list->count())
		return;
	QDir dir = deletedBoards();
	QString name = fileName(boardName);
	BPtr<char> collection = obs_frontend_get_current_scene_collection();
	writeBoard(dir.filePath(QDateTime::currentDateTime().toString("yyyy-MM-dd HH-mm-ss ") + name + ".mediaboard"),
		   QT_UTF8(collection.Get()));
	QStringList files = dir.entryList({"*.mediaboard"}, QDir::Files, QDir::Name);
	while (files.size() > 50)
		dir.remove(files.takeFirst());
}

void Mediaboard::importBoard()
{
	QString file = QFileDialog::getOpenFileName(this, QTStr("ImportBoard"), QDir::homePath(),
						    QTStr("BoardFile") + " (*.mediaboard *.json)");
	if (!file.isEmpty())
		importFile(file, false);
}

void Mediaboard::importFile(const QString &file, bool asNewBoard)
{

	OBSDataAutoRelease root = obs_data_create_from_json_file(QT_TO_UTF8(file));
	OBSDataAutoRelease board = root ? obs_data_get_obj(root, "board") : nullptr;
	if (!board) {
		QMessageBox::warning(this, QTStr("ImportBoard"), QTStr("Import.Failed"));
		return;
	}

	/* Find the media again: saved path, then next to the file, then in a
	 * folder chosen by the user. */
	QDir base = QFileInfo(file).absoluteDir();
	migrateLegacyKeys(board);
	OBSDataArrayAutoRelease media = obs_data_get_array(board, "mediaboard_array");
	std::vector<OBSData> missing;
	for (size_t i = 0; i < obs_data_array_count(media); i++) {
		OBSDataAutoRelease m = obs_data_array_item(media, i);
		QString path = QT_UTF8(obs_data_get_string(m, "path"));
		if (QFileInfo::exists(path))
			continue;
		QString rel = QT_UTF8(obs_data_get_string(m, "relative_path"));
		QString candidate = rel.isEmpty() ? QString() : base.absoluteFilePath(rel);
		if (!candidate.isEmpty() && QFileInfo::exists(candidate)) {
			obs_data_set_string(m, "path", QT_TO_UTF8(QDir::cleanPath(candidate)));
			continue;
		}
		missing.push_back(m.Get());
	}

	if (!missing.empty()) {
		auto answer = QMessageBox::question(this, QTStr("ImportBoard"),
						    QTStr("Import.Missing").arg((int)missing.size()),
						    QMessageBox::Yes | QMessageBox::No);
		if (answer == QMessageBox::Yes) {
			QString folder = QFileDialog::getExistingDirectory(this, QTStr("ImportBoard"), base.path());
			if (!folder.isEmpty()) {
				QHash<QString, QString> found;
				QDirIterator it(folder, QDir::Files, QDirIterator::Subdirectories);
				int scanned = 0;
				while (it.hasNext() && scanned++ < 200000) {
					QString f = it.next();
					QString key = QFileInfo(f).fileName().toLower();
					if (!found.contains(key))
						found.insert(key, f);
				}
				for (OBSData &m : missing) {
					QString name =
						QFileInfo(QT_UTF8(obs_data_get_string(m, "path"))).fileName().toLower();
					if (found.contains(name))
						obs_data_set_string(m, "path", QT_TO_UTF8(found.value(name)));
				}
			}
		}
	}

	enum { AsNew, Replace, Add } mode = AsNew;
	bool withSettings = true;
	if (!asNewBoard && !deleted) {
		QDialog dialog(this);
		dialog.setWindowTitle(QTStr("ImportBoard"));
		QVBoxLayout *layout = new QVBoxLayout(&dialog);
		layout->addWidget(new QLabel(
			QTStr("Import.Question").arg(QT_UTF8(obs_data_get_string(board, "board_name"))), &dialog));
		QRadioButton *asNew = new QRadioButton(QTStr("Import.AsNew"), &dialog);
		QRadioButton *replace = new QRadioButton(QTStr("Import.Replace").arg(boardName), &dialog);
		QRadioButton *append = new QRadioButton(QTStr("Import.Add").arg(boardName), &dialog);
		QCheckBox *settings = new QCheckBox(QTStr("Import.Settings"), &dialog);
		settings->setChecked(true);
		settings->setToolTip(QTStr("Import.Settings.Tip"));
		(ui->list->count() ? asNew : replace)->setChecked(true);
		/* Added to a board, the media take its settings. */
		connect(append, &QRadioButton::toggled, settings, &QWidget::setDisabled);
		for (QWidget *w : std::initializer_list<QWidget *>{asNew, replace, append, settings})
			layout->addWidget(w);
		QDialogButtonBox *buttons =
			new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
		connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
		layout->addWidget(buttons);
		if (dialog.exec() != QDialog::Accepted)
			return;
		mode = append->isChecked() ? Add : replace->isChecked() ? Replace : AsNew;
		withSettings = settings->isChecked() && mode != Add;
	}

	if (mode == AsNew) {
		QString name = QT_UTF8(obs_data_get_string(board, "board_name"));
		if (name.isEmpty())
			name = QFileInfo(file).completeBaseName();
		BPtr<char> uuid = os_generate_uuid();
		Mediaboard *sb = createBoard(QString(uuid.Get()).left(8), name);
		if (!sb) {
			QMessageBox::warning(this, QTStr("ImportBoard"), QTStr("NewBoard.Failed"));
			return;
		}
		if (withSettings) {
			sb->loadImported(board, file);
		} else {
			sb->applyDefaults();
			sb->createSource();
			sb->importMedia(board, false);
		}
		QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		if (QDockWidget *dock = qobject_cast<QDockWidget *>(sb->parentWidget())) {
			dock->setFloating(true);
			dock->resize(320, 420);
			dock->move(window->geometry().center() - QPoint(160, 210));
			dock->show();
			dock->raise();
		}
	} else if (!withSettings) {
		importMedia(board, mode == Add);
	} else {
		backupBoard();
		obs_data_erase(board, "board_name"); /* keep this board's name */
		/* The current main source goes away with the old content. */
		OBSSource old = source.Get();
		if (old) {
			OBSDataAutoRelease sourceData = obs_data_get_obj(board, "mediaboard_source");
			if (sourceData)
				obs_data_set_string(sourceData, "name", obs_source_get_name(old));
		}
		clear();
		if (old) {
			/* Its name is for the new one. */
			obs_source_set_name(old, QT_TO_UTF8(uniqueSourceName(QTStr("Mediaboard") + " (old)")));
			obs_source_remove(old);
		}

		loadImported(board, file);
	}
}

/* The media and groups of an exported board, without its settings. */
void Mediaboard::importMedia(obs_data_t *board, bool keepCurrent)
{
	QByteArray before = boardState(false);
	OBSDataAutoRelease state = obs_data_create_from_json(before.constData());
	OBSDataArrayAutoRelease rows = keepCurrent ? obs_data_get_array(state, "rows") : obs_data_array_create();

	/* Names are used once per board. */
	QSet<QString> mediaNames, groupNames;
	for (size_t i = 0; i < obs_data_array_count(rows); i++) {
		OBSDataAutoRelease row = obs_data_array_item(rows, i);
		if (obs_data_has_user_value(row, "header"))
			groupNames.insert(QT_UTF8(obs_data_get_string(row, "header")));
		else
			mediaNames.insert(QT_UTF8(obs_data_get_string(row, "name")));
	}
	auto unique = [](QSet<QString> &names, const QString &name) {
		QString out = name;
		for (int n = 2; names.contains(out); n++)
			out = name + " " + QString::number(n);
		names.insert(out);
		return out;
	};

	struct Group {
		OBSData header;
		int before;
		std::vector<OBSData> media;
	};
	std::vector<Group> groups;
	QHash<QString, size_t> groupIndex;
	OBSDataArrayAutoRelease saved = obs_data_get_array(board, "groups");
	for (size_t i = 0; i < obs_data_array_count(saved); i++) {
		OBSDataAutoRelease g = obs_data_array_item(saved, i);
		QString name = QT_UTF8(obs_data_get_string(g, "name"));
		OBSDataAutoRelease header = obs_data_create();
		obs_data_apply(header, g);
		obs_data_set_string(header, "header", QT_TO_UTF8(unique(groupNames, name)));
		groupIndex.insert(name, groups.size());
		groups.push_back({header.Get(),
				  obs_data_has_user_value(g, "ungrouped_before")
					  ? (int)obs_data_get_int(g, "ungrouped_before")
					  : INT_MAX,
				  {}});
	}

	std::vector<OBSData> loose;
	OBSDataArrayAutoRelease media = obs_data_get_array(board, "mediaboard_array");
	for (size_t i = 0; i < obs_data_array_count(media); i++) {
		OBSDataAutoRelease m = obs_data_array_item(media, i);
		OBSDataAutoRelease row = obs_data_create();
		obs_data_apply(row, m);
		BPtr<char> uuid = os_generate_uuid();
		obs_data_set_string(row, "uuid", uuid);
		obs_data_set_string(row, "name",
				    QT_TO_UTF8(unique(mediaNames, QT_UTF8(obs_data_get_string(m, "name")))));
		auto g = groupIndex.constFind(QT_UTF8(obs_data_get_string(m, "group")));
		if (g == groupIndex.constEnd()) {
			obs_data_set_string(row, "group", "");
			loose.emplace_back(row.Get());
		} else {
			obs_data_set_string(row, "group", obs_data_get_string(groups[*g].header, "header"));
			groups[*g].media.emplace_back(row.Get());
		}
	}

	for (size_t i = 0; i <= loose.size(); i++) {
		for (Group &g : groups) {
			if (g.before != (int)i && !(i == loose.size() && g.before > (int)i))
				continue;
			obs_data_array_push_back(rows, g.header);
			for (OBSData &m : g.media)
				obs_data_array_push_back(rows, m);
		}
		if (i < loose.size())
			obs_data_array_push_back(rows, loose[i]);
	}

	obs_data_set_array(state, "rows", rows);
	restoreState(obs_data_get_json(state));
	obs_frontend_add_undo_redo_action(QT_TO_UTF8(QTStr("UndoChange").arg(boardName)), undoCallback, undoCallback,
					  before.constData(), undoState.constData(), false);
}

bool Mediaboard::loadImported(obs_data_t *board, const QString &)
{
	obs_data_set_bool(board, "keep_dock", true);

	/* A new main source: own name and id. */
	OBSDataAutoRelease sourceData = obs_data_get_obj(board, "mediaboard_source");
	if (sourceData) {
		obs_data_erase(sourceData, "uuid");
		QString wanted = QT_UTF8(obs_data_get_string(sourceData, "name"));
		if (wanted.isEmpty())
			wanted = QTStr("Mediaboard") + " - " + boardName;
		obs_data_set_string(sourceData, "name", QT_TO_UTF8(uniqueSourceName(wanted)));
	}

	load(board);
	createSource();
	return true;
}

void Mediaboard::renameBoard()
{
	bool ok = false;
	QString name = QInputDialog::getText(this, QTStr("RenameBoard.Title"), QTStr("NewBoard.Text"),
					     QLineEdit::Normal, boardName, &ok)
			       .trimmed();
	if (ok && !name.isEmpty() && name != boardName)
		setBoardName(name);
}

void Mediaboard::deleteBoard()
{
	QMessageBox box(QMessageBox::Question, QTStr("DeleteBoard.Title"), QTStr("DeleteBoard.Text").arg(boardName),
			QMessageBox::Yes | QMessageBox::No, this);
	QPushButton *exportFirst = box.addButton(QTStr("ExportBoard") + "...", QMessageBox::ActionRole);
	box.setDefaultButton(QMessageBox::No);
	int answer;
	do {
		answer = box.exec();
		if (box.clickedButton() == exportFirst)
			exportBoard(); /* then ask again */
	} while (box.clickedButton() == exportFirst);
	if (answer != QMessageBox::Yes)
		return;
	backupBoard();

	/* The first board also saves the others: it stays, empty and out of
	 * sight (no dock, no source), until another scene collection. */
	if (boardId.isEmpty()) {
		OBSDataAutoRelease empty = obs_data_create();
		obs_data_set_bool(empty, "deleted", true);
		clear();
		setBoardName(QTStr("Mediaboard"));
		load(empty.Get());
		return;
	}

	/* Destroy it once the menu that called us is gone. */
	QString id = boardId;
	QTimer::singleShot(0, qApp, [id]() {
		for (Mediaboard *b : std::vector<Mediaboard *>(boards)) {
			if (b->boardId == id) {
				b->destroyBoard();
				break;
			}
		}
	});
}

void Mediaboard::setDeleted(bool on)
{
	deleted = on;
	if (QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget()))
		dock->toggleViewAction()->setVisible(!on);
}

void Mediaboard::destroyBoard()
{
	QByteArray id = dockId.toUtf8();
	clear();
	/* Deletes the dock and this widget: nothing may run after it. */
	obs_frontend_remove_dock(id.constData());
}

MediaObj *Mediaboard::getCurrentMediaObj()
{
	QListWidgetItem *item = ui->list->currentItem();

	if (!item)
		return nullptr;

	QString uuid = item->data(Qt::UserRole).toString();
	return MediaObj::findByUUID(uuid);
}

QListWidgetItem *Mediaboard::findItem(MediaObj *obj)
{
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		QString uuid = item->data(Qt::UserRole).toString();

		if (uuid == obj->getUUID())
			return item;
	}

	return nullptr;
}

void Mediaboard::createSource()
{
	if (deleted)
		return;
	if (obs_obj_invalid(source)) {
		QString name = boardId.isEmpty() ? QTStr("Mediaboard")
						 : uniqueSourceName(QTStr("Mediaboard") + " - " + boardName);
		source = obs_source_create(BoardOutput::Id, QT_TO_UTF8(name), nullptr, nullptr);
		obs_source_set_hidden(source, true);
	}
	if (!player)
		player = obs_source_create_private("ffmpeg_source", QT_TO_UTF8(QTStr("Mediaboard")), nullptr);

	if (!scene) {
		QString name = QString("%1 [%2]").arg(QTStr("Mediaboard"), boardId.isEmpty() ? "main" : boardId);
		scene = obs_scene_create_private(QT_TO_UTF8(name));
	}
	updateMix();
	ensureMainItem();
	applyCoverFilter();

	bindControls();

	/* Keep playing (silently) while the mediaboard is excluded from the
	 * current scene, instead of restarting when it comes back. */
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_bool(settings, "restart_on_activate", false);
	obs_source_update(player, settings);
	if (monitoringLater)
		setMonitoring(true);
	monitoringLater = false;

	applyOutput();
}

void Mediaboard::sceneChanged()
{
	applyOutput();
	if (outputExcluded)
		return;

	/* Media set to start when one of their scenes comes on. */
	QString now = currentSceneName();
	for (const QString &uuid : allMediaUuids()) {
		MediaObj *o = MediaObj::findByUUID(uuid);
		if (!o || !o->getAutoPlay() || !o->getIncludeScenes().contains(now))
			continue;
		obs_source_t *s = sourceForUuid(uuid);
		if (s && (isStillSource(s) || obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING))
			continue;
		play(o);
	}
}

void Mediaboard::applyOutput()
{
	sceneNow = currentSceneName();
	bool excluded = false;

	if (!excludeScenes.empty() || !includeScenes.empty()) {
		OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
		if (scene) {
			std::string name = obs_source_get_name(scene);
			excluded = excludeScenes.count(name) > 0 ||
				   (!includeScenes.empty() && !includeScenes.count(name));
		}
	}

	bool wasExcluded = outputExcluded;
	outputExcluded = excluded;

	/* Entering an excluded scene: stop everything (a sound would otherwise
	 * stay frozen and resume when coming back to a normal scene). */
	if (excluded && !wasExcluded) {
		if (!obs_obj_invalid(player))
			obs_source_media_stop(player);
		clearVoices();
		replaces.clear();
		opaqueUnder.clear();
		gainFactor.clear();
		fades.clear();
		pendingStarts.clear();
	}

	/* Media not allowed on the new scene stop (with their fade out). */
	if (!excluded) {
		for (obs_source_t *src : activeSources()) {
			MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
			if (obj && !allowedHere(obj) && obj->getDimPercent() == 0)
				requestStop(src, false);
			else
				applyGain(src); /* dimmed (or back to normal) here */
		}
	}

	obs_scene_t *active = activeScene();
	if (active && !obs_obj_invalid(source))
		BoardOutput::setScene(source, active);
	if (active && outputChannel >= 0)
		obs_set_output_source(outputChannel, excluded ? nullptr : source.Get());
}

QString Mediaboard::currentSceneName()
{
	OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
	return scene ? QT_UTF8(obs_source_get_name(scene)) : QString();
}

bool Mediaboard::allowedHere(MediaObj *obj)
{
	return !obj || obj->allowedOnScene(currentSceneName());
}

obs_scene_t *Mediaboard::activeScene()
{
	return shownScene ? shownScene.Get() : scene.Get();
}

void Mediaboard::ensureMainItem()
{
	obs_scene_t *active = activeScene();
	if (!active || obs_obj_invalid(player))
		return;

	obs_sceneitem_t *item = findSceneItem(active, player);
	if (!item) {
		item = obs_scene_add(active, player);
		if (item && !savedTransform) {
			OBSDataAutoRelease t = obs_data_create();
			saveItemTransform(item, t);
			savedTransform = t.Get();
			obs_data_addref(savedTransform);
		}
		if (item)
			applyPosition(player, MediaObj::findByUUID(mainUuid));
	}

	/* A hidden item would also be silent. */
	if (item && !obs_sceneitem_visible(item))
		obs_sceneitem_set_visible(item, true);
}

void Mediaboard::addVoiceItem(obs_source_t *voice, MediaObj *obj)
{
	if (obs_scene_t *active = activeScene()) {
		obs_scene_add(active, voice);
		applyPosition(voice, obj);
	}
}

/* ---------- Position of each media ---------- */

void Mediaboard::applyPosition(obs_source_t *src, MediaObj *obj)
{
	obs_sceneitem_t *item = findSceneItem(activeScene(), src);
	if (!item)
		return;
	OBSDataAutoRelease own = obj && !obj->getPosition().isEmpty()
					 ? obs_data_create_from_json(obj->getPosition().constData())
					 : nullptr;
	if (own)
		loadItemTransform(item, own);
	else if (savedTransform)
		loadItemTransform(item, savedTransform);
	placed[src] = itemPosition(item);
}

/* What was moved in the shown scene since it was put there. */
void Mediaboard::storePositions()
{
	if (!shownScene)
		return;
	for (obs_source_t *src : activeSources()) {
		MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
		obs_sceneitem_t *item = findSceneItem(shownScene, src);
		auto before = placed.find(src);
		if (!obj || !item || isAudioFile(obj->getPath()) || before == placed.end())
			continue;
		QByteArray now = itemPosition(item);
		if (now == before->second)
			continue;
		before->second = now;
		obj->setPosition(now);
	}
}

void Mediaboard::setPositions(const QStringList &uuids, const QByteArray &position)
{
	for (const QString &u : uuids) {
		MediaObj *o = MediaObj::findByUUID(u);
		if (!o || isAudioFile(o->getPath()))
			continue;
		o->setPosition(position);
		if (obs_source_t *src = sourceForUuid(u))
			applyPosition(src, o);
	}
}

void Mediaboard::addPositionMenu(QMenu *parentMenu, QListWidgetItem *item)
{
	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj || isAudioFile(obj->getPath()))
		return;
	storePositions();
	QByteArray position = obj->getPosition();
	QString uuid = obj->getUUID();
	QMenu *menu = parentMenu->addMenu(QTStr("Position"));
	addShowSceneAction(menu);
	menu->addSeparator();
	if (QListWidgetItem *header = groupOf(item)) {
		QStringList members = groupUuids(header);
		menu->addAction(QTStr("PositionForGroup"), this,
				[this, members, position]() { setPositions(members, position); });
	}
	menu->addAction(QTStr("PositionForBoard"), this,
			[this, position]() { setPositions(allMediaUuids(), position); });
	menu->addAction(QTStr("PositionReset"), this, [this, uuid]() {
		    setPositions({uuid}, QByteArray());
	    })->setEnabled(!position.isEmpty());
}

void Mediaboard::addShowSceneAction(QMenu *menu)
{
	QAction *showScene = menu->addAction(QTStr("ShowHiddenScene").arg(shownSceneName()));
	menu->setToolTipsVisible(true);
	showScene->setToolTip(QTStr("ShowHiddenScene.Tip"));
	showScene->setCheckable(true);
	showScene->setChecked(shownScene.Get() != nullptr);
	showScene->setEnabled(scene.Get() != nullptr);
	connect(showScene, &QAction::toggled, this, [this](bool checked) { setSceneShown(checked); });
}

/* Not the name of the board alone: the first one has it in the Audio Mixer,
 * and OBS doesn't accept a name twice. */
QString Mediaboard::shownSceneName()
{
	return QTStr("HiddenSceneName").arg(boardName);
}

/* Puts our items of the hidden scene in the right order; items added there
 * by the user keep their place. */
void Mediaboard::applyStacking()
{
	obs_scene_t *active = activeScene();
	if (!active)
		return;

	std::vector<obs_sceneitem_t *> items; /* back to front */
	obs_scene_enum_items(
		active,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			static_cast<std::vector<obs_sceneitem_t *> *>(param)->push_back(item);
			return true;
		},
		&items);

	struct Entry {
		obs_sceneitem_t *item;
		int row;
		quint64 started;
	};
	std::vector<Entry> own;
	std::vector<size_t> slots_;
	for (size_t i = 0; i < items.size(); i++) {
		obs_source_t *src = obs_sceneitem_get_source(items[i]);
		if (!isOwnSource(src))
			continue;
		int row = INT_MAX;
		if (MediaObj *obj = MediaObj::findByUUID(uuidForSource(src)))
			if (QListWidgetItem *li = findItem(obj))
				row = ui->list->row(li);
		auto it = startOrder.find(src);
		own.push_back({items[i], row, it == startOrder.end() ? 0 : it->second});
		slots_.push_back(i);
	}
	if (own.size() < 2)
		return;

	std::stable_sort(own.begin(), own.end(), [this](const Entry &a, const Entry &b) {
		/* true: a is behind b */
		if (!allowOverlap)
			return a.started > b.started; /* the media that leaves fades out over the new one */
		if (stackByList && a.row != b.row)
			return a.row > b.row;
		return a.started < b.started;
	});

	bool changed = false;
	for (size_t i = 0; i < own.size(); i++) {
		changed |= items[slots_[i]] != own[i].item;
		items[slots_[i]] = own[i].item;
	}
	if (changed)
		obs_scene_reorder_items(active, items.data(), items.size());
}

void Mediaboard::removeSourceItems(obs_source_t *src)
{
	for (obs_scene_t *s : {scene.Get(), shownScene.Get()}) {
		if (!s)
			continue;
		while (obs_sceneitem_t *item = findSceneItem(s, src))
			obs_sceneitem_remove(item);
	}
}

void Mediaboard::setSceneShown(bool show)
{
	if (show == (shownScene.Get() != nullptr) || !scene)
		return;

	if (!show) {
		hideSceneNow();
		return;
	}

	/* Public copy of the hidden scene (same sources): it appears in the
	 * Scenes list so the cover art can be moved or resized. It is never
	 * saved in the scene collection. */
	QString name = uniqueSourceName(shownSceneName());
	shownScene = obs_scene_duplicate(scene, QT_TO_UTF8(name), OBS_SCENE_DUP_REFS);
	if (!shownScene)
		return;

	obs_source_t *ss = obs_scene_get_source(shownScene);
	obs_source_set_hidden(ss, true);
	/* OBS 32 still saves it: tag it so the copy is removed when loading. */
	OBSDataAutoRelease priv = obs_source_get_private_settings(ss);
	obs_data_set_bool(priv, "mediaboard_shown_scene", true);

	/* Removed from the Scenes list by the user: same as unchecking. */
	shownRemovedSignal.Connect(
		obs_source_get_signal_handler(ss), "remove",
		[](void *data, calldata_t *) {
			Mediaboard *sb = static_cast<Mediaboard *>(data);
			QMetaObject::invokeMethod(sb, [sb]() { sb->hideSceneNow(); }, Qt::QueuedConnection);
		},
		this);

	applyOutput();
}

void Mediaboard::hideSceneNow()
{
	if (!shownScene)
		return;

	storePositions();
	shownRemovedSignal.Disconnect();

	/* Keep the layout made in the visible scene. */
	OBSScene pub = shownScene.Get();
	obs_scene_t *priv = nullptr;
	if (scene)
		priv = obs_scene_duplicate(pub, obs_source_get_name(obs_scene_get_source(scene)),
					   OBS_SCENE_DUP_PRIVATE_REFS);

	shownScene = nullptr;
	if (priv) {
		scene = priv;
		showAllItems(scene);
	}
	ensureMainItem();
	applyStacking();
	applyCoverFilter();
	applyOutput();

	obs_source_t *ps = obs_scene_get_source(pub);
	if (!obs_source_removed(ps))
		obs_source_remove(ps);
}

bool Mediaboard::isMainActive()
{
	if (obs_obj_invalid(player) || mainUuid.isEmpty())
		return false;

	/* Just started: OBS opens the file a little later. */
	if (QDateTime::currentMSecsSinceEpoch() - mainStartedAt < 400)
		return true;

	obs_media_state state = obs_source_media_get_state(player);
	return state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED ||
	       state == OBS_MEDIA_STATE_OPENING || state == OBS_MEDIA_STATE_BUFFERING;
}

obs_source_t *Mediaboard::playOnVoice(MediaObj *obj)
{
	/* All voices busy: replace the oldest one. */
	if (voices.size() >= MAX_VOICES)
		removeVoice(0);

	bool still = isImageFile(obj->getPath());
	OBSDataAutoRelease settings = obs_data_create();
	if (still) {
		obs_data_set_string(settings, "file", QT_TO_UTF8(obj->getPath()));
	} else {
		obs_data_set_bool(settings, "is_local_file", true);
		obs_data_set_string(settings, "local_file", QT_TO_UTF8(obj->getPath()));
		obs_data_set_bool(settings, "looping", obj->loopEnabled());
		obs_data_set_bool(settings, "restart_on_activate", false);
	}

	QString name = QString("%1 (%2)").arg(QTStr("Mediaboard"), obj->getName());

	Voice v;
	v.still = still;
	v.source = obs_source_create_private(still ? "image_source" : "ffmpeg_source", QT_TO_UTF8(name), settings);
	if (!v.source)
		return nullptr;

	v.uuid = obj->getUUID();
	v.path = obj->getPath();
	setCoverFilter(v.source, v.path);

	/* Plays inside the mediaboard's hidden scene. */
	addVoiceItem(v.source, obj);

	obs_source_t *raw = v.source.Get();
	voices.push_back(std::move(v));
	updateMix();
	return raw;
}

void Mediaboard::updateMix()
{
	std::vector<obs_source_t *> media{player.Get()};
	for (auto &v : voices)
		if (!v.still)
			media.push_back(v.source.Get());
	BoardOutput::setMedia(source, media);
}

void Mediaboard::removeVoice(size_t idx)
{
	if (idx >= voices.size())
		return;

	storePositions();
	Voice &v = voices[idx];
	placed.erase(v.source.Get());

	/* Detach the playback bar before the source goes away. */
	OBSSource bound = ui->mediaControls->GetSource();
	if (bound.Get() == v.source.Get())
		ui->mediaControls->SetSource(nullptr);
	removeSourceItems(v.source);
	forgetSource(v.source);

	obs_source_media_stop(v.source);
	OBSSource gone = voices[idx].source.Get(); /* until it is out of the mix */
	voices.erase(voices.begin() + (long)idx);
	updateMix();
}

void Mediaboard::clearVoices()
{
	while (!voices.empty())
		removeVoice(voices.size() - 1);
}

void Mediaboard::stopAll()
{

	/* Second press while sounds fade out: stop right away. */
	bool fading = false;
	for (auto &f : fades) {
		if (f.second.stopAfter)
			fading = true;
	}

	for (obs_source_t *src : activeSources()) {
		if (fading)
			hardStop(src);
		else
			requestStop(src, false);
	}
	updateProgress();
}

/* ---------- Playback engine ---------- */

std::vector<obs_source_t *> Mediaboard::activeSources()
{
	std::vector<obs_source_t *> list;
	if (!obs_obj_invalid(player) && isMainActive())
		list.push_back(player.Get());
	for (auto &v : voices)
		list.push_back(v.source.Get());
	return list;
}

QString Mediaboard::uuidForSource(obs_source_t *src)
{
	if (!src)
		return QString();
	if (src == player.Get())
		return mainUuid;
	for (auto &v : voices) {
		if (v.source.Get() == src)
			return v.uuid;
	}
	return QString();
}

bool Mediaboard::isOwnSource(obs_source_t *src)
{
	if (!src)
		return false;
	if (src == player.Get())
		return true;
	for (auto &v : voices) {
		if (v.source.Get() == src)
			return true;
	}
	return false;
}

void Mediaboard::forgetSource(obs_source_t *src)
{
	gainFactor.erase(src);
	fades.erase(src);
	pendingStarts.erase(src);
	seekIssued.erase(src);
	retries.erase(src);
	unseekable.erase(src);
	seekCount.erase(src);
	startOrder.erase(src);
	opaqueUnder.erase(src);
	for (auto &r : replaces)
		r.second.erase(std::remove(r.second.begin(), r.second.end(), src), r.second.end());
}

int Mediaboard::fadeInFor(obs_source_t *src)
{
	if (crossfadeActive())
		return crossfadeMs;
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	return obj ? obj->getFadeIn() : 0;
}

int Mediaboard::fadeOutFor(obs_source_t *src)
{
	if (crossfadeActive())
		return crossfadeMs;
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	return obj ? obj->getFadeOut() : 0;
}

bool Mediaboard::isStillSource(obs_source_t *src)
{
	for (auto &v : voices) {
		if (v.source.Get() == src)
			return v.still;
	}
	return false;
}

QString Mediaboard::pathForSource(obs_source_t *src)
{
	if (src == player.Get())
		return prevPath;
	for (auto &v : voices) {
		if (v.source.Get() == src)
			return v.path;
	}
	return QString();
}

void Mediaboard::applyGain(obs_source_t *src)
{
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	float volume = obj ? obj->getVolume() : 1.0f;
	auto it = gainFactor.find(src);
	double factor = it == gainFactor.end() ? 1.0 : it->second;
	/* Outside its scenes, a media can play quieter instead of stopping. */
	double dim = 1.0;
	if (obj && !sceneNow.isEmpty() && obj->getDimPercent() > 0 && !obj->allowedOnScene(sceneNow))
		dim = obj->getDimPercent() / 100.0;
	/* Crossfade: equal power, so the level does not dip in the middle. */
	double audio = crossfadeActive() ? std::sin(std::clamp(factor, 0.0, 1.0) * 1.57079632679) : factor;
	if (!isStillSource(src))
		setSourceGain(src, (float)(volume * audio * dim));

	/* Pictures and videos fade visually too. */
	QString path = pathForSource(src);
	if (!path.isEmpty() && !isAudioFile(path))
		setFadeOpacity(src, (opaqueUnder.count(src) ? 1.0 : factor) * dim);
}

void Mediaboard::setFadeOpacity(obs_source_t *src, double factor)
{
	const char *name = "Media Board Fade";
	obs_source_t *filter = obs_source_get_filter_by_name(src, name);
	if (!filter) {
		if (factor >= 0.999)
			return;
		OBSDataAutoRelease settings = obs_data_create();
		obs_data_set_double(settings, "opacity", factor);
		filter = obs_source_create_private("color_filter_v2", name, settings);
		if (!filter)
			return;
		obs_source_filter_add(src, filter);
		obs_source_release(filter);
		return;
	}

	OBSDataAutoRelease settings = obs_source_get_settings(filter);
	if (std::fabs(obs_data_get_double(settings, "opacity") - factor) > 0.004) {
		obs_data_set_double(settings, "opacity", factor);
		obs_source_update(filter, settings);
	}
	obs_source_release(filter);
}

/* A sound (re)starts on src: silent until it really plays from its trim
 * start, then fade in. */
/* The trimmed start, or later if the playhead was placed there. */
int64_t Mediaboard::startPoint(MediaObj *obj)
{
	if (!obj)
		return 0;
	int64_t start = std::max(obj->getTrimStart(), cues.value(obj->getUUID(), 0));
	return obj->getTrimEnd() > 0 && start >= obj->getTrimEnd() ? obj->getTrimStart() : start;
}

void Mediaboard::beginStart(obs_source_t *src)
{
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	bool trimmed = startPoint(obj) > 0;

	fades.erase(src);
	opaqueUnder.erase(src);
	if (trimmed || fadeInFor(src) > 0) {
		gainFactor[src] = 0.0;
		pendingStarts[src] = QDateTime::currentMSecsSinceEpoch();
	} else {
		gainFactor[src] = 1.0;
		pendingStarts.erase(src);
	}
	applyGain(src);
}

void Mediaboard::startFade(obs_source_t *src, double to, int ms, bool stopAfter)
{
	auto it = gainFactor.find(src);
	double from = it == gainFactor.end() ? 1.0 : it->second;
	if (to < 1.0)
		opaqueUnder.erase(src);

	if (ms <= 0) {
		fades.erase(src);
		gainFactor[src] = to;
		applyGain(src);
		if (stopAfter)
			hardStop(src);
		return;
	}

	fades[src] = Fade{from, to, QDateTime::currentMSecsSinceEpoch(), ms, stopAfter};
}

void Mediaboard::requestStop(obs_source_t *src, bool immediateIfFading)
{
	if (!isOwnSource(src))
		return;

	auto it = fades.find(src);
	if (it != fades.end() && it->second.stopAfter) {
		if (immediateIfFading)
			hardStop(src); /* stop pressed again during the fade */
		return;
	}

	int out = fadeOutFor(src);
	if (out > 0 && (isStillSource(src) || obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING)) {
		pendingStarts.erase(src);
		startFade(src, 0.0, out, true);
	} else {
		hardStop(src);
	}
}

void Mediaboard::hardStop(obs_source_t *src)
{
	forgetSource(src);

	for (size_t i = 0; i < voices.size(); i++) {
		if (voices[i].source.Get() == src) {
			removeVoice(i);
			return;
		}
	}

	if (src == player.Get()) {
		mainStartedAt = 0;
		obs_source_media_stop(player);
	}
}

static constexpr int EngineMs = 20, ProgressMs = 100, IdleMs = 400;

void Mediaboard::wake()
{
	if (engineTimer.interval() != EngineMs)
		engineTimer.setInterval(EngineMs);
	if (progressTimer.interval() != ProgressMs)
		progressTimer.setInterval(ProgressMs);
}

static bool sceneInProgram(obs_scene_t *scene)
{
	OBSSourceAutoRelease program = obs_frontend_get_current_scene();
	struct Search {
		obs_source_t *wanted;
		bool found;
	} search{obs_scene_get_source(scene), false};
	if (!program)
		return false;
	search.found = program == search.wanted;
	obs_source_enum_active_tree(
		program,
		[](obs_source_t *, obs_source_t *child, void *param) {
			Search *s = static_cast<Search *>(param);
			s->found = s->found || child == s->wanted;
		},
		&search);
	return search.found;
}

void Mediaboard::engineTick()
{
	qint64 now = QDateTime::currentMSecsSinceEpoch();
	std::vector<obs_source_t *> toStop, toFade;

	tickListen(now);
	if (shownScene) /* on air as a normal scene */
		BoardOutput::setBypass(source, sceneInProgram(shownScene));
	else
		BoardOutput::setBypass(source, false);

	/* Starts: jump to the trim start, then fade in. */
	for (auto it = pendingStarts.begin(); it != pendingStarts.end();) {
		obs_source_t *src = it->first;
		if (!isOwnSource(src)) {
			it = pendingStarts.erase(it);
			continue;
		}
		if (now - it->second > 5000) {
			gainFactor[src] = 1.0;
			applyGain(src);
			it = pendingStarts.erase(it);
			continue;
		}
		if (isStillSource(src)) {
			it = pendingStarts.erase(it);
			startFade(src, 1.0, fadeInFor(src), false);
			continue;
		}
		/* OBS loads the new file a little later: until then, this is still
		 * the end of the previous one. */
		if (src == player.Get() && !unseekable.count(src) && !seekIssued.count(src)) {
			MediaObj *o = MediaObj::findByUUID(mainUuid);
			int64_t limit = (now - it->second) + 300 + startPoint(o);
			if (obs_source_media_get_time(src) > limit) {
				++it;
				continue;
			}
		}
		obs_media_state state = obs_source_media_get_state(src);
		if (state != OBS_MEDIA_STATE_PLAYING) {
			/* A seek sent too early can end the file: start it again. */
			if ((state == OBS_MEDIA_STATE_ENDED || state == OBS_MEDIA_STATE_STOPPED) &&
			    seekIssued.count(src)) {
				seekIssued.erase(src);
				obs_source_media_restart(src);
				if (retries[src]++ >= 1) {
					/* OBS cannot seek in this file (e.g. an MP3 with an
					 * embedded cover): play it from the beginning. */
					blog(LOG_WARNING, "[Mediaboard] cannot seek in this file, trim start ignored");
					unseekable.insert(src);
					retries.erase(src);
					it = pendingStarts.erase(it);
					startFade(src, 1.0, fadeInFor(src), false);
					continue;
				}
			}
			++it;
			continue;
		}

		MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
		int64_t trimStart = startPoint(obj);
		int64_t time = obs_source_media_get_time(src);
		if (trimStart > 0 && time < trimStart - 250 && !unseekable.count(src)) {
			/* Seek once the file really plays (the seek is asynchronous). */
			auto sit = seekIssued.find(src);
			qint64 last = sit == seekIssued.end() ? 0 : sit->second;
			if (time > 0 && now - it->second > 150 && now - last > 700) {
				/* Seeks land on key frames: a video with few of them
				 * can't start later. Play from where it is. */
				if (seekCount[src]++ >= 2) {
					seekCount.erase(src);
					unseekable.insert(src);
					it = pendingStarts.erase(it);
					startFade(src, 1.0, fadeInFor(src), false);
					continue;
				}
				obs_source_media_set_time(src, trimStart);
				seekIssued[src] = now;
			}
			++it;
			continue;
		}
		/* The time jumps at once, the picture a little later. */
		auto issued = seekIssued.find(src);
		if (issued != seekIssued.end() && now - issued->second < 200 && !isAudioFile(pathForSource(src))) {
			++it;
			continue;
		}
		retries.erase(src);
		seekIssued.erase(src);
		seekCount.erase(src);
		if (obj)
			cues.remove(obj->getUUID());

		it = pendingStarts.erase(it);
		startFade(src, 1.0, fadeInFor(src), false);
	}

	/* The media that were replaced leave when the new one really starts. */
	for (auto it = replaces.begin(); it != replaces.end();) {
		obs_source_t *src = it->first;
		if (pendingStarts.count(src) && isOwnSource(src)) {
			++it;
			continue;
		}
		std::vector<obs_source_t *> olds = it->second;
		it = replaces.erase(it);
		for (obs_source_t *old : olds) {
			if (!isOwnSource(old))
				continue;
			/* Video to video: the new one is fully there under the old
			 * one, so the program is not seen through the crossfade. */
			if (crossfadeActive() && isOwnSource(src) && isOpaqueVideo(pathForSource(src)) &&
			    isOpaqueVideo(pathForSource(old))) {
				opaqueUnder.insert(src);
				applyGain(src);
			}
			toFade.push_back(old);
		}
	}
	for (obs_source_t *old : toFade)
		requestStop(old, false);

	/* Trim end, loops inside the trimmed part, fade out before the end. */
	for (obs_source_t *src : activeSources()) {
		if (pendingStarts.count(src) || obs_source_media_get_state(src) != OBS_MEDIA_STATE_PLAYING)
			continue;

		MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
		if (!obj)
			continue;

		int64_t time = obs_source_media_get_time(src);
		int64_t duration = obs_source_media_get_duration(src);
		int64_t trimStart = obj->getTrimStart();
		int64_t trimEnd = obj->getTrimEnd();
		int64_t end = trimEnd > 0 ? (duration > 0 ? std::min(trimEnd, duration) : trimEnd) : duration;
		bool loop = obj->loopEnabled();

		if (loop && trimStart > 0 && time < trimStart - 250 && !unseekable.count(src)) {
			qint64 &last = seekIssued[src];
			if (now - last > 700) {
				obs_source_media_set_time(src, trimStart); /* the file looped to 0 */
				last = now;
			}
			continue;
		}
		if (trimEnd > 0 && time >= trimEnd) {
			if (loop)
				obs_source_media_set_time(src, trimStart);
			else
				toStop.push_back(src);
			continue;
		}
		int out = fadeOutFor(src);
		if (!loop && out > 0 && end > 0 && !fades.count(src) && end - time <= out)
			startFade(src, 0.0, (int)std::max<int64_t>(1, end - time), true);
	}

	/* Fades */
	for (auto it = fades.begin(); it != fades.end();) {
		obs_source_t *src = it->first;
		Fade &f = it->second;
		if (!isOwnSource(src)) {
			it = fades.erase(it);
			continue;
		}

		double t = std::clamp((double)(now - f.start) / (double)f.duration, 0.0, 1.0);
		gainFactor[src] = f.from + (f.to - f.from) * t;
		applyGain(src);

		if (t >= 1.0) {
			if (f.stopAfter)
				toStop.push_back(src);
			it = fades.erase(it);
		} else {
			++it;
		}
	}

	for (obs_source_t *src : toStop) {
		if (isOwnSource(src))
			hardStop(src);
	}
	if (!toStop.empty())
		updateProgress();

	/* Nothing plays: look rarely, wake() brings the full pace back. */
	bool busy = !pendingStarts.empty() || !replaces.empty() || !fades.empty() || !activeSources().empty();
	if (!busy && engineTimer.interval() != IdleMs)
		engineTimer.setInterval(IdleMs);
	else if (busy)
		wake();
}

void Mediaboard::openFilters()
{
	if (!obs_obj_invalid(source))
		obs_frontend_open_source_filters(source);
}

void Mediaboard::updateProgress()
{
	updateSeekBar();
	/* Release voices that finished playing. */
	for (size_t i = voices.size(); i-- > 0;) {
		obs_media_state state = obs_source_media_get_state(voices[i].source);
		if (state == OBS_MEDIA_STATE_ENDED || state == OBS_MEDIA_STATE_STOPPED ||
		    state == OBS_MEDIA_STATE_ERROR)
			removeVoice(i);
	}

	struct Info {
		double progress;
		qlonglong remaining;
		bool paused;
	};
	QHash<QString, Info> playing;

	auto collect = [&](obs_source_t *src, const QString &uuid) {
		if (!src || uuid.isEmpty())
			return;

		if (isStillSource(src)) {
			playing.insert(uuid, {1.0, -1, false});
			return;
		}

		obs_media_state state = obs_source_media_get_state(src);
		if (state != OBS_MEDIA_STATE_PLAYING && state != OBS_MEDIA_STATE_PAUSED)
			return;

		int64_t duration = obs_source_media_get_duration(src);
		int64_t time = obs_source_media_get_time(src);

		/* Progress inside the trimmed part. */
		int64_t begin = 0, end = duration;
		if (MediaObj *o = MediaObj::findByUUID(uuid)) {
			begin = o->getTrimStart();
			if (o->getTrimEnd() > 0)
				end = duration > 0 ? std::min(o->getTrimEnd(), duration) : o->getTrimEnd();
		}
		int64_t span = end - begin;
		double progress = span > 0 ? (double)(time - begin) / (double)span : 0.0;
		progress = std::clamp(progress, 0.0, 1.0);

		playing.insert(uuid, {progress, (qlonglong)std::max<int64_t>(0, end - time),
				      state == OBS_MEDIA_STATE_PAUSED});
	};

	if (!obs_obj_invalid(player))
		collect(player, mainUuid);
	for (auto &v : voices)
		collect(v.source, v.uuid);

	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		QString uuid = item->data(Qt::UserRole).toString();

		auto it = playing.find(uuid);
		if (it != playing.end()) {
			if (item->data(MediaRenameDelegate::ProgressRole).toDouble() != it->progress ||
			    !item->data(MediaRenameDelegate::ProgressRole).isValid())
				item->setData(MediaRenameDelegate::ProgressRole, it->progress);
			if (item->data(MediaRenameDelegate::RemainingRole).toLongLong() / 1000 != it->remaining / 1000)
				item->setData(MediaRenameDelegate::RemainingRole, it->remaining);
			if (item->data(MediaRenameDelegate::PausedRole).toBool() != it->paused)
				item->setData(MediaRenameDelegate::PausedRole, it->paused);
		} else if (item->data(MediaRenameDelegate::ProgressRole).isValid()) {
			item->setData(MediaRenameDelegate::ProgressRole, QVariant());
			item->setData(MediaRenameDelegate::RemainingRole, QVariant());
			item->setData(MediaRenameDelegate::PausedRole, QVariant());
		}
	}

	int count = (int)playing.size();
	if (count == 0 && progressTimer.interval() != IdleMs)
		progressTimer.setInterval(IdleMs);
	bool several = count >= 2;
	bool showLabel = several || outputExcluded;
	if (stopAllAction->isVisible() != several)
		stopAllAction->setVisible(several);

	if (showLabel) {
		QString full, compact, tiny;
		if (outputExcluded) {
			full = QTStr("ExcludedHere");
			compact = QTStr("ExcludedShort");
			tiny = QString::fromUtf8("\u2298");
		} else if (hoverStopAll) {
			full = QTStr("StopAll");
			compact = QTStr("StopAllShort");
			tiny = QTStr("StopAllTiny");
		} else {
			full = QTStr("SoundsPlaying").arg(count);
			compact = QString::fromUtf8("\u25B6 %1").arg(count);
			tiny = compact;
		}

		/* Narrow dock: use the short text so the label and the stop
		 * button stay in the toolbar instead of the overflow menu. */
		int available = toolbarRoom({playingLabelAction, spacerAction}) - 20;
		QFontMetrics fm(playingLabel->font());
		QString text = fm.horizontalAdvance(full) + 8 <= available      ? full
			       : fm.horizontalAdvance(compact) + 8 <= available ? compact
										: tiny;

		if (playingLabel->text() != text)
			playingLabel->setText(text);
		if (playingLabel->toolTip() != full)
			playingLabel->setToolTip(full);
	}

	if (playingLabelAction->isVisible() != showLabel)
		playingLabelAction->setVisible(showLabel);
	updateToolbarIcons();

	bindControls();
}

void Mediaboard::bindControls()
{
	obs_source_t *desired = nullptr;
	MediaObj *obj = getCurrentMediaObj();

	if (obj) {
		QString uuid = obj->getUUID();
		for (auto &v : voices) {
			if (v.uuid == uuid) {
				desired = v.source.Get();
				break;
			}
		}
		if (!desired && uuid == mainUuid && isMainActive())
			desired = player.Get();
	}

	OBSSource bound = ui->mediaControls->GetSource();
	if (bound.Get() != desired)
		ui->mediaControls->SetSource(desired);
}

/* Only what is about the whole board: the media have the menu of the right
 * click, whatever is selected. */
void Mediaboard::buildGearMenu()
{
	/* clear() keeps the submenus. */
	for (QMenu *old : gearMenu->findChildren<QMenu *>(QString(), Qt::FindDirectChildrenOnly))
		old->deleteLater();
	gearMenu->clear();

	fillAddMenu(gearMenu->addMenu(QTStr("Add")));
	addListenMenu(gearMenu);

	/* Playback */
	QMenu *playMenu = gearMenu->addMenu(QTStr("Playback"));
	playMenu->setToolTipsVisible(true);
	playMenu->addAction(QTStr("StopAll"), this, &Mediaboard::stopAll);
	playMenu->addSeparator();
	addFadesMenu(playMenu, {}, QTStr("FadesDefault"), true);
	playMenu->addSeparator();
	playMenu->addAction(QTStr("WhenMediaStarts"))->setEnabled(false);
	auto modes = addMenuChoice(playMenu, {QTStr("AllowOverlap"), QTStr("PlayModeSingle")}, allowOverlap ? 0 : 1,
				   [this](int i) {
					   allowOverlap = i == 0;
					   applyStacking();
				   });
	modes[0]->setToolTip(QTStr("AllowOverlap.Tip"));
	modes[1]->setToolTip(QTStr("PlayModeSingle.Tip"));

	/* Pictures and videos shown together: which one is in front. */
	QCheckBox *stack = addMenuBox(
		playMenu, QTStr("StackByList"), stackByList,
		[this](bool checked) {
			stackByList = checked;
			applyStacking();
		},
		QTStr("StackByList.Tip"));
	stack->setEnabled(allowOverlap); /* one at a time: nothing to order */
	connect(modes[0], &QCheckBox::toggled, stack, &QWidget::setEnabled);

	playMenu->addSeparator();
	playMenu->addAction(QTStr("WhenClicked"))->setEnabled(false);
	auto clicks = addMenuChoice(playMenu, {QTStr("ClickPlay"), QTStr("ClickSelectMode")}, clickSelectMode ? 1 : 0,
				    [this](int i) { clickSelectMode = i == 1; });
	playMenu->addSeparator();
	playMenu->addAction(QTStr("DoubleClick"))->setEnabled(false);
	auto doubles = addMenuChoice(
		playMenu, {QTStr("DoubleClickToggle"), QTStr("DoubleClickPause"), QTStr("DoubleClickNothing")},
		!doubleClickToggle ? 2
		: doubleClickPause ? 1
				   : 0,
		[this](int i) {
			doubleClickToggle = i != 2;
			doubleClickPause = i == 1;
		});
	/* With a plain click = play, a double click would play + stop. */
	auto enableDoubles = [doubles](bool selectOnly) {
		for (QCheckBox *box : doubles) {
			box->setEnabled(selectOnly);
			box->setToolTip(selectOnly ? QString() : QTStr("DoubleClick.Tip"));
		}
	};
	enableDoubles(clickSelectMode);
	connect(clicks[1], &QCheckBox::toggled, this, enableDoubles);

	/* Display */
	QMenu *viewMenu = gearMenu->addMenu(QTStr("Display"));
	viewMenu->setToolTipsVisible(true);
	addMenuChoice(viewMenu, {MainStr("List"), MainStr("Grid")}, ui->list->GetGridMode() ? 1 : 0,
		      [this](int i) { ui->list->SetGridMode(i == 1); });
	viewMenu->addSeparator();
	addMenuBox(
		viewMenu, QTStr("HideCovers"), hideCovers,
		[this](bool checked) {
			hideCovers = checked;
			applyCoverFilter();
		},
		QTStr("HideCovers.Tip"));
	viewMenu->addSeparator();
	addShowSceneAction(viewMenu);

	addSortMenu(gearMenu, nullptr);

	/* This mediaboard */
	QMenu *boardMenu = gearMenu->addMenu(QTStr("Mediaboard"));
	boardMenu->addAction(QTStr("RenameBoard") + "...", this, &Mediaboard::renameBoard);
	boardMenu->addAction(QTStr("AddBoard") + "...", this, []() { addBoardInteractive(); });
	boardMenu->addSeparator();
	boardMenu->addAction(QTStr("ExportBoard") + "...", this, &Mediaboard::exportBoard);
	boardMenu->addAction(QTStr("ImportBoard") + "...", this, &Mediaboard::importBoard);
	boardMenu->addSeparator();
	for (bool inc : {false, true}) {
		std::set<std::string> *scenes = inc ? &includeScenes : &excludeScenes;
		QMenu *sub = boardMenu->addMenu(QTStr(inc ? "IncludeScenes" : "ExcludeScenes"));
		addSceneChecklist(
			sub, [scenes](const std::string &n) { return scenes->count(n) > 0; },
			[this, scenes](const std::string &n, bool on) {
				if (on)
					scenes->insert(n);
				else
					scenes->erase(n);
				applyOutput();
			});
	}
	boardMenu->addSeparator();
	boardMenu->addAction(QTStr("DeleteBoard") + "...", this, &Mediaboard::deleteBoard, Qt::QueuedConnection);

	gearMenu->addSeparator();
	gearMenu->addAction(QTStr("AudioFilters") + "...", this, &Mediaboard::openFilters)
		->setEnabled(!obs_obj_invalid(source));
	addBoardVolume(gearMenu);
	MenuGuard::watch(gearMenu);
}

/* A box instead of a ticked action: the menu stays open after a click. */
QCheckBox *Mediaboard::addMenuBox(QMenu *menu, const QString &text, bool checked, std::function<void(bool)> changed,
				  const QString &tip)
{
	QCheckBox *box = new MenuBox(QString(text).replace("&", "&&"), menu);
	MenuGuard::watch(menu);
	box->setStyleSheet("QCheckBox { padding: 4px 12px; }");
	box->setChecked(checked);
	box->setToolTip(tip);
	connect(box, &QCheckBox::toggled, this, changed);
	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(box);
	menu->addAction(action);
	return box;
}

/* Boxes of which one is ticked: ticking another one unticks it. */
std::vector<QCheckBox *> Mediaboard::addMenuChoice(QMenu *menu, const QStringList &texts, int current,
						   std::function<void(int)> chosen)
{
	QButtonGroup *group = new QButtonGroup(menu);
	std::vector<QCheckBox *> boxes;
	for (int i = 0; i < texts.size(); i++) {
		boxes.push_back(addMenuBox(menu, texts[i], i == current, [chosen, i](bool on) {
			if (on)
				chosen(i);
		}));
		group->addButton(boxes.back());
	}
	return boxes;
}

void Mediaboard::setBoardVolume(int percent)
{
	obs_source_set_volume(source, percent / 100.0f);
}

/* The master volume: the fader of the board in the Audio Mixer. */
void Mediaboard::addBoardVolume(QMenu *menu)
{
	if (obs_obj_invalid(source))
		return;
	QString name = boardName.size() > 24 ? boardName.left(23) + QString(QChar(0x2026)) : boardName;
	addPercentWidget(
		menu, QTStr("BoardVolume").arg(name), 100,
		[this]() { return (int)std::lround(obs_source_get_volume(source) * 100.0f); },
		[this](int v) { setBoardVolume(v); });
}

/* ---------- Listening on a device ---------- */

bool Mediaboard::monitorsObs()
{
	return !obs_obj_invalid(source) && obs_source_get_monitoring_type(source) != OBS_MONITORING_TYPE_NONE;
}

bool Mediaboard::monitoring()
{
	return monitorsObs() || (listenersOn && !listeners.empty());
}

/* Either the monitoring device of OBS, or outputs of the computer: both have
 * their own delay, and would be heard twice. The choice is kept while the
 * monitoring is off, and choosing doesn't turn it on. */
void Mediaboard::setMonitoring(bool on)
{
	if (obs_obj_invalid(source))
		return;
	if (on && listeners.empty())
		monitorObs = true;
	bool obs = on && listeners.empty();
	if (obs != monitorsObs())
		obs_source_set_monitoring_type(source,
					       obs ? OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT : OBS_MONITORING_TYPE_NONE);
	listenersOn = on && !listeners.empty();
	for (auto &l : listeners) {
		l->retryAt = 0;
		if (!on)
			l->output.stop();
	}
	updateToolbarIcons();
}

void Mediaboard::chooseObsOutput(bool chosen)
{
	bool on = monitoring();
	monitorObs = chosen;
	if (chosen)
		listeners.clear();
	setMonitoring(on && chosen);
}

void Mediaboard::chooseOutput(const DeviceOutput::Device &device, bool chosen)
{
	bool on = monitoring();
	auto it = std::find_if(listeners.begin(), listeners.end(),
			       [&](const auto &l) { return l->id == device.id || l->name == device.name; });
	if (!chosen && it != listeners.end())
		listeners.erase(it);
	if (chosen && it == listeners.end()) {
		auto l = std::make_unique<Listener>();
		l->id = device.id;
		l->name = device.name;
		listeners.push_back(std::move(l));
	}
	if (chosen)
		monitorObs = false;
	setMonitoring(on && !listeners.empty());
}

/* Not sent out: taken off all the tracks. */
void Mediaboard::setListenSends(bool send)
{
	if (obs_obj_invalid(source))
		return;
	uint32_t mixers = obs_source_get_audio_mixers(source);
	if (!send) {
		if (mixers)
			listenMixers = mixers;
		obs_source_set_audio_mixers(source, 0);
		return;
	}
	if (!mixers)
		obs_source_set_audio_mixers(source, listenMixers ? listenMixers : 0x3F);
	if (obs_source_get_monitoring_type(source) == OBS_MONITORING_TYPE_MONITOR_ONLY)
		obs_source_set_monitoring_type(source, OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT);
}

bool Mediaboard::listenSends()
{
	return obs_obj_invalid(source) || (obs_source_get_audio_mixers(source) != 0 &&
					   obs_source_get_monitoring_type(source) != OBS_MONITORING_TYPE_MONITOR_ONLY);
}

void Mediaboard::tickListen(qint64 now)
{
	if (obs_obj_invalid(source))
		return;
	/* Turned on in the Audio Mixer: that one is used. */
	if (monitorsObs() && !listeners.empty()) {
		listeners.clear();
		listenersOn = false;
		monitorObs = true;
	}
	if (!listenersOn || listeners.empty())
		return;

	for (auto &l : listeners) {
		if (!l->output.running()) {
			/* Unplugged, or not there yet: look again every few seconds. */
			if (now < l->retryAt)
				continue;
			l->retryAt = now + 5000;
			l->output.start(l->id, l->name);
		}
		l->output.setSources({source.Get()});
	}
}

/* The words of OBS when it has them (33 and later). */
static QString monitoringText(bool enable)
{
	const char *key = enable ? "Basic.AudioMixer.Monitoring.Enable" : "Basic.AudioMixer.Monitoring.Disable";
	QString text = MainStr(key);
	return text.isEmpty() || text == key ? QTStr(enable ? "MonitoringOn" : "MonitoringOff") : text;
}

void Mediaboard::addListenMenu(QMenu *parentMenu)
{
	QMenu *menu = parentMenu->addMenu(QTStr("Listen"));
	menu->setEnabled(!obs_obj_invalid(source));
	fillListenMenu(menu);
}

void Mediaboard::fillListenMenu(QMenu *menu)
{
	menu->setToolTipsVisible(true);
	/* Filled when it opens: listing the devices takes a moment. */
	connect(menu, &QMenu::aboutToShow, this, [this, menu]() {
		menu->clear();
		if (obs_obj_invalid(source))
			return;
		/* Boxes in the menu: it stays open, to choose several outputs. */
		auto box = [&](const QString &text, bool checked, std::function<void(bool)> changed) {
			return addMenuBox(menu, text, checked, changed);
		};

		/* The boxes follow each other; the ones of the way that is not used
		 * are dimmed, and a click on them changes to it. */
		struct Boxes {
			QCheckBox *on = nullptr, *obs = nullptr;
			std::vector<std::pair<DeviceOutput::Device, QCheckBox *>> outputs;
		};
		auto boxes = std::make_shared<Boxes>();
		auto refresh = [this, boxes]() {
			auto set = [](QCheckBox *check, bool checked, bool used) {
				QSignalBlocker block(check);
				check->setChecked(checked);
				auto *effect = qobject_cast<QGraphicsOpacityEffect *>(check->graphicsEffect());
				if (!effect) {
					effect = new QGraphicsOpacityEffect(check);
					check->setGraphicsEffect(effect);
				}
				effect->setOpacity(used ? 1.0 : 0.45);
			};
			bool obs = listeners.empty() && (monitorObs || monitorsObs());
			set(boxes->on, monitoring(), true);
			set(boxes->obs, obs, listeners.empty());
			for (auto &o : boxes->outputs) {
				bool chosen = std::any_of(listeners.begin(), listeners.end(), [&](const auto &l) {
					return l->id == o.first.id || l->name == o.first.name;
				});
				set(o.second, chosen, !obs);
			}
		};

		boxes->on = box(monitoringText(true), monitoring(), [this, refresh](bool on) {
			setMonitoring(on);
			refresh();
		});
		menu->addSeparator();
		menu->addAction(QTStr("MonitorWithObs"))->setEnabled(false);
		const char *name = nullptr, *id = nullptr;
		obs_get_audio_monitoring_device(&name, &id);
		boxes->obs = box(QTStr("ListenObs").arg(QT_UTF8(name ? name : "")), false, [this, refresh](bool on) {
			chooseObsOutput(on);
			refresh();
		});
		menu->addSeparator();
		menu->addAction(QTStr("MonitorWithOutputs"))->setEnabled(false);

		QList<DeviceOutput::Device> devices = DeviceOutput::devices();
		QStringList known;
		for (const DeviceOutput::Device &d : devices)
			known << d.id << d.name;
		QList<std::pair<DeviceOutput::Device, QString>> rows;
		for (const DeviceOutput::Device &d : devices)
			rows << std::make_pair(d, d.name);
		for (auto &l : listeners)
			if (!known.contains(l->id) && !known.contains(l->name))
				rows << std::make_pair(DeviceOutput::Device{l->id, l->name},
						       QTStr("ListenMissing").arg(l->name));
		for (const auto &row : rows) {
			DeviceOutput::Device d = row.first;
			boxes->outputs.emplace_back(d, box(row.second, false, [this, d, refresh](bool on) {
							    chooseOutput(d, on);
							    refresh();
						    }));
		}
		refresh();
		menu->addSeparator();
		QCheckBox *send = box(QTStr("ListenSend"), listenSends(), [this](bool on) { setListenSends(on); });
		send->setToolTip(QTStr("ListenSend.Tip"));
	});
}

/* ---------- Groups linked to a folder ---------- */

/* Adds the files of the folder that the group doesn't have. With onlyNew,
 * files that were already seen are left out, so a media removed from the
 * board doesn't come back by itself. Nothing is ever removed. */
int Mediaboard::refreshFolder(QListWidgetItem *header, bool onlyNew)
{
	QDir dir(header->data(FolderRole).toString());
	if (header->data(FolderRole).toString().isEmpty() || !dir.exists())
		return 0;

	QStringList known = header->data(FolderKnownRole).toStringList();
	QSet<QString> present;
	for (const QString &u : groupUuids(header))
		if (MediaObj *o = MediaObj::findByUUID(u))
			present.insert(QFileInfo(o->getPath()).absoluteFilePath());

	QStringList files;
	for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase)) {
		QString path = fi.absoluteFilePath();
		if (!isSupportedFile(path) || (onlyNew && known.contains(fi.fileName())))
			continue;
		if (onlyNew) {
			/* Still being copied: wait until its size settles. */
			auto size = folderSizes.find(path);
			if (fi.size() == 0 || size == folderSizes.end() || *size != fi.size()) {
				folderSizes[path] = fi.size();
				folderTimer.start();
				continue;
			}
			folderSizes.erase(size);
		}
		if (!known.contains(fi.fileName()))
			known << fi.fileName();
		if (!present.contains(path))
			files << path;
	}
	header->setData(FolderKnownRole, known);
	if (files.isEmpty())
		return 0;

	QListWidgetItem *current = ui->list->currentItem();
	QList<QListWidgetItem *> selected = ui->list->selectedItems();
	{
		QSignalBlocker block(ui->list);
		bool loading = loadingMedia;
		loadingMedia = true; /* added at the end, then moved to the group */
		for (const QString &path : files) {
			MediaObj *obj = add(QFileInfo(path).fileName(), path);
			if (QListWidgetItem *it = findItem(obj))
				it->setData(MediaRenameDelegate::MemberRole, header->text());
		}
		loadingMedia = loading;
		ui->list->clearSelection();
		ui->list->setCurrentItem(current, QItemSelectionModel::NoUpdate);
		for (QListWidgetItem *it : selected)
			it->setSelected(true);
	}
	normalizeGroups();
	return (int)files.size();
}

void Mediaboard::refreshFolders()
{
	QList<QListWidgetItem *> headers;
	for (int i = 0; i < ui->list->count(); i++)
		if (isGroupItem(ui->list->item(i)) && ui->list->item(i)->data(FolderAutoRole).toBool())
			headers << ui->list->item(i);
	for (QListWidgetItem *h : headers)
		refreshFolder(h, true);
	watchFolders();
}

void Mediaboard::watchFolders()
{
	QStringList wanted;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		QString path = it->data(FolderRole).toString();
		if (isGroupItem(it) && it->data(FolderAutoRole).toBool() && QDir(path).exists())
			wanted << path;
	}
	QStringList watched = folderWatcher.directories();
	for (const QString &path : watched)
		if (!wanted.contains(path))
			folderWatcher.removePath(path);
	for (const QString &path : wanted)
		if (!watched.contains(path))
			folderWatcher.addPath(path);
}

void Mediaboard::linkFolder(QListWidgetItem *header, const QString &path)
{
	header->setData(FolderRole, QDir(path).absolutePath());
	header->setData(FolderAutoRole, true);
	header->setData(FolderKnownRole, QStringList());
	refreshFolder(header, false);
	watchFolders();
}

void Mediaboard::chooseGroupFolder(QListWidgetItem *header)
{
	QString name = header->text();
	QString path =
		QFileDialog::getExistingDirectory(this, QTStr("ChooseFolder"), header->data(FolderRole).toString());
	/* The list can have changed while the dialog was open. */
	for (int i = 0; !path.isEmpty() && i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		if (isGroupItem(it) && it->text() == name) {
			linkFolder(it, path);
			return;
		}
	}
}

/* A new group with the media of the folder, linked to it. */
void Mediaboard::addFolder(const QString &path)
{
	QListWidgetItem *header = addGroup(uniqueGroupName(QDir(path).dirName()));
	linkFolder(header, path);
	ui->list->scrollToItem(header);
	applyGroupVisibility();
}

void Mediaboard::addFolderInteractive()
{
	QString path = QFileDialog::getExistingDirectory(this, QTStr("ChooseFolder"));
	if (!path.isEmpty())
		addFolder(path);
}

void Mediaboard::fillAddMenu(QMenu *menu)
{
	menu->addAction(QTStr("AddMediaFiles") + "...", this, &Mediaboard::on_actionAdd_triggered);
	menu->addAction(QTStr("AddFolder") + "...", this, &Mediaboard::addFolderInteractive);
	menu->addSeparator();
	menu->addAction(QTStr("NewGroup") + "...", this, &Mediaboard::newGroupInteractive);
}

/* ---------- Buttons next to the gear ---------- */

static QIcon toolbarIcon(bool headphones, const QColor &color, bool barred = false)
{
	/* The same icon as in the Audio Mixer, if this OBS has it. */
	QString theme = color.lightness() > 127 ? "theme:Dark/" : "theme:Light/";
	QString file = theme + (!headphones ? (barred ? "mute.svg" : "settings/audio.svg")
				: barred    ? "headphones-off.svg"
					    : "headphones.svg");
	if (QFile::exists(file)) {
		QIcon icon(file);
		if (!icon.pixmap(16, 16).isNull())
			return icon;
	}

	QPixmap pixmap(64, 64);
	pixmap.fill(Qt::transparent);
	QPainter p(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(4.0, 4.0);
	p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap));
	if (headphones) {
		p.drawArc(QRectF(2.75, 2.5, 10.5, 12.0), 0, 180 * 16);
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		p.drawRoundedRect(QRectF(1.5, 8.5, 3.6, 5.5), 1.2, 1.2);
		p.drawRoundedRect(QRectF(10.9, 8.5, 3.6, 5.5), 1.2, 1.2);
		if (barred) {
			p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap));
			p.drawLine(QPointF(2.0, 2.0), QPointF(14.0, 14.5));
		}
	} else {
		if (barred) {
			p.drawLine(QPointF(10.0, 6.0), QPointF(14.0, 10.0));
			p.drawLine(QPointF(14.0, 6.0), QPointF(10.0, 10.0));
		} else {
			p.drawArc(QRectF(7.0, 5.25, 5.5, 5.5), -50 * 16, 100 * 16);
			p.drawArc(QRectF(4.5, 2.75, 10.5, 10.5), -50 * 16, 100 * 16);
		}
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		p.drawPolygon(QPolygonF({{1.5, 6.0}, {4.0, 6.0}, {7.8, 2.8}, {7.8, 13.2}, {4.0, 10.0}, {1.5, 10.0}}));
	}
	p.end();
	QIcon icon(pixmap);
	QPixmap dim(pixmap.size());
	dim.fill(Qt::transparent);
	QPainter d(&dim);
	d.setOpacity(0.35);
	d.drawPixmap(0, 0, pixmap);
	d.end();
	icon.addPixmap(dim, QIcon::Disabled);
	return icon;
}

void Mediaboard::addToolbarMenus()
{
	removeButton = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(ui->actionRemove));
	removeMenu = new QMenu(this);
	removeMenu->addAction(QTStr("DeleteGroup"), this, [this]() { removeGroup(ui->list->currentItem()); });
	removeMenu->addAction(QTStr("DeleteGroupAndMedia") + "...", this,
			      [this]() { removeGroupWithMedia(ui->list->currentItem()); });
	connect(ui->list, &QListWidget::itemSelectionChanged, this, &Mediaboard::updateToolbarIcons);

	auto button = [this](const QString &tip) {
		QAction *action = ui->toolbar->addAction(QString());
		action->setToolTip(tip);
		QMenu *menu = new QMenu(this);
		if (QToolButton *b = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(action))) {
			b->setToolButtonStyle(Qt::ToolButtonIconOnly);
			b->setMenu(menu);
			b->setPopupMode(QToolButton::InstantPopup);
			b->setStyleSheet("QToolButton::menu-indicator { image: none; width: 0px; }");
		}
		return std::make_pair(action, menu);
	};
	/* A right click opens the menus too. */
	auto rightClick = [this](QAction *action) {
		QToolButton *b = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(action));
		if (!b)
			return;
		b->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(b, &QWidget::customContextMenuRequested, b, [b]() {
			if (b->menu())
				b->showMenu();
		});
	};

	/* Click: on / off. Long press or right click: the outputs. */
	QMenu *menu;
	std::tie(listenAction, listenMenu) = button(QTStr("Listen"));
	fillListenMenu(listenMenu);
	connect(listenAction, &QAction::triggered, this, [this]() { setMonitoring(!monitoring()); });
	listenButton = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(listenAction));
	if (listenButton)
		listenButton->setPopupMode(QToolButton::DelayedPopup);

	/* Click: mute. Long press or right click: the volume. */
	std::tie(volumeAction, menu) = button(QTStr("SoundVolume"));
	if (QToolButton *b = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(volumeAction)))
		b->setPopupMode(QToolButton::DelayedPopup);
	connect(volumeAction, &QAction::triggered, this, [this]() { setBoardMuted(!boardMuted()); });
	for (QAction *a : {ui->actionAdd, ui->actionRemove, ui->actionEdit, listenAction, volumeAction})
		rightClick(a);
	connect(menu, &QMenu::aboutToShow, this, [this, menu]() {
		menu->clear();
		if (obs_obj_invalid(source))
			return;
		menu->addAction(QTStr("BoardVolume").arg(boardName).replace("&", "&&"))->setEnabled(false);
		addPercentWidget(
			menu, QString(), 100,
			[this]() { return (int)std::lround(obs_source_get_volume(source) * 100.0f); },
			[this](int v) { setBoardVolume(v); });
		addMenuBox(menu, MainStr("Mute"), obs_source_muted(source), [this](bool on) { setBoardMuted(on); });
	});
}

void Mediaboard::setVolumes(const QStringList &uuids, int percent)
{
	for (const QString &u : uuids) {
		if (MediaObj *o = MediaObj::findByUUID(u)) {
			o->setVolume((float)percent / 100.0f);
			applyVolume(o);
		}
	}
}

bool Mediaboard::boardMuted()
{
	return !obs_obj_invalid(source) && obs_source_muted(source);
}

void Mediaboard::setBoardMuted(bool mute)
{
	if (!obs_obj_invalid(source))
		obs_source_set_muted(source, mute);
	updateToolbarIcons();
}

void Mediaboard::updateToolbarIcons()
{
	bool listening = monitoring();
	QList<QListWidgetItem *> rows = ui->list->selectedItems();
	bool group = rows.size() == 1 && rows.first() == ui->list->currentItem() && isGroupItem(rows.first());
	bool muted = boardMuted();
	QString tip = boardName + "\n" + QTStr("VolumeTip");
	if (volumeAction->toolTip() != tip)
		volumeAction->setToolTip(tip);
	QColor color = ui->list->palette().color(QPalette::Text);
	int state = (int)(color.rgb() & 0xFFFFFF) << 3 | (muted ? 4 : 0) | (listening ? 1 : 0) | (group ? 2 : 0);
	if (state == toolbarState)
		return;
	toolbarState = state;
	listenAction->setIcon(toolbarIcon(true, color, !listening));
	listenAction->setToolTip(monitoringText(!listening) + "\n" + QTStr("MonitoringTip"));
	if (listenButton)
		listenButton->setStyleSheet(
			QString("QToolButton::menu-indicator { image: none; width: 0px; }%1")
				.arg(listening ? " QToolButton { background-color: #1E8528; border-color: #1E8528; }"
					       : ""));
	volumeAction->setIcon(toolbarIcon(false, color, muted));
	if (removeButton) {
		removeButton->setMenu(group ? removeMenu : nullptr);
		removeButton->setPopupMode(group ? QToolButton::InstantPopup : QToolButton::DelayedPopup);
		removeButton->setStyleSheet("QToolButton::menu-indicator { image: none; width: 0px; }");
	}
}

/* What the toolbar has left without these actions. */
int Mediaboard::toolbarRoom(const QList<QAction *> &except)
{
	int used = 0;
	for (QAction *a : ui->toolbar->actions()) {
		if (except.contains(a) || !a->isVisible())
			continue;
		if (a->isSeparator())
			used += 8;
		else if (QWidget *w = ui->toolbar->widgetForAction(a))
			used += std::max(0, w->sizeHint().width());
	}
	return ui->toolbar->contentsRect().width() - used;
}

/* ---------- Undo / redo ---------- */

/* forCompare: without what is not worth an undo (folded groups...). */
QByteArray Mediaboard::boardState(bool forCompare)
{
	OBSDataAutoRelease state = obs_data_create();
	OBSDataArrayAutoRelease rows = obs_data_array_create();
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		OBSDataAutoRelease row = obs_data_create();
		if (isGroupItem(it)) {
			obs_data_set_string(row, "header", QT_TO_UTF8(it->text()));
			obs_data_set_string(row, "folder", QT_TO_UTF8(it->data(FolderRole).toString()));
			obs_data_set_bool(row, "folder_auto", it->data(FolderAutoRole).toBool());
			if (!forCompare) {
				obs_data_set_bool(row, "collapsed",
						  it->data(MediaRenameDelegate::CollapsedRole).toBool());
				obs_data_set_string(row, "folder_known",
						    QT_TO_UTF8(it->data(FolderKnownRole).toStringList().join("\n")));
			}
		} else {
			MediaObj *obj = MediaObj::findByUUID(it->data(Qt::UserRole).toString());
			if (!obj)
				continue;
			obs_data_set_string(row, "uuid", QT_TO_UTF8(obj->getUUID()));
			obs_data_set_string(row, "group",
					    QT_TO_UTF8(it->data(MediaRenameDelegate::MemberRole).toString()));
			saveMediaSettings(row, obj);
		}
		obs_data_array_push_back(rows, row);
	}
	obs_data_set_array(state, "rows", rows);
	obs_data_set_string(state, "board", QT_TO_UTF8(dockId));
	obs_data_set_bool(state, "allow_overlap", allowOverlap);
	obs_data_set_bool(state, "stack_by_list", stackByList);
	obs_data_set_bool(state, "auto_crossfade", autoCrossfade);
	obs_data_set_int(state, "crossfade_ms", crossfadeMs);
	obs_data_set_int(state, "fade_in_ms", fadeInMs);
	obs_data_set_int(state, "fade_out_ms", fadeOutMs);
	obs_data_set_bool(state, "click_select_mode", clickSelectMode);
	obs_data_set_bool(state, "double_click_toggle", doubleClickToggle);
	obs_data_set_bool(state, "double_click_pause", doubleClickPause);
	return QByteArray(obs_data_get_json(state));
}

void Mediaboard::undoCallback(const char *data)
{
	OBSDataAutoRelease state = obs_data_create_from_json(data);
	QString id = QT_UTF8(obs_data_get_string(state, "board"));
	for (Mediaboard *b : boards) {
		if (b->dockId == id && !b->deleted) {
			b->restoreState(data);
			return;
		}
	}
}

void Mediaboard::tickUndo()
{
	/* One step per gesture: wait for the end of a drag, of a menu... */
	if (QApplication::applicationState() != Qt::ApplicationActive)
		return;
	if (deleted || loadingMedia || QApplication::mouseButtons() != Qt::NoButton ||
	    QApplication::activePopupWidget() || QApplication::activeModalWidget())
		return;

	storePositions();
	QByteArray key = boardState(true);
	if (undoReady && key == undoKey)
		return;
	QByteArray state = boardState(false);
	if (undoReady)
		obs_frontend_add_undo_redo_action(QT_TO_UTF8(QTStr("UndoChange").arg(boardName)), undoCallback,
						  undoCallback, undoState.constData(), state.constData(), false);
	undoReady = true;
	undoKey = key;
	undoState = state;
}

/* Media that stay keep playing: only what differs is changed. */
void Mediaboard::restoreState(const char *json)
{
	OBSDataAutoRelease state = obs_data_create_from_json(json);
	if (!state)
		return;
	hideVolumeOverlay();

	allowOverlap = obs_data_get_bool(state, "allow_overlap");
	stackByList = obs_data_get_bool(state, "stack_by_list");
	autoCrossfade = obs_data_get_bool(state, "auto_crossfade");
	crossfadeMs = (int)obs_data_get_int(state, "crossfade_ms");
	fadeInMs = (int)obs_data_get_int(state, "fade_in_ms");
	fadeOutMs = (int)obs_data_get_int(state, "fade_out_ms");
	clickSelectMode = obs_data_get_bool(state, "click_select_mode");
	doubleClickToggle = obs_data_get_bool(state, "double_click_toggle");
	doubleClickPause = obs_data_get_bool(state, "double_click_pause");

	QListWidgetItem *current = ui->list->currentItem();
	QString currentUuid = current ? current->data(Qt::UserRole).toString() : QString();
	QSet<QString> selected;
	QHash<QString, QListWidgetItem *> old;
	QList<QListWidgetItem *> headers;
	{
		QSignalBlocker block(ui->list);
		for (QListWidgetItem *it : ui->list->selectedItems())
			selected.insert(it->data(Qt::UserRole).toString());
		while (ui->list->count()) {
			QListWidgetItem *it = ui->list->takeItem(0);
			if (isGroupItem(it))
				headers << it;
			else
				old.insert(it->data(Qt::UserRole).toString(), it);
		}
		qDeleteAll(headers);

		OBSDataArrayAutoRelease rows = obs_data_get_array(state, "rows");
		for (size_t i = 0; i < obs_data_array_count(rows); i++) {
			OBSDataAutoRelease row = obs_data_array_item(rows, i);
			if (obs_data_has_user_value(row, "header")) {
				QListWidgetItem *header = addGroup(QT_UTF8(obs_data_get_string(row, "header")),
								   obs_data_get_bool(row, "collapsed"));
				QString folder = QT_UTF8(obs_data_get_string(row, "folder"));
				if (!folder.isEmpty()) {
					header->setData(FolderRole, folder);
					header->setData(FolderAutoRole, obs_data_get_bool(row, "folder_auto"));
					header->setData(FolderKnownRole,
							QT_UTF8(obs_data_get_string(row, "folder_known"))
								.split("\n", Qt::SkipEmptyParts));
				}
				continue;
			}
			QString uuid = QT_UTF8(obs_data_get_string(row, "uuid"));
			QString name = QT_UTF8(obs_data_get_string(row, "name"));
			QString path = QT_UTF8(obs_data_get_string(row, "path"));
			QListWidgetItem *it = old.take(uuid);
			MediaObj *obj = it ? MediaObj::findByUUID(uuid) : nullptr;
			if (!obj) {
				delete it;
				obj = new MediaObj(name, path, uuid);
				connectMedia(obj);
				it = new QListWidgetItem(name);
				it->setData(Qt::UserRole, uuid);
			}
			it->setData(MediaRenameDelegate::MemberRole, QT_UTF8(obs_data_get_string(row, "group")));
			ui->list->addItem(it);
			if (obj->getPath() != path) {
				obj->setPath(path);
				prevPath = "";
			}
			obj->setName(name);
			loadMediaSettings(obj, row);
			setMediaLoop(obj, obj->loopEnabled());
			applyVolume(obj);
			if (obs_source_t *src = sourceForUuid(uuid))
				applyPosition(src, obj);
			if (selected.contains(uuid))
				it->setSelected(true);
			if (uuid == currentUuid)
				ui->list->setCurrentItem(it, QItemSelectionModel::NoUpdate);
		}

		/* Added since then */
		for (auto it = old.begin(); it != old.end(); ++it) {
			if (obs_source_t *src = sourceForUuid(it.key()))
				hardStop(src);
			delete it.value();
			if (MediaObj *obj = MediaObj::findByUUID(it.key()))
				obj->deleteLater();
		}
	}
	normalizeGroups();
	applyOutput();
	updateActions();
	watchFolders();
	updateProgress();

	undoState = boardState(false);
	undoKey = boardState(true);
	undoReady = true;
}

/* ---------- Sorting ---------- */

static bool lengthKnown(const QString &path)
{
	auto it = lengthCache.constFind(path);
	return it != lengthCache.constEnd() && it->modified == QFileInfo(path).lastModified().toMSecsSinceEpoch();
}

/* The last sort, as long as nothing was moved or added since: -1 without. */
int Mediaboard::currentSort(const QString &group)
{
	QList<QListWidgetItem *> rows;
	for (int i = 0; i < ui->list->count(); i++)
		rows << ui->list->item(i);
	if (!sortKeys.contains(group))
		return -1;
	int key = sortKeys.value(group);
	if ((SortKey)key == SortKey::Length) { /* not measured again since OBS started */
		for (MediaObj *o : mediaObjects())
			if (!isImageFile(o->getPath()) && QFileInfo::exists(o->getPath()) && !lengthKnown(o->getPath()))
				return key;
	}
	return sortedRows(group, (SortKey)key) == rows ? key : -1;
}

void Mediaboard::addSortMenu(QMenu *parentMenu, QListWidgetItem *header)
{
	QMenu *menu = parentMenu->addMenu(QTStr("Sort"));
	QString group = header ? header->text() : QString();
	addMenuChoice(menu, {QTStr("SortName"), QTStr("SortLength"), QTStr("SortType")}, currentSort(group),
		      [this, group](int i) {
			      sortKeys[group] = i;
			      if ((SortKey)i == SortKey::Length)
				      sortByLength(group);
			      else
				      sortMedia(group, (SortKey)i);
		      });
}

QList<QListWidgetItem *> Mediaboard::sortedRows(const QString &group, SortKey key)
{
	struct Row {
		QListWidgetItem *item;
		QString name, path, suffix;
		int kind;
		int64_t length;
	};
	auto sorted = [&](const QList<QListWidgetItem *> &items) {
		std::vector<Row> rows;
		for (QListWidgetItem *it : items) {
			MediaObj *o = MediaObj::findByUUID(it->data(Qt::UserRole).toString());
			QString path = o ? o->getPath() : QString();
			int64_t length = lengthCache.value(path).length;
			rows.push_back({it, it->text(), path, QFileInfo(path).suffix().toLower(),
					isAudioFile(path)   ? 0
					: isImageFile(path) ? 2
							    : 1,
					length > 0 ? length : INT64_MAX});
		}
		QCollator collator;
		collator.setNumericMode(true); /* 2 before 10 */
		collator.setCaseSensitivity(Qt::CaseInsensitive);
		std::stable_sort(rows.begin(), rows.end(), [&](const Row &a, const Row &b) {
			if (key == SortKey::Length && a.length != b.length)
				return a.length < b.length;
			if (key == SortKey::Type && a.kind != b.kind)
				return a.kind < b.kind;
			if (key == SortKey::Type && a.suffix != b.suffix)
				return a.suffix < b.suffix;
			return collator.compare(a.name, b.name) < 0;
		});
		QList<QListWidgetItem *> out;
		for (const Row &row : rows)
			out << row.item;
		return out;
	};

	/* The media without group and the groups keep the places they share;
	 * by name, the groups are sorted as well. */
	QList<QListWidgetItem *> rows, headers;
	QHash<QString, QList<QListWidgetItem *>> members;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		rows << it;
		if (isGroupItem(it))
			headers << it;
		else
			members[it->data(MediaRenameDelegate::MemberRole).toString()] << it;
	}
	for (auto it = members.begin(); it != members.end(); ++it)
		if (group.isEmpty() || it.key() == group)
			it.value() = sorted(it.value());
	if (group.isEmpty() && key == SortKey::Name)
		headers = sorted(headers);
	QList<QListWidgetItem *> order;
	QList<QListWidgetItem *> loose = members.take(QString());
	for (QListWidgetItem *it : rows) {
		if (isGroupItem(it)) {
			QListWidgetItem *header = headers.takeFirst();
			order << header << members.value(header->text());
		} else if (it->data(MediaRenameDelegate::MemberRole).toString().isEmpty()) {
			order << loose.takeFirst();
		}
	}
	return order;
}

void Mediaboard::sortMedia(const QString &group, SortKey key)
{
	QList<QListWidgetItem *> order = sortedRows(group, key);
	QListWidgetItem *current = ui->list->currentItem();
	QList<QListWidgetItem *> selected = ui->list->selectedItems();
	{
		QSignalBlocker block(ui->list);
		while (ui->list->count())
			ui->list->takeItem(0);
		for (QListWidgetItem *it : order)
			ui->list->addItem(it);
		ui->list->clearSelection();
		ui->list->setCurrentItem(current, QItemSelectionModel::NoUpdate);
		for (QListWidgetItem *it : selected)
			it->setSelected(true);
	}
	normalizeGroups();
}

/* The lengths are read in the background, a few files at a time. */
void Mediaboard::sortByLength(const QString &group)
{
	lengthGroup = group;
	lengthSort = true;
	for (const QString &u : allMediaUuids()) {
		MediaObj *o = MediaObj::findByUUID(u);
		QListWidgetItem *it = o ? findItem(o) : nullptr;
		if (!it || (!group.isEmpty() && it->data(MediaRenameDelegate::MemberRole).toString() != group))
			continue;
		QString path = o->getPath();
		if (!isImageFile(path) && QFileInfo::exists(path) && !lengthKnown(path) && !lengthQueue.contains(path))
			lengthQueue << path;
	}
	lengthTimer.start(30);
}

void Mediaboard::requestLength(const QString &path)
{
	if (lengthQueue.contains(path) ||
	    std::any_of(lengthProbes.begin(), lengthProbes.end(), [&](const auto &p) { return p.first == path; }))
		return;
	lengthQueue.prepend(path);
	if (!lengthTimer.isActive())
		lengthTimer.start(30);
}

void Mediaboard::addFolderMenu(QMenu *parentMenu, QListWidgetItem *header)
{
	QMenu *menu = parentMenu->addMenu(QTStr("LinkedFolder"));
	QString path = header->data(FolderRole).toString();
	if (!path.isEmpty()) {
		menu->addAction(QDir::toNativeSeparators(path).replace("&", "&&"))->setEnabled(false);
		menu->addAction(QTStr("RefreshFolder"), this, [this, header]() {
			    refreshFolder(header, false);
		    })->setEnabled(QDir(path).exists());
		QAction *automatic = menu->addAction(QTStr("RefreshFolderAuto"));
		automatic->setCheckable(true);
		automatic->setChecked(header->data(FolderAutoRole).toBool());
		connect(automatic, &QAction::toggled, this, [this, header](bool on) {
			header->setData(FolderAutoRole, on);
			refreshFolders();
		});
		menu->addSeparator();
	}
	menu->addAction(QTStr("ChooseFolder") + "...", this, [this, header]() { chooseGroupFolder(header); });
	if (!path.isEmpty())
		menu->addAction(QTStr("UnlinkFolder"), this, [this, header]() {
			for (int role : {FolderRole, FolderAutoRole, FolderKnownRole})
				header->setData(role, QVariant());
			watchFolders();
		});
}

/* ---------- Hotkeys of one media ---------- */

namespace {
struct FoundBinding {
	obs_hotkey_id id;
	obs_key_combination_t combo;
	bool sameCombo;
	QString text;
};

QString comboText(obs_key_combination_t combo)
{
	struct dstr str = {};
	obs_key_combination_to_str(combo, &str);
	QString text = QT_UTF8(str.array ? str.array : "");
	dstr_free(&str);
	return text;
}

QString hotkeyText(obs_hotkey_id id)
{
	FoundBinding f{id, {}, false, {}};
	obs_enum_hotkey_bindings(
		[](void *data, size_t, obs_hotkey_binding_t *binding) {
			auto *found = static_cast<FoundBinding *>(data);
			if (obs_hotkey_binding_get_hotkey_id(binding) != found->id)
				return true;
			found->combo = obs_hotkey_binding_get_key_combination(binding);
			found->sameCombo = true;
			return false;
		},
		&f);
	return f.sameCombo ? comboText(f.combo) : QString();
}

/* The other hotkey that already uses these keys, if any. */
QString comboUser(obs_key_combination_t combo, obs_hotkey_id self)
{
	FoundBinding f{self, combo, false, {}};
	obs_enum_hotkey_bindings(
		[](void *data, size_t, obs_hotkey_binding_t *binding) {
			auto *found = static_cast<FoundBinding *>(data);
			obs_key_combination_t c = obs_hotkey_binding_get_key_combination(binding);
			if (obs_hotkey_binding_get_hotkey_id(binding) == found->id || c.key != found->combo.key ||
			    c.modifiers != found->combo.modifiers)
				return true;
			obs_hotkey_t *hotkey = obs_hotkey_binding_get_hotkey(binding);
			found->text = QT_UTF8(hotkey ? obs_hotkey_get_description(hotkey) : "");
			return false;
		},
		&f);
	return f.text;
}

/* While a hotkey is being set, the media hotkeys do nothing: the keys that
 * are pressed would start the media. */
qint64 hotkeysMutedUntil = 0;

/* A field that takes the next keys pressed, inside the menu. */
class HotkeyField : public QPushButton {
public:
	std::function<void(obs_key_combination_t)> picked;
	std::function<void(bool)> capturing;

	HotkeyField(QWidget *parent) : QPushButton(parent)
	{
		setCheckable(true);
		setFocusPolicy(Qt::StrongFocus);
		setMinimumWidth(130);
		connect(this, &QPushButton::toggled, this, [this](bool on) {
			hotkeysMutedUntil = on ? INT64_MAX : QDateTime::currentMSecsSinceEpoch() + 1000;
			setText(on ? QString(QChar(0x2026)) : shown);
			if (on)
				setFocus();
			capturing(on);
		});
	}
	~HotkeyField()
	{
		if (isChecked())
			hotkeysMutedUntil = QDateTime::currentMSecsSinceEpoch() + 1000;
	}

	void show(const QString &text)
	{
		shown = text;
		if (!isChecked())
			setText(text);
	}

protected:
	bool event(QEvent *e) override
	{
		if (isChecked()) {
			/* Before Qt uses the keys as shortcuts or to move in the menu. */
			if (e->type() == QEvent::ShortcutOverride) {
				e->accept();
				return true;
			}
			if (e->type() == QEvent::KeyPress) {
				pressed(static_cast<QKeyEvent *>(e));
				e->accept();
				return true;
			}
			if (e->type() == QEvent::KeyRelease) {
				e->accept();
				return true;
			}
			if (e->type() == QEvent::Hide || e->type() == QEvent::FocusOut)
				setChecked(false);
		}
		return QPushButton::event(e);
	}

private:
	void pressed(QKeyEvent *e)
	{
		if (e->isAutoRepeat())
			return;
		switch (e->key()) {
		case Qt::Key_Shift:
		case Qt::Key_Control:
		case Qt::Key_Alt:
		case Qt::Key_AltGr:
		case Qt::Key_Meta:
		case Qt::Key_CapsLock:
			return;
		case Qt::Key_Escape:
			setChecked(false);
			return;
		default:
			break;
		}
		obs_key_combination_t c = {};
		c.key = obs_key_from_virtual_key((int)e->nativeVirtualKey());
		if (c.key == OBS_KEY_NONE)
			return;
		Qt::KeyboardModifiers m = e->modifiers();
		if (m & Qt::ShiftModifier)
			c.modifiers |= INTERACT_SHIFT_KEY;
		if (m & Qt::AltModifier)
			c.modifiers |= INTERACT_ALT_KEY;
#ifdef __APPLE__
		if (m & Qt::ControlModifier)
			c.modifiers |= INTERACT_COMMAND_KEY;
		if (m & Qt::MetaModifier)
			c.modifiers |= INTERACT_CONTROL_KEY;
#else
		if (m & Qt::ControlModifier)
			c.modifiers |= INTERACT_CONTROL_KEY;
#endif
		setChecked(false);
		picked(c);
	}

	QString shown;
};
} // namespace

/* The same hotkeys as in the settings of OBS, set without leaving the menu. */
void Mediaboard::addHotkeyMenu(QMenu *parentMenu, MediaObj *obj)
{
	QMenu *menu = parentMenu->addMenu(QTStr("Hotkeys"));
	QString uuid = obj->getUUID();
	QWidget *w = new QWidget(menu);
	QGridLayout *grid = new QGridLayout(w);
	grid->setContentsMargins(12, 6, 12, 6);
	grid->setHorizontalSpacing(8);
	QLabel *hint = new QLabel(QTStr("HotkeyHint"), w);
	hint->setEnabled(false);

	const char *names[] = {"HotkeyPlay", "HotkeyPause", "HotkeyStop"};
	for (int i = 0; i < 3; i++) {
		obs_hotkey_id id = i == 0 ? obj->getHotkey() : i == 1 ? obj->getPauseHotkey() : obj->getStopHotkey();
		grid->addWidget(new QLabel(QTStr(names[i]), w), i, 0);
		HotkeyField *field = new HotkeyField(w);
		QToolButton *clear = new QToolButton(w);
		clear->setText(QString(QChar(0x2715)));
		clear->setToolTip(QTStr("RemoveHotkey"));
		grid->addWidget(field, i, 1);
		grid->addWidget(clear, i, 2);

		auto refresh = [field, clear, id]() {
			QString text = hotkeyText(id);
			field->show(text);
			clear->setEnabled(!text.isEmpty());
		};
		auto set = [uuid, id, refresh](obs_key_combination_t *combo) {
			if (!MediaObj::findByUUID(uuid))
				return;
			obs_hotkey_load_bindings(id, combo, combo ? 1 : 0);
			obs_frontend_save();
			refresh();
		};
		refresh();
		field->capturing = [hint](bool on) {
			hint->setText(QTStr(on ? "PressKeys" : "HotkeyHint"));
			hint->setToolTip(QString());
		};
		field->picked = [hint, id, set](obs_key_combination_t combo) {
			QString user = comboUser(combo, id);
			set(&combo);
			if (user.isEmpty())
				return;
			QString text = QTStr("HotkeyUsed").arg(user);
			hint->setText(hint->fontMetrics().elidedText(text, Qt::ElideRight, hint->width()));
			hint->setToolTip(text);
		};
		connect(clear, &QToolButton::clicked, w, [hint, set]() {
			hint->setText(QTStr("HotkeyHint"));
			set(nullptr);
		});
	}
	grid->addWidget(hint, 3, 0, 1, 3);

	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(w);
	menu->addAction(action);
}

/* ---------- Several media selected ---------- */

QList<QListWidgetItem *> Mediaboard::selectedRows()
{
	QList<QListWidgetItem *> out;
	for (int i = 0; i < ui->list->count(); i++)
		if (ui->list->item(i)->isSelected() && !ui->list->isRowHidden(i))
			out << ui->list->item(i);
	return out;
}

/* The selected media; a selected group stands for its media. */
QStringList Mediaboard::selectedUuids()
{
	QStringList out;
	for (QListWidgetItem *it : selectedRows()) {
		if (isGroupItem(it))
			out << groupUuids(it);
		else
			out << it->data(Qt::UserRole).toString();
	}
	out.removeDuplicates();
	return out;
}

/* Makes a row current without losing a multiple selection. */
void Mediaboard::selectRow(QListWidgetItem *item)
{
	if (selectedRows().size() > 1)
		ui->list->setCurrentItem(item, QItemSelectionModel::NoUpdate);
	else
		ui->list->setCurrentItem(item);
}

void Mediaboard::addSelectionMenu(QMenu *menu)
{
	QStringList uuids = selectedUuids();
	QList<MediaObj *> media;
	for (const QString &u : uuids)
		if (MediaObj *o = MediaObj::findByUUID(u))
			media << o;

	QString title = QTStr("SelectedCount").arg(media.size());
	if (!media.isEmpty()) {
		MediaObj *first = media.first();
		addMenuBox(menu, QTStr("Loop"),
			   std::all_of(media.begin(), media.end(), [](MediaObj *o) { return o->loopEnabled(); }),
			   [this, uuids](bool on) {
				   for (const QString &u : uuids)
					   if (MediaObj *o = MediaObj::findByUUID(u))
						   setMediaLoop(o, on);
			   });
		addPercentWidget(
			menu, QTStr("SoundVolume"), 200,
			[first]() { return (int)std::lround(first->getVolume() * 100.0f); },
			[this, uuids](int v) { setVolumes(uuids, v); });
		menu->addSeparator();
		addFadesMenu(menu, uuids, title);
		addMediaSceneMenus(menu->addMenu(QTStr("Scenes")), uuids);
	}
	QList<QListWidgetItem *> items;
	for (MediaObj *o : media)
		if (QListWidgetItem *it = findItem(o))
			items << it;
	menu->addAction(QTStr("NewGroupFromSelection") + "...", this, &Mediaboard::newGroupFromSelection)
		->setEnabled(!items.isEmpty());
	menu->addSeparator();
	QMenu *mediaMenu = menu->addMenu(QTStr("Media"));
	mediaMenu->addAction(MainStr("Duplicate"), this, &Mediaboard::on_actionDuplicate_triggered);
	addMoveToGroupMenu(mediaMenu, items);
	mediaMenu->addSeparator();
	mediaMenu->addAction(MainStr("Remove") + "...", this, &Mediaboard::on_actionRemove_triggered);
	menu->addSeparator();
	menu->addAction(title)->setEnabled(false);
}

void Mediaboard::newGroupFromSelection()
{
	QList<QListWidgetItem *> items;
	for (const QString &u : selectedUuids())
		if (MediaObj *o = MediaObj::findByUUID(u))
			if (QListWidgetItem *it = findItem(o))
				items << it;
	if (items.isEmpty())
		return;

	bool ok = false;
	QString name = QInputDialog::getText(this, QTStr("NewGroupFromSelection"), QTStr("NewGroup.Text"),
					     QLineEdit::Normal, uniqueGroupName(QTStr("Group")), &ok)
			       .trimmed();
	if (!ok || name.isEmpty())
		return;

	/* The group takes the place of its first media. */
	int row = ui->list->row(items.first());
	QListWidgetItem *header = addGroup(uniqueGroupName(name));
	{
		QSignalBlocker block(ui->list);
		ui->list->takeItem(ui->list->row(header));
		ui->list->insertItem(row, header);
	}
	for (QListWidgetItem *it : items)
		it->setData(MediaRenameDelegate::MemberRole, header->text());
	normalizeGroups();
	ui->list->scrollToItem(header);
}

/* Selected groups are removed too, but the media they hold are kept unless
 * they are selected themselves. */
void Mediaboard::removeSelection()
{
	QList<QListWidgetItem *> rows = selectedRows();
	if (QMessageBox::question(this, MainStr("ConfirmRemove.Title"),
				  MainStr("ConfirmRemove.TextMultiple").arg(rows.size()),
				  QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
		return;
	for (QListWidgetItem *it : rows) {
		if (isGroupItem(it)) {
			removeGroup(it);
			continue;
		}
		QString uuid = it->data(Qt::UserRole).toString();
		MediaObj *o = MediaObj::findByUUID(uuid);
		if (obs_source_t *src = sourceForUuid(uuid))
			hardStop(src);
		delete ui->list->takeItem(ui->list->row(it));
		if (o)
			o->deleteLater();
	}
	updateActions();
}

void Mediaboard::addSceneChecklist(QMenu *menu, std::function<bool(const std::string &)> isChecked,
				   std::function<void(const std::string &, bool)> setChecked)
{
	struct obs_frontend_source_list scenes = {};
	obs_frontend_get_scenes(&scenes);

	for (size_t i = 0; i < scenes.sources.num; i++) {
		std::string name = obs_source_get_name(scenes.sources.array[i]);

		/* Checkbox inside the menu: the menu stays open, so several
		 * scenes can be (un)checked in one go. */
		QCheckBox *checkBox = new QCheckBox(QT_UTF8(name.c_str()), menu);
		checkBox->setChecked(isChecked(name));
		checkBox->setStyleSheet("QCheckBox { padding: 3px 12px; }");
		connect(checkBox, &QCheckBox::toggled, this,
			[setChecked, name](bool checked) { setChecked(name, checked); });

		QWidgetAction *action = new QWidgetAction(menu);
		action->setDefaultWidget(checkBox);
		menu->addAction(action);
	}

	obs_frontend_source_list_free(&scenes);
}

OBSDataArray Mediaboard::saveMedia()
{
	OBSDataArrayAutoRelease array = obs_data_array_create();

	QString group;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		if (isGroupItem(item)) {
			continue;
		}
		group = item->data(MediaRenameDelegate::MemberRole).toString();
		QString uuid = item->data(Qt::UserRole).toString();

		MediaObj *obj = MediaObj::findByUUID(uuid);
		if (!obj)
			continue;

		OBSDataAutoRelease settings = obs_data_create();
		obs_data_set_string(settings, "group", QT_TO_UTF8(group));
		saveMediaSettings(settings, obj);
		obs_data_array_push_back(array, settings);
	};

	return array.Get();
}

void Mediaboard::saveMediaSettings(obs_data_t *settings, MediaObj *obj)
{
	obs_data_set_string(settings, "name", QT_TO_UTF8(obj->getName()));
	obs_data_set_string(settings, "path", QT_TO_UTF8(obj->getPath()));
	obs_data_set_bool(settings, "loop", obj->loopEnabled());
	obs_data_set_double(settings, "volume", (double)obj->getVolume());

	OBSDataArrayAutoRelease hotkeyArray = obs_hotkey_save(obj->getHotkey());
	obs_data_set_array(settings, "sound_hotkey", hotkeyArray);
	OBSDataArrayAutoRelease pauseArray = obs_hotkey_save(obj->getPauseHotkey());
	obs_data_set_array(settings, "sound_pause_hotkey", pauseArray);
	OBSDataArrayAutoRelease stopArray = obs_hotkey_save(obj->getStopHotkey());
	obs_data_set_array(settings, "sound_stop_hotkey", stopArray);
	obs_data_set_int(settings, "trim_start", obj->getTrimStart());
	obs_data_set_int(settings, "trim_end", obj->getTrimEnd());
	obs_data_set_int(settings, "fade_in_ms", obj->getFadeIn());
	obs_data_set_int(settings, "fade_out_ms", obj->getFadeOut());
	obs_data_set_int(settings, "dim_percent", obj->getDimPercent());
	obs_data_set_bool(settings, "auto_play", obj->getAutoPlay());
	if (!obj->getPosition().isEmpty()) {
		OBSDataAutoRelease position = obs_data_create_from_json(obj->getPosition().constData());
		obs_data_set_obj(settings, "position", position);
	}
	for (bool include : {false, true}) {
		OBSDataArrayAutoRelease list = obs_data_array_create();
		for (const QString &n : include ? obj->getIncludeScenes() : obj->getExcludeScenes()) {
			OBSDataAutoRelease d = obs_data_create();
			obs_data_set_string(d, "name", QT_TO_UTF8(n));
			obs_data_array_push_back(list, d);
		}
		obs_data_set_array(settings, include ? "include_scenes" : "exclude_scenes", list);
	}
}

void Mediaboard::loadMedia(OBSDataArray array)
{
	loadingMedia = true;
	auto done = qScopeGuard([this]() { loadingMedia = false; });
	for (size_t i = 0; i < obs_data_array_count(array); i++) {
		OBSDataAutoRelease settings = obs_data_array_item(array, i);

		obs_data_set_default_string(settings, "name", obs_module_text("Sound"));

		QString name = obs_data_get_string(settings, "name");
		QString path = obs_data_get_string(settings, "path");
		MediaObj *obj = add(name, path);
		loadMediaSettings(obj, settings);
		updateItemTooltip(obj);
	}
}

void Mediaboard::loadMediaSettings(MediaObj *obj, obs_data_t *settings)
{
	obs_data_set_default_double(settings, "volume", 1.0);
	OBSDataArrayAutoRelease hotkeyArray = obs_data_get_array(settings, "sound_hotkey");

	obs_hotkey_load(obj->getHotkey(), hotkeyArray);
	OBSDataArrayAutoRelease pauseArray = obs_data_get_array(settings, "sound_pause_hotkey");
	obs_hotkey_load(obj->getPauseHotkey(), pauseArray);
	OBSDataArrayAutoRelease stopArray = obs_data_get_array(settings, "sound_stop_hotkey");
	obs_hotkey_load(obj->getStopHotkey(), stopArray);
	obj->setTrim(obs_data_get_int(settings, "trim_start"), obs_data_get_int(settings, "trim_end"));
	/* Older versions had one fade setting for the whole board. */
	obj->setFades(obs_data_has_user_value(settings, "fade_in_ms") ? (int)obs_data_get_int(settings, "fade_in_ms")
								      : fadeInMs,
		      obs_data_has_user_value(settings, "fade_out_ms") ? (int)obs_data_get_int(settings, "fade_out_ms")
								       : fadeOutMs);
	obj->setDimPercent((int)obs_data_get_int(settings, "dim_percent"));
	obj->setAutoPlay(obs_data_get_bool(settings, "auto_play"));
	OBSDataAutoRelease position = obs_data_get_obj(settings, "position");
	obj->setPosition(position ? QByteArray(obs_data_get_json(position)) : QByteArray());
	for (bool include : {false, true}) {
		OBSDataArrayAutoRelease list =
			obs_data_get_array(settings, include ? "include_scenes" : "exclude_scenes");
		QStringList &target = include ? obj->getIncludeScenes() : obj->getExcludeScenes();
		target.clear();
		for (size_t j = 0; j < obs_data_array_count(list); j++) {
			OBSDataAutoRelease d = obs_data_array_item(list, j);
			target.append(QT_UTF8(obs_data_get_string(d, "name")));
		}
	}
	obj->setLoopEnabled(obs_data_get_bool(settings, "loop"));
	obj->setVolume((float)obs_data_get_double(settings, "volume"));
}

void Mediaboard::save(OBSData saveData)
{
	storePositions();
	QMainWindow *window = (QMainWindow *)obs_frontend_get_main_window();
	QDockWidget *dock = static_cast<QDockWidget *>(parent());

	OBSDataArray array = saveMedia();
	obs_data_set_array(saveData, "mediaboard_array", array);

	if (!obs_obj_invalid(source)) {
		OBSDataAutoRelease sourceData = obs_save_source(source);
		/* As the older versions know it: they can open it too. */
		obs_data_set_string(sourceData, "id", "ffmpeg_source");
		obs_data_set_string(sourceData, "versioned_id", "ffmpeg_source");
		obs_data_set_obj(saveData, "mediaboard_source", sourceData);
	}

	if (deleted)
		obs_data_erase(saveData, "mediaboard_source");
	obs_data_set_bool(saveData, "deleted", deleted);
	OBSDataAutoRelease sorts = obs_data_create();
	for (auto it = sortKeys.cbegin(); it != sortKeys.cend(); ++it)
		obs_data_set_int(sorts, QT_TO_UTF8(QString(" " + it.key())), it.value());
	obs_data_set_obj(saveData, "sorts", sorts);
	obs_data_set_bool(saveData, "dock_visible", dock->isVisible());
	obs_data_set_bool(saveData, "dock_floating", dock->isFloating());
	obs_data_set_string(saveData, "dock_geometry", dock->saveGeometry().toBase64().constData());
	obs_data_set_int(saveData, "dock_area", window->dockWidgetArea(dock));
	obs_data_set_bool(saveData, "grid_mode", ui->list->GetGridMode());

	MediaObj *obj = getCurrentMediaObj();

	if (obj)
		obs_data_set_string(saveData, "current_sound", QT_TO_UTF8(obj->getName()));

	obs_data_set_bool(saveData, "use_countdown", ui->mediaControls->countDownTimer);

	obs_data_set_bool(saveData, "allow_overlap", allowOverlap);
	obs_data_set_bool(saveData, "stack_by_list", stackByList);
	obs_data_set_bool(saveData, "auto_crossfade", autoCrossfade);
	obs_data_set_int(saveData, "crossfade_ms", crossfadeMs);
	obs_data_set_bool(saveData, "link_fades", linkFades);
	obs_data_set_int(saveData, "fade_in_ms", fadeInMs);
	obs_data_set_int(saveData, "fade_out_ms", fadeOutMs);
	obs_data_set_bool(saveData, "click_select_mode", clickSelectMode);
	obs_data_set_bool(saveData, "double_click_toggle", doubleClickToggle);
	obs_data_set_bool(saveData, "double_click_pause", doubleClickPause);
	OBSDataArrayAutoRelease outputs = obs_data_array_create();
	for (auto &l : listeners) {
		OBSDataAutoRelease d = obs_data_create();
		obs_data_set_string(d, "id", QT_TO_UTF8(l->id));
		obs_data_set_string(d, "name", QT_TO_UTF8(l->name));
		obs_data_array_push_back(outputs, d);
	}
	obs_data_set_array(saveData, "monitor_devices", outputs);
	obs_data_set_bool(saveData, "monitor_devices_on", listenersOn);
	obs_data_set_bool(saveData, "monitor_obs", monitorObs);
	obs_data_set_int(saveData, "listen_mixers", listenMixers);
	obs_data_set_bool(saveData, "hide_covers", hideCovers);

	OBSDataArrayAutoRelease excludes = obs_data_array_create();
	for (const auto &name : excludeScenes) {
		OBSDataAutoRelease obj = obs_data_create();
		obs_data_set_string(obj, "name", name.c_str());
		obs_data_array_push_back(excludes, obj);
	}
	obs_data_set_array(saveData, "exclude_scenes", excludes);

	OBSDataArrayAutoRelease includes = obs_data_array_create();
	for (const auto &name : includeScenes) {
		OBSDataAutoRelease obj = obs_data_create();
		obs_data_set_string(obj, "name", name.c_str());
		obs_data_array_push_back(includes, obj);
	}
	obs_data_set_array(saveData, "include_scenes", includes);

	obs_data_set_string(saveData, "board_name", QT_TO_UTF8(boardName));

	OBSDataArrayAutoRelease groups = obs_data_array_create();
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		if (!isGroupItem(item))
			continue;
		OBSDataAutoRelease g = obs_data_create();
		obs_data_set_string(g, "name", QT_TO_UTF8(item->text()));
		obs_data_set_bool(g, "collapsed", item->data(MediaRenameDelegate::CollapsedRole).toBool());
		int before = 0;
		for (int j = 0; j < i; j++) {
			QListWidgetItem *o = ui->list->item(j);
			if (!isGroupItem(o) && o->data(MediaRenameDelegate::MemberRole).toString().isEmpty())
				before++;
		}
		obs_data_set_int(g, "ungrouped_before", before);
		QString folder = item->data(FolderRole).toString();
		if (!folder.isEmpty()) {
			obs_data_set_string(g, "folder", QT_TO_UTF8(folder));
			obs_data_set_bool(g, "folder_auto", item->data(FolderAutoRole).toBool());
			obs_data_set_string(g, "folder_known",
					    QT_TO_UTF8(item->data(FolderKnownRole).toStringList().join("\n")));
		}
		obs_data_array_push_back(groups, g);
	}
	obs_data_set_array(saveData, "groups", groups);

	/* Where the media without a place of their own sit in the hidden scene. */
	if (savedTransform)
		obs_data_set_obj(saveData, "scene_item_transform", savedTransform);
}

void Mediaboard::loadSource(OBSData saveData)
{
	OBSDataAutoRelease sourceData = obs_data_get_obj(saveData, "mediaboard_source");

	if (sourceData) {
		obs_data_set_obj(sourceData, "settings", nullptr);
		obs_data_set_string(sourceData, "id", BoardOutput::Id);
		obs_data_set_string(sourceData, "versioned_id", BoardOutput::Id);
		source = obs_load_source(sourceData);
		obs_source_set_hidden(source, true);

		if (obs_obj_invalid(source))
			return;
		/* Older versions played a media on this source. */
		for (const char *name : {"Mediaboard Volume", "Mediaboard Hide Covers", "Media Board Fade",
					 "Soundboard Volume", "Soundboard Hide Covers"})
			removeLegacyFilter(source, name);
	}
}

void Mediaboard::loadListeners(obs_data_t *data)
{
	listeners.clear();
	OBSDataArrayAutoRelease outputs = obs_data_get_array(data, "monitor_devices");
	for (size_t i = 0; i < obs_data_array_count(outputs); i++) {
		OBSDataAutoRelease d = obs_data_array_item(outputs, i);
		auto l = std::make_unique<Listener>();
		l->id = QT_UTF8(obs_data_get_string(d, "id"));
		l->name = QT_UTF8(obs_data_get_string(d, "name"));
		listeners.push_back(std::move(l));
	}
}

void Mediaboard::applyDefaults()
{
	OBSDataAutoRelease d = PluginSettings::defaults();
	allowOverlap = obs_data_get_bool(d, "allow_overlap");
	stackByList = obs_data_get_bool(d, "stack_by_list");
	autoCrossfade = obs_data_get_bool(d, "auto_crossfade");
	crossfadeMs = (int)obs_data_get_int(d, "crossfade_ms");
	clickSelectMode = obs_data_get_bool(d, "click_select_mode");
	doubleClickToggle = obs_data_get_bool(d, "double_click_toggle");
	doubleClickPause = obs_data_get_bool(d, "double_click_pause");
	hideCovers = obs_data_get_bool(d, "hide_covers");
	ui->list->SetGridMode(obs_data_get_bool(d, "grid_mode"));
	loadListeners(d);
	monitorObs = listeners.empty();
	monitoringLater = obs_data_get_bool(d, "monitoring");
	undoReady = false;
}

void Mediaboard::load(OBSData saveData)
{
	migrateLegacyKeys(saveData);
	QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget());
	if (!dock)
		dock = window->findChild<QDockWidget *>(dockId);
	if (!dock)
		return;

	setDeleted(boardId.isEmpty() && obs_data_get_bool(saveData, "deleted"));

	QString savedName = obs_data_get_string(saveData, "board_name");
	/* Renamed "Media board": update the default names of older versions. */
	for (const char *legacy : {"Soundboard", "Media board"}) {
		QString l = legacy;
		if (savedName == l || savedName.startsWith(l + " "))
			savedName = QTStr("Mediaboard") + savedName.mid(l.size());
	}
	if (!savedName.isEmpty())
		setBoardName(savedName);

	/* Fades of older versions (one setting for the whole board). */
	fadeInMs = (int)obs_data_get_int(saveData, "fade_in_ms");
	fadeOutMs = (int)obs_data_get_int(saveData, "fade_out_ms");

	savedTransform = obs_data_get_obj(saveData, "scene_item_transform");

	if (!deleted)
		loadSource(saveData);

	OBSDataArrayAutoRelease array = obs_data_get_array(saveData, "mediaboard_array");
	loadMedia(array.Get());

	/* Groups: sounds without a group stay on top, then each group header
	 * followed by its sounds. */
	{
		std::vector<QListWidgetItem *> sounds;
		for (int i = 0; i < ui->list->count(); i++)
			sounds.push_back(ui->list->item(i));

		for (size_t i = 0; i < obs_data_array_count(array) && i < sounds.size(); i++) {
			OBSDataAutoRelease settings = obs_data_array_item(array, i);
			sounds[i]->setData(MediaRenameDelegate::MemberRole,
					   QT_UTF8(obs_data_get_string(settings, "group")));
		}

		/* Each group comes after a number of media without group (older
		 * versions: after all of them). */
		std::vector<std::pair<QListWidgetItem *, int>> headers;
		OBSDataArrayAutoRelease groups = obs_data_get_array(saveData, "groups");
		for (size_t g = 0; g < obs_data_array_count(groups); g++) {
			OBSDataAutoRelease gd = obs_data_array_item(groups, g);
			QListWidgetItem *header =
				addGroup(QT_UTF8(obs_data_get_string(gd, "name")), obs_data_get_bool(gd, "collapsed"));
			int pos = obs_data_has_user_value(gd, "ungrouped_before")
					  ? (int)obs_data_get_int(gd, "ungrouped_before")
					  : INT_MAX;
			QString folder = QT_UTF8(obs_data_get_string(gd, "folder"));
			if (!folder.isEmpty()) {
				header->setData(FolderRole, folder);
				header->setData(FolderAutoRole, obs_data_get_bool(gd, "folder_auto"));
				header->setData(FolderKnownRole, QT_UTF8(obs_data_get_string(gd, "folder_known"))
									 .split("\n", Qt::SkipEmptyParts));
			}
			headers.push_back({header, pos});
		}
		QSet<QString> names;
		for (auto &hp : headers)
			names.insert(hp.first->text());
		std::vector<QListWidgetItem *> ungrouped;
		for (QListWidgetItem *it : sounds) {
			if (!names.contains(it->data(MediaRenameDelegate::MemberRole).toString())) {
				it->setData(MediaRenameDelegate::MemberRole, QString());
				ungrouped.push_back(it);
			}
		}
		std::vector<QListWidgetItem *> order;
		size_t next = 0;
		auto emitGroups = [&](size_t k, bool rest) {
			for (auto &hp : headers) {
				if (rest ? hp.second < (int)k : hp.second != (int)k)
					continue;
				order.push_back(hp.first);
				for (QListWidgetItem *it : sounds)
					if (it->data(MediaRenameDelegate::MemberRole).toString() == hp.first->text())
						order.push_back(it);
			}
		};
		for (; next <= ungrouped.size(); next++) {
			emitGroups(next, false);
			if (next < ungrouped.size())
				order.push_back(ungrouped[next]);
		}
		for (auto &hp : headers)
			if (hp.second > (int)ungrouped.size()) {
				hp.second = (int)ungrouped.size() + 1;
			}
		emitGroups(ungrouped.size() + 1, false);
		while (ui->list->count())
			ui->list->takeItem(0);
		for (QListWidgetItem *it : order)
			ui->list->addItem(it);
		applyGroupVisibility();
	}

	/* An import leaves the dock where it is. */
	if (!obs_data_get_bool(saveData, "keep_dock")) {
		const char *geometry = obs_data_get_string(saveData, "dock_geometry");

		if (geometry && *geometry)
			dock->restoreGeometry(QByteArray::fromBase64(QByteArray(geometry)));

		const auto dockArea = static_cast<Qt::DockWidgetArea>(obs_data_get_int(saveData, "dock_area"));

		if (dockArea)
			window->addDockWidget(dockArea, dock);

		bool visible = obs_data_get_bool(saveData, "dock_visible");
		dock->setVisible(visible);

		obs_data_set_default_bool(saveData, "dock_floating", true);
		bool floating = obs_data_get_bool(saveData, "dock_floating");
		dock->setFloating(floating);
	}

	obs_data_set_default_bool(saveData, "grid_mode", false);
	bool grid = obs_data_get_bool(saveData, "grid_mode");
	ui->list->SetGridMode(grid);

	QString lastSound = obs_data_get_string(saveData, "current_sound");

	if (!lastSound.isEmpty()) {
		MediaObj *obj = findByName(lastSound);
		QListWidgetItem *item = obj ? findItem(obj) : nullptr;

		if (item)
			ui->list->setCurrentItem(item);
		else
			ui->list->setCurrentRow(0);
	} else {
		ui->list->setCurrentRow(0);
	}

	bool countdown = obs_data_get_bool(saveData, "use_countdown");
	ui->mediaControls->countDownTimer = countdown;

	obs_data_set_default_bool(saveData, "allow_overlap", true);
	allowOverlap = obs_data_get_bool(saveData, "allow_overlap");
	obs_data_set_default_bool(saveData, "stack_by_list", true);
	stackByList = obs_data_get_bool(saveData, "stack_by_list");
	autoCrossfade = obs_data_get_bool(saveData, "auto_crossfade");
	obs_data_set_default_int(saveData, "crossfade_ms", 1000);
	crossfadeMs = (int)obs_data_get_int(saveData, "crossfade_ms");
	linkFades = obs_data_get_bool(saveData, "link_fades");
	clickSelectMode = obs_data_get_bool(saveData, "click_select_mode");
	obs_data_set_default_bool(saveData, "double_click_toggle", true);
	doubleClickToggle = obs_data_get_bool(saveData, "double_click_toggle");
	doubleClickPause = obs_data_get_bool(saveData, "double_click_pause");
	loadListeners(saveData);
	listenersOn = obs_data_get_bool(saveData, "monitor_devices_on");
	obs_data_set_default_bool(saveData, "monitor_obs", true);
	monitorObs = obs_data_get_bool(saveData, "monitor_obs");
	listenMixers = (uint32_t)obs_data_get_int(saveData, "listen_mixers");
	sortKeys.clear();
	OBSDataAutoRelease sorts = obs_data_get_obj(saveData, "sorts");
	for (obs_data_item_t *item = obs_data_first(sorts); item; obs_data_item_next(&item))
		sortKeys[QT_UTF8(obs_data_item_get_name(item)).mid(1)] =
			std::clamp((int)obs_data_item_get_int(item), 0, 2);
	folderTimer.start(); /* once the media are there */
	cues.clear();
	undoReady = false; /* what was loaded is the first state */
	hideCovers = obs_data_get_bool(saveData, "hide_covers");

	excludeScenes.clear();
	OBSDataArrayAutoRelease excludes = obs_data_get_array(saveData, "exclude_scenes");
	for (size_t i = 0; i < obs_data_array_count(excludes); i++) {
		OBSDataAutoRelease obj = obs_data_array_item(excludes, i);
		excludeScenes.insert(obs_data_get_string(obj, "name"));
	}

	includeScenes.clear();
	OBSDataArrayAutoRelease includes = obs_data_get_array(saveData, "include_scenes");
	for (size_t i = 0; i < obs_data_array_count(includes); i++) {
		OBSDataAutoRelease obj = obs_data_array_item(includes, i);
		includeScenes.insert(obs_data_get_string(obj, "name"));
	}
	applyOutput();
}

void Mediaboard::clear()
{
	ui->mediaControls->countDownTimer = false;
	ui->mediaControls->SetSource(nullptr);
	hideVolumeOverlay();
	replaces.clear();
	listeners.clear();
	listenersOn = false;
	monitorObs = true;
	folderTimer.stop();
	undoReady = false;
	sortKeys.clear();
	cues.clear();
	lengthTimer.stop();
	lengthQueue.clear();
	lengthProbes.clear();
	clearVoices();

	/* Leave the output channel. */
	if (outputChannel >= 0) {
		obs_source_t *current = obs_get_output_source(outputChannel);
		if (current && current == source.Get())
			obs_set_output_source(outputChannel, nullptr);
		obs_source_release(current);
	}

	if (shownScene) {
		shownRemovedSignal.Disconnect();
		obs_source_t *ps = obs_scene_get_source(shownScene);
		if (!obs_source_removed(ps))
			obs_source_remove(ps);
		shownScene = nullptr;
	}
	scene = nullptr;
	savedTransform = nullptr;
	placed.clear();
	BoardOutput::setMedia(source, {});
	BoardOutput::setScene(source, nullptr);
	source = nullptr;
	player = nullptr;

	prevPath = "";
	mainUuid.clear();
	excludeScenes.clear();
	includeScenes.clear();
	allowOverlap = true;
	stackByList = true;
	autoCrossfade = false;
	crossfadeMs = 1000;
	linkFades = false;

	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		QString uuid = item->data(Qt::UserRole).toString();

		MediaObj *obj = MediaObj::findByUUID(uuid);
		delete obj;
		obj = nullptr;
	}

	ui->list->clear();

	updateActions();
}

void Mediaboard::play(MediaObj *obj)
{
	if (!obj || obs_obj_invalid(source) || !player)
		return;
	wake();

	/* Mediaboard disabled on this scene. */
	if (outputExcluded)
		return;

	/* Not allowed on the current scene (media scene rules). */
	if (!allowedHere(obj) && obj->getDimPercent() == 0)
		return;

	QString path = obj->getPath();
	QString uuid = obj->getUUID();

	/* The media that fades out keeps its source, the new one gets another. */
	bool forceVoice = !allowOverlap && isMainActive() && mainUuid != uuid && fadeOutFor(player) > 0 &&
			  obs_source_media_get_state(player) == OBS_MEDIA_STATE_PLAYING;
	startNow(obj, forceVoice);
}

/* The main source is free for another media. */
void Mediaboard::releaseMain()
{
	storePositions();
	forgetSource(player);
	gainFactor[player.Get()] = 0.0;
	applyGain(player);
	mainStartedAt = 0;
	mainUuid.clear();
}

void Mediaboard::startNow(MediaObj *obj, bool forceVoice)
{
	QString path = obj->getPath();
	QString uuid = obj->getUUID();
	QListWidgetItem *item = findItem(obj);
	obs_source_t *started = nullptr;

	bool still = isImageFile(path);
	for (auto &v : voices) {
		if (v.uuid != uuid)
			continue;
		started = v.source;
		/* Already there: a sound restarts, a picture stays (and comes
		 * back if it was fading out). */
		if (!still) {
			obs_source_media_restart(started);
			beginStart(started);
		} else {
			auto f = fades.find(started);
			if (f != fades.end() && f->second.stopAfter)
				startFade(started, 1.0, fadeInFor(started), false);
		}
		break;
	}

	if (!started && !still && !allowOverlap && !forceVoice && isMainActive() && mainUuid != uuid)
		releaseMain();

	bool onMain = false;
	if (!started && (still || (isMainActive() && mainUuid != uuid))) {
		/* Pictures have their own source; and the main source may be busy. */
		started = playOnVoice(obj);
		if (started)
			beginStart(started);
	} else if (!started) {
		started = source;
		onMain = true;
		storePositions();
		mainUuid = uuid;
		mainStartedAt = QDateTime::currentMSecsSinceEpoch();
		applyPosition(player, obj);
		if (prevPath == path) {
			obs_source_media_restart(player);
			beginStart(player);
		} else {
			prevPath = path;
			unseekable.erase(player.Get());
			setCoverFilter(player, path);

			OBSDataAutoRelease settings = obs_data_create();
			obs_data_set_bool(settings, "looping", obj->loopEnabled());
			obs_data_set_string(settings, "local_file", QT_TO_UTF8(path));
			obs_data_set_bool(settings, "is_local_file", true);
			obs_data_set_bool(settings, "restart_on_activate", false);
			obs_source_update(player, settings);
			beginStart(player);
		}
	}

	if (started) {
		startOrder[started] = ++startCounter;
		if (!allowOverlap) {
			std::vector<obs_source_t *> olds;
			for (obs_source_t *src : activeSources())
				if (src != started && uuidForSource(src) != uuid)
					olds.push_back(src);
			replaces[started] = olds; /* see engineTick */
		}
		applyStacking();
	}

	selectRow(item);
	if (onMain)
		bindControls();
	else
		updateProgress();
}

void Mediaboard::itemRenamed(MediaObj *obj)
{
	QListWidgetItem *item = findItem(obj);

	if (item)
		item->setText(obj->getName());
	updateItemTooltip(obj);
}

void Mediaboard::connectMedia(MediaObj *obj)
{
	auto unlessMuted = [this](void (Mediaboard::*action)(MediaObj *)) {
		return [this, action](MediaObj *o) {
			if (QDateTime::currentMSecsSinceEpoch() >= hotkeysMutedUntil)
				(this->*action)(o);
		};
	};
	connect(obj, &MediaObj::hotkeyPressed, this, unlessMuted(&Mediaboard::toggle));
	connect(obj, &MediaObj::pauseHotkeyPressed, this, unlessMuted(&Mediaboard::togglePause));
	connect(obj, &MediaObj::stopHotkeyPressed, this, unlessMuted(&Mediaboard::stopSound));
	connect(obj, &MediaObj::renamed, this, &Mediaboard::itemRenamed);
}

MediaObj *Mediaboard::add(const QString &name_, const QString &path)
{
	QString name = getDefaultString(name_);

	MediaObj *obj = new MediaObj(name, path);

	QListWidgetItem *item = new QListWidgetItem(name);
	item->setData(Qt::UserRole, obj->getUUID());

	/* A new media goes right after the selected one (same group); when
	 * loading, the saved order is kept. */
	QListWidgetItem *current = ui->list->currentItem();
	if (!loadingMedia && current) {
		int row = ui->list->row(current) + 1;
		if (isGroupItem(current)) {
			current->setData(MediaRenameDelegate::CollapsedRole, false);
			item->setData(MediaRenameDelegate::MemberRole, current->text());
		} else {
			item->setData(MediaRenameDelegate::MemberRole, current->data(MediaRenameDelegate::MemberRole));
		}
		ui->list->insertItem(row, item);
		normalizeGroups();
	} else {
		ui->list->addItem(item);
	}
	ui->list->setCurrentItem(item);

	connectMedia(obj);

	updateItemTooltip(obj);
	updateActions();

	return obj;
}

void Mediaboard::on_actionAdd_triggered()
{
	static QString folder = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
	const QString audio = "*.mp3 *.aac *.ogg *.opus *.wav *.flac *.m4a";
	const QString video = "*.mp4 *.mov *.mkv *.webm *.avi *.gif";
	const QString images = "*.png *.jpg *.jpeg *.bmp *.webp *.tga";
	QStringList files = QFileDialog::getOpenFileNames(this, QTStr("OpenAudioFile"), folder,
							  QString("%1 (%2 %3 %4);;Audio (%2);;Video (%3);;Images (%4)")
								  .arg(QTStr("MediaFiles"), audio, video, images));
	if (files.isEmpty())
		return;
	folder = QFileInfo(files.first()).absolutePath();
	for (const QString &path : files)
		add(QFileInfo(path).fileName(), path);
}

void Mediaboard::on_actionEdit_triggered()
{
	MediaObj *obj = getCurrentMediaObj();

	if (!obj)
		return;

	MediaEdit edit(this);

	auto edited = [&]() {
		QString name = edit.getName();
		QString path = edit.getPath();
		bool loop = edit.loopChecked();

		obj->setName(name);
		obj->setPath(path);
		setMediaLoop(obj, loop);
		updateItemTooltip(obj);
	};

	connect(&edit, &QDialog::accepted, this, edited);

	edit.setName(obj->getName());
	edit.setPath(obj->getPath());
	edit.setLoopChecked(obj->loopEnabled());
	edit.exec();

	prevPath = "";
}

void Mediaboard::on_list_itemClicked()
{
	/* Shift or Ctrl (Cmd on macOS): select several rows. */
	if (QApplication::keyboardModifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier)) {
		bindControls();
		return;
	}

	if (QListWidgetItem *current = ui->list->currentItem()) {
		/* A group is only selected: its arrow folds and unfolds it. */
		if (isGroupItem(current)) {
			bindControls();
			return;
		}
	}

	/* Option/Alt + click: select only (no playback). */
	if (QApplication::keyboardModifiers() & Qt::AltModifier) {
		bindControls();
		return;
	}

	MediaObj *obj = getCurrentMediaObj();

	if (clickSelectMode) {
		/* Trial mode: a click only selects; clicking again on the selected
		 * sound while it plays moves the playhead to the clicked position. */
		/* The click that selected the sound doesn't move the playhead. */
		qint64 now = QDateTime::currentMSecsSinceEpoch();
		bool justSelected = now - selectionChangedAt < 600;
		bindControls();

		/* The release that ends a double click is not a seek. */
		if (justSelected || !obj || now - lastDoubleClickAt < QApplication::doubleClickInterval())
			return;

		QString uuid = obj->getUUID();
		obs_source_t *src = sourceForUuid(uuid);
		if (!src || isProblemMedia(obj, src))
			return; /* those use the seek bar under the list */

		obs_media_state state = obs_source_media_get_state(src);
		if (state != OBS_MEDIA_STATE_PLAYING && state != OBS_MEDIA_STATE_PAUSED)
			return;

		QListWidgetItem *item = findItem(obj);
		QRect rect = ui->list->itemRect(item);
		int right = std::min(rect.right(), ui->list->viewport()->width() - 1);
		/* Same area as the progress fill (after the group indent). */
		int left = rect.left() + 1 +
			   MediaRenameDelegate::indentFor(ui->list->indexFromItem(item), ui->list->GetGridMode());
		QPoint pos = ui->list->viewport()->mapFromGlobal(QCursor::pos());
		double fraction = std::clamp((double)(pos.x() - left) / std::max(1, right - 1 - left), 0.0, 1.0);

		if (doubleClickToggle) {
			/* Wait a moment: this click may be the start of a double
			 * click (which stops the sound instead). */
			pendingSeekUuid = uuid;
			pendingSeekFraction = fraction;
			pendingSeekTimer.start(QApplication::doubleClickInterval());
		} else {
			doSeek(uuid, fraction);
		}
		return;
	}

	toggle(obj);
}

obs_source_t *Mediaboard::sourceForUuid(const QString &uuid)
{
	for (auto &v : voices) {
		if (v.uuid == uuid)
			return v.source;
	}
	if (uuid == mainUuid && !obs_obj_invalid(player))
		return player;
	return nullptr;
}

void Mediaboard::doSeek(const QString &uuid, double fraction)
{
	obs_source_t *src = sourceForUuid(uuid);
	if (!src)
		return;

	obs_media_state state = obs_source_media_get_state(src);
	if (state != OBS_MEDIA_STATE_PLAYING && state != OBS_MEDIA_STATE_PAUSED)
		return;

	int64_t duration = obs_source_media_get_duration(src);
	int64_t begin = 0, end = duration;
	if (MediaObj *o = MediaObj::findByUUID(uuid)) {
		begin = o->getTrimStart();
		if (o->getTrimEnd() > 0)
			end = duration > 0 ? std::min(o->getTrimEnd(), duration) : o->getTrimEnd();
	}
	if (end > begin)
		obs_source_media_set_time(src, begin + (int64_t)(fraction * (double)(end - begin)));
	updateProgress();
}

/* Covers (pictures inside audio files) are made fully transparent with an
 * opacity filter on the source playing the file. Videos stay visible. */
void Mediaboard::setCoverFilter(obs_source_t *src, const QString &path)
{
	if (!src)
		return;

	const char *name = "Mediaboard Hide Covers";
	removeLegacyFilter(src, "Soundboard Hide Covers");
	bool wanted = hideCovers && isAudioFile(path);
	obs_source_t *filter = obs_source_get_filter_by_name(src, name);

	if (wanted && !filter) {
		OBSDataAutoRelease settings = obs_data_create();
		obs_data_set_double(settings, "opacity", 0.0);
		filter = obs_source_create_private("color_filter_v2", name, settings);
		if (filter)
			obs_source_filter_add(src, filter);
	} else if (!wanted && filter) {
		obs_source_filter_remove(src, filter);
	}
	obs_source_release(filter);
}

void Mediaboard::applyCoverFilter()
{
	/* Older versions put the filter on the whole scene. */
	for (obs_scene_t *s : {scene.Get(), shownScene.Get()}) {
		if (!s)
			continue;
		obs_source_t *ss = obs_scene_get_source(s);
		if (obs_source_t *old = obs_source_get_filter_by_name(ss, "Mediaboard Hide Covers")) {
			obs_source_filter_remove(ss, old);
			obs_source_release(old);
		}
	}

	if (!obs_obj_invalid(player))
		setCoverFilter(player, prevPath);
	for (auto &v : voices)
		setCoverFilter(v.source, v.path);
}

bool Mediaboard::isSoundPlaying(MediaObj *obj)
{
	if (!obj)
		return false;

	QString uuid = obj->getUUID();
	for (auto &v : voices) {
		if (v.uuid == uuid)
			return true;
	}

	if (uuid == mainUuid && !obs_obj_invalid(player)) {
		obs_media_state state = obs_source_media_get_state(player);
		return state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED ||
		       state == OBS_MEDIA_STATE_OPENING || state == OBS_MEDIA_STATE_BUFFERING;
	}

	return false;
}

void Mediaboard::stopSound(MediaObj *obj)
{
	if (obs_source_t *src = sourceForUuid(obj->getUUID()))
		requestStop(src);

	updateProgress();
}

void Mediaboard::togglePause(MediaObj *obj)
{
	obs_source_t *src = obj ? sourceForUuid(obj->getUUID()) : nullptr;
	if (!src || isStillSource(src))
		return;

	obs_media_state state = obs_source_media_get_state(src);
	if (state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED)
		obs_source_media_play_pause(src, state == OBS_MEDIA_STATE_PLAYING);
	updateProgress();
}

void Mediaboard::toggle(MediaObj *obj)
{
	if (!obj)
		return;

	/* Clicking a sound that is playing stops it (back to the start). */
	if (isSoundPlaying(obj)) {
		stopSound(obj);
		ui->list->setCurrentItem(findItem(obj));
		bindControls();
		return;
	}

	play(obj);
}

void Mediaboard::setSourceGain(obs_source_t *src, float volume)
{
	if (!src)
		return;

	/* Fixed (not translated) name so the same filter is found again. */
	const char *name = "Mediaboard Volume";
	removeLegacyFilter(src, "Soundboard Volume");
	obs_source_t *filter = obs_source_get_filter_by_name(src, name);

	if (!filter) {
		if (std::fabs(volume - 1.0f) < 0.001f)
			return; /* nothing to do, keep the filter list clean */

		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_double(s, "db", 0.0);
		filter = obs_source_create_private("gain_filter", name, s);
		if (!filter)
			return;
		obs_source_filter_add(src, filter);
		obs_source_filter_set_order(src, filter, OBS_ORDER_MOVE_TOP);
	}

	double db = volume <= 0.0001f ? -100.0 : 20.0 * std::log10((double)volume);
	OBSDataAutoRelease s = obs_data_create();
	obs_data_set_double(s, "db", db);
	obs_source_update(filter, s);
	obs_source_release(filter);
}

void Mediaboard::applyVolume(MediaObj *obj)
{
	QString uuid = obj->getUUID();

	for (auto &v : voices) {
		if (v.uuid == uuid)
			applyGain(v.source);
	}

	if (uuid == mainUuid && !obs_obj_invalid(player))
		applyGain(player);

	updateItemTooltip(obj);
}

void Mediaboard::updateItemTooltip(MediaObj *obj)
{
	QListWidgetItem *item = findItem(obj);
	if (!item)
		return;

	int percent = (int)std::lround(obj->getVolume() * 100.0f);
	QString tip = QString("%1 - %2 %3%").arg(obj->getName(), QTStr("SoundVolume")).arg(percent);
	if (obj->isTrimmed()) {
		QString end = obj->getTrimEnd() > 0 ? MediaRenameDelegate::timerString(obj->getTrimEnd()).mid(1)
						    : QString::fromUtf8("\u2026");
		tip += QString::fromUtf8(" \u00B7 \u2702 %1 \u2192 %2")
			       .arg(MediaRenameDelegate::timerString(obj->getTrimStart()).mid(1), end);
	}
	item->setToolTip(tip + "\n" + QTStr("LongPressTip"));
	item->setData(MediaRenameDelegate::LoopRole, obj->loopEnabled());
	item->setData(MediaRenameDelegate::StillRole, isImageFile(obj->getPath()));
}

QSlider *Mediaboard::addPercentWidget(QMenu *menu, const QString &labelText, int max, std::function<int()> get,
				      std::function<void(int)> set)
{
	QWidget *w = new QWidget(menu);
	QHBoxLayout *layout = new QHBoxLayout(w);
	layout->setContentsMargins(12, 3, 12, 3);
	layout->setSpacing(6);

	QLabel *label = new QLabel(labelText, w);
	label->setVisible(!labelText.isEmpty());
	QSlider *slider = new QSlider(Qt::Horizontal, w);
	slider->setRange(0, max);
	slider->setMinimumWidth(110);
	QSpinBox *spin = new QSpinBox(w);
	spin->setRange(0, max);
	spin->setSuffix(" %");
	spin->setKeyboardTracking(true);
	/* Return/Enter in the field: apply the value and close the menu,
	 * without letting the key reach the list (it would start a rename). */
	spin->installEventFilter(this);
	spin->setProperty("sbVolumeSpin", true);

	int percent = get();
	slider->setValue(percent);
	spin->setValue(percent);

	layout->addWidget(label);
	layout->addWidget(slider, 1);
	layout->addWidget(spin);

	auto setVolume = set;

	connect(slider, &QSlider::valueChanged, spin, [spin](int v) {
		QSignalBlocker b(spin);
		spin->setValue(v);
	});
	connect(spin, &QSpinBox::valueChanged, slider, [slider](int v) {
		QSignalBlocker b(slider);
		slider->setValue(v);
	});
	connect(slider, &QSlider::valueChanged, this, setVolume);
	connect(spin, &QSpinBox::valueChanged, this, setVolume);

	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(w);
	menu->addAction(action);
	return slider;
}

void Mediaboard::addVolumeWidget(QMenu *menu, MediaObj *obj)
{
	QString uuid = obj->getUUID();
	addPercentWidget(
		menu, QTStr("SoundVolume"), 200, [obj]() { return (int)std::lround(obj->getVolume() * 100.0f); },
		[this, uuid](int value) {
			MediaObj *o = MediaObj::findByUUID(uuid);
			if (!o)
				return;
			o->setVolume((float)value / 100.0f);
			applyVolume(o);
		});
}

/* The row under the mouse shows its length: read now if it isn't known. */
void Mediaboard::showLength(QListWidgetItem *item)
{
	MediaObj *obj = item ? MediaObj::findByUUID(item->data(Qt::UserRole).toString()) : nullptr;
	if (!obj || isImageFile(obj->getPath()))
		return;
	QString path = obj->getPath();
	if (path != hoverPath) { /* the date of the file is only looked at once */
		hoverPath = path;
		if (QFileInfo::exists(path) && !lengthKnown(path))
			requestLength(path);
	}
	int64_t end = lengthCache.value(path).length;
	if (end > 0 && obj->getTrimEnd() > 0)
		end = std::min(end, obj->getTrimEnd());
	qlonglong length = std::max<int64_t>(0, end - startPoint(obj));
	if (item->data(MediaRenameDelegate::LengthRole).toLongLong() != length)
		item->setData(MediaRenameDelegate::LengthRole, length);
}

bool Mediaboard::hitRowControl(const QPoint &pos, int *row, int *part)
{
	QListWidgetItem *item = ui->list->itemUnder(pos);
	if (!item)
		return false;

	QRect visible = ui->list->itemRect(item);
	bool grid = ui->list->GetGridMode();

	/* Group header: the arrow. */
	if (isGroupItem(item)) {
		if (!MediaRenameDelegate::arrowRect(visible).contains(pos))
			return false;
		*row = ui->list->row(item);
		*part = MediaRenameDelegate::PartArrow;
		return true;
	}

	bool active = item->data(MediaRenameDelegate::ProgressRole).isValid();
	bool still = item->data(MediaRenameDelegate::StillRole).toBool();
	auto c = MediaRenameDelegate::layoutControls(visible, grid, ui->list->font(), still,
						     item->data(MediaRenameDelegate::LengthRole).toLongLong());

	int p = MediaRenameDelegate::PartNone;
	if (active) {
		if (still)
			p = c.icon.contains(pos) ? MediaRenameDelegate::PartStop : MediaRenameDelegate::PartNone;
		else
			p = c.icon.contains(pos)   ? MediaRenameDelegate::PartIcon
			    : c.stop.contains(pos) ? MediaRenameDelegate::PartStop
			    : c.loop.contains(pos) ? MediaRenameDelegate::PartLoop
						   : MediaRenameDelegate::PartNone;
	} else if (c.icon.contains(pos)) {
		p = MediaRenameDelegate::PartPlay;
	} else if (!still && c.loop.contains(pos)) {
		p = MediaRenameDelegate::PartLoop;
	}
	if (p == MediaRenameDelegate::PartNone)
		return false;

	*row = ui->list->row(item);
	*part = p;
	return true;
}

void Mediaboard::rowControlClicked(int row, int part)
{
	QListWidgetItem *item = ui->list->item(row);
	if (!item)
		return;

	if (part == MediaRenameDelegate::PartArrow) {
		toggleGroup(item);
		return;
	}

	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj)
		return;

	if (part == MediaRenameDelegate::PartPlay) {
		ui->list->setCurrentItem(item);
		play(obj);
	} else if (part == MediaRenameDelegate::PartStop) {
		stopSound(obj);
	} else if (part == MediaRenameDelegate::PartLoop) {
		setMediaLoop(obj, !obj->loopEnabled());
	} else if (obs_source_t *src = sourceForUuid(obj->getUUID())) {
		bool paused = obs_source_media_get_state(src) == OBS_MEDIA_STATE_PAUSED;
		obs_source_media_play_pause(src, !paused);
	}
	updateProgress();
	ui->list->viewport()->update();
}

void Mediaboard::setMediaLoop(MediaObj *obj, bool loop)
{
	obj->setLoopEnabled(loop);
	updateItemTooltip(obj);

	/* Change it on the playing media without restarting it. */
	if (obs_source_t *src = sourceForUuid(obj->getUUID())) {
		if (!isStillSource(src)) {
			OBSDataAutoRelease settings = obs_data_create();
			obs_data_set_bool(settings, "looping", loop);
			obs_source_update(src, settings);
		}
	}
}

void Mediaboard::showVolumeOverlay()
{
	QListWidgetItem *item = ui->list->itemUnder(pressPos);
	if (!item)
		return;

	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj)
		return;

	hideVolumeOverlay();

	QWidget *viewport = ui->list->viewport();
	QRect rect = ui->list->itemRect(item);
	rect.setLeft(rect.left() +
		     MediaRenameDelegate::indentFor(ui->list->indexFromItem(item), ui->list->GetGridMode()));
	rect.setLeft(std::max(0, rect.left()));
	rect.setRight(std::min(viewport->width() - 1, rect.right()));

	/* Grid tiles can be narrow: make the bar wide enough to be usable. */
	int minWidth = std::min(viewport->width() - 4, 150);
	if (rect.width() < minWidth) {
		int center = rect.center().x();
		rect.setLeft(center - minWidth / 2);
		rect.setWidth(minWidth);
		if (rect.left() < 2)
			rect.moveLeft(2);
		if (rect.right() > viewport->width() - 3)
			rect.moveRight(viewport->width() - 3);
	}
	if (rect.height() > 40) {
		int center = rect.center().y();
		rect.setHeight(30);
		rect.moveTop(center - 15);
	}

	overlayUuid = obj->getUUID();
	volumeOverlay = new VolumeOverlay(viewport);
	volumeOverlay->setValue((int)std::lround(obj->getVolume() * 100.0f), false);
	volumeOverlay->setGeometry(rect);
	volumeOverlay->setToolTip(QTStr("VolumeOverlay.Tip"));

	QString uuid = overlayUuid;
	volumeOverlay->onChange = [this, uuid](int value) {
		MediaObj *o = MediaObj::findByUUID(uuid);
		if (!o)
			return;
		o->setVolume((float)value / 100.0f);
		applyVolume(o);
	};
	volumeOverlay->onInteract = [this]() {
		overlayHideTimer.start();
	};

	volumeOverlay->show();
	volumeOverlay->raise();
	volumeOverlay->beginDrag(QCursor::pos().x());
	volumeDragging = true;
}

void Mediaboard::hideVolumeOverlay()
{
	longPressTimer.stop();
	overlayHideTimer.stop();
	volumeDragging = false;

	if (volumeOverlay) {
		volumeOverlay->hide();
		volumeOverlay->deleteLater();
		volumeOverlay = nullptr;
	}
	overlayUuid.clear();
}

/* ---------- Groups ---------- */

bool Mediaboard::isGroupItem(QListWidgetItem *item)
{
	return item && item->data(MediaRenameDelegate::GroupRole).toBool();
}

QString Mediaboard::uniqueGroupName(const QString &base)
{
	auto exists = [this](const QString &n) {
		for (int i = 0; i < ui->list->count(); i++) {
			QListWidgetItem *it = ui->list->item(i);
			if (isGroupItem(it) && it->text() == n)
				return true;
		}
		return false;
	};
	if (!exists(base))
		return base;
	for (int i = 2;; i++) {
		QString n = QString("%1 %2").arg(base).arg(i);
		if (!exists(n))
			return n;
	}
}

QListWidgetItem *Mediaboard::addGroup(const QString &name, bool collapsed)
{
	QListWidgetItem *header = new QListWidgetItem(name);
	header->setData(Qt::UserRole, QString());
	header->setData(MediaRenameDelegate::GroupRole, true);
	header->setData(MediaRenameDelegate::CollapsedRole, collapsed);
	ui->list->addItem(header);
	return header;
}

void Mediaboard::applyGroupVisibility()
{
	QSet<QString> collapsed;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		if (isGroupItem(item) && item->data(MediaRenameDelegate::CollapsedRole).toBool())
			collapsed.insert(item->text());
	}
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		ui->list->setRowHidden(
			i, !isGroupItem(item) &&
				   collapsed.contains(item->data(MediaRenameDelegate::MemberRole).toString()));
	}
	ui->list->layoutGrid();
	ui->list->viewport()->update();
}

/* Each group header is followed by its media; media without group stay
 * where they are (above, between or below the groups). */
void Mediaboard::normalizeGroups()
{
	QList<QListWidgetItem *> items;
	QSet<QString> names;
	for (int i = 0; i < ui->list->count(); i++) {
		items << ui->list->item(i);
		if (isGroupItem(items.last()))
			names.insert(items.last()->text());
	}
	QList<QListWidgetItem *> order;
	for (QListWidgetItem *it : items) {
		if (isGroupItem(it)) {
			order << it;
			for (QListWidgetItem *m : items)
				if (!isGroupItem(m) &&
				    m->data(MediaRenameDelegate::MemberRole).toString() == it->text())
					order << m;
		} else if (!names.contains(it->data(MediaRenameDelegate::MemberRole).toString())) {
			it->setData(MediaRenameDelegate::MemberRole, QString());
			order << it;
		}
	}
	if (order != items) {
		QListWidgetItem *cur = ui->list->currentItem();
		QList<QListWidgetItem *> selected = ui->list->selectedItems();
		QSignalBlocker block(ui->list);
		while (ui->list->count())
			ui->list->takeItem(0);
		for (QListWidgetItem *it : order)
			ui->list->addItem(it);
		if (cur)
			ui->list->setCurrentItem(cur);
		for (QListWidgetItem *it : selected)
			it->setSelected(true);
	}
	applyGroupVisibility();
	applyStacking();
}

/* After a drag: a media dropped under an open group header, or between two
 * media of a group, joins it; anywhere else it has no group. A header
 * takes its media along. */
void Mediaboard::handleDrop()
{
	QList<QListWidgetItem *> moved = movedItems;
	movedItems.clear();
	int first = INT_MAX, last = -1;
	for (QListWidgetItem *it : moved) {
		int row = ui->list->row(it);
		if (row < 0)
			continue;
		first = std::min(first, row);
		last = std::max(last, row);
	}
	if (last >= 0) {
		auto neighbor = [&](int from, int step) -> QListWidgetItem * {
			for (int i = from + step; i >= 0 && i < ui->list->count(); i += step)
				if (!ui->list->isRowHidden(i) && !moved.contains(ui->list->item(i)))
					return ui->list->item(i);
			return nullptr;
		};
		QListWidgetItem *above = neighbor(first, -1), *below = neighbor(last, 1);
		QString g;
		if (above && isGroupItem(above)) {
			if (!above->data(MediaRenameDelegate::CollapsedRole).toBool())
				g = above->text();
		} else if (above && below && !isGroupItem(below)) {
			QString ga = above->data(MediaRenameDelegate::MemberRole).toString();
			if (ga == below->data(MediaRenameDelegate::MemberRole).toString())
				g = ga;
		}
		for (QListWidgetItem *it : moved)
			if (ui->list->row(it) >= 0 && !isGroupItem(it))
				it->setData(MediaRenameDelegate::MemberRole, g);
	}
	normalizeGroups();
}

void Mediaboard::toggleGroup(QListWidgetItem *header)
{
	if (!isGroupItem(header))
		return;
	header->setData(MediaRenameDelegate::CollapsedRole, !header->data(MediaRenameDelegate::CollapsedRole).toBool());
	applyGroupVisibility();
}

QListWidgetItem *Mediaboard::groupOf(QListWidgetItem *item)
{
	QString name = item ? item->data(MediaRenameDelegate::MemberRole).toString() : QString();
	for (int i = 0; !name.isEmpty() && i < ui->list->count(); i++) {
		QListWidgetItem *h = ui->list->item(i);
		if (isGroupItem(h) && h->text() == name)
			return h;
	}
	return nullptr;
}

void Mediaboard::moveToGroup(QListWidgetItem *item, QListWidgetItem *header)
{
	if (!item || isGroupItem(item))
		return;
	if (header) {
		header->setData(MediaRenameDelegate::CollapsedRole, false);
		/* At the end of the group. */
		QStringList members = groupUuids(header);
		bool wasCurrent = ui->list->currentItem() == item;
		QSignalBlocker block(ui->list);
		ui->list->takeItem(ui->list->row(item));
		int row = ui->list->row(header) + 1 + (int)members.size() -
			  (members.contains(item->data(Qt::UserRole).toString()) ? 1 : 0);
		ui->list->insertItem(row, item);
		if (wasCurrent)
			ui->list->setCurrentItem(item);
	}
	item->setData(MediaRenameDelegate::MemberRole, header ? header->text() : QString());
	normalizeGroups();
}

void Mediaboard::newGroupInteractive()
{
	bool ok = false;
	QString name = QInputDialog::getText(this, QTStr("NewGroup"), QTStr("NewGroup.Text"), QLineEdit::Normal,
					     uniqueGroupName(QTStr("Group")), &ok)
			       .trimmed();
	if (!ok || name.isEmpty())
		return;
	QListWidgetItem *header = addGroup(uniqueGroupName(name));
	ui->list->scrollToItem(header);
	applyGroupVisibility();
}

void Mediaboard::renameGroupInteractive(QListWidgetItem *header)
{
	if (!isGroupItem(header))
		return;
	bool ok = false;
	QString name = QInputDialog::getText(this, QTStr("RenameGroup"), QTStr("NewGroup.Text"), QLineEdit::Normal,
					     header->text(), &ok)
			       .trimmed();
	if (!ok || name.isEmpty() || name == header->text())
		return;
	QString old = header->text();
	header->setText(uniqueGroupName(name));
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		if (!isGroupItem(it) && it->data(MediaRenameDelegate::MemberRole).toString() == old)
			it->setData(MediaRenameDelegate::MemberRole, header->text());
	}
}

void Mediaboard::removeGroup(QListWidgetItem *header)
{
	if (!isGroupItem(header))
		return;
	/* The media stay where they are, without group. */
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		if (!isGroupItem(it) && it->data(MediaRenameDelegate::MemberRole).toString() == header->text())
			it->setData(MediaRenameDelegate::MemberRole, QString());
	}
	delete ui->list->takeItem(ui->list->row(header));
	normalizeGroups();
}

void Mediaboard::addMoveToGroupMenu(QMenu *menu, const QList<QListWidgetItem *> &items)
{
	std::vector<QListWidgetItem *> headers;
	for (int i = 0; i < ui->list->count(); i++) {
		if (isGroupItem(ui->list->item(i)))
			headers.push_back(ui->list->item(i));
	}
	if (headers.empty() || items.isEmpty())
		return;

	QMenu *sub = menu->addMenu(QTStr("MoveToGroup"));
	auto allIn = [&](QListWidgetItem *header) {
		return std::all_of(items.begin(), items.end(),
				   [&](QListWidgetItem *it) { return groupOf(it) == header; });
	};
	auto addTarget = [&](const QString &text, QListWidgetItem *header) {
		QAction *a = sub->addAction(text, this, [this, items, header]() {
			for (QListWidgetItem *it : items)
				moveToGroup(it, header);
		});
		a->setCheckable(true);
		a->setChecked(allIn(header));
	};
	addTarget(QTStr("NoGroup"), nullptr);
	sub->addSeparator();
	for (QListWidgetItem *h : headers)
		addTarget(h->text(), h);
}

/* A "label, slider, field in ms" row. */
static void addMsRow(QWidget *w, QGridLayout *grid, int row, const QString &label, int value, QObject *keyFilter,
		     std::function<void(int)> apply, QSpinBox **spinOut = nullptr)
{
	QSlider *slider = new QSlider(Qt::Horizontal, w);
	slider->setRange(0, 5000);
	slider->setSingleStep(50);
	slider->setPageStep(500);
	slider->setMinimumWidth(110);
	QSpinBox *spin = new QSpinBox(w);
	spin->setRange(0, 30000);
	spin->setSingleStep(50);
	spin->setSuffix(" ms");
	spin->setKeyboardTracking(true);
	spin->installEventFilter(keyFilter);
	spin->setProperty("sbVolumeSpin", true); /* Return applies and closes */

	slider->setValue(value);
	spin->setValue(value);

	/* The field has the value; the slider only goes up to 5 s. */
	QObject::connect(slider, &QSlider::valueChanged, spin, &QSpinBox::setValue);
	QObject::connect(spin, &QSpinBox::valueChanged, slider, [slider](int v) {
		QSignalBlocker b(slider);
		slider->setValue(v);
	});
	QObject::connect(spin, &QSpinBox::valueChanged, w, apply);

	grid->addWidget(new QLabel(label, w), row, 0);
	grid->addWidget(slider, row, 1);
	grid->addWidget(spin, row, 2);
	if (spinOut)
		*spinOut = spin;
}

/* The fades menu follows the play mode:
 * - several media at once: the fades of the selected media;
 * - one media at a time: the automatic crossfade, or without it the fades of
 *   the selected media. */
QMenu *Mediaboard::addFadesMenu(QMenu *parentMenu, const QStringList &uuids_, const QString &title, bool boardDefault)
{
	QMenu *menu = parentMenu->addMenu(QTStr("Fades"));
	menu->setToolTipsVisible(true);
	auto own = std::make_shared<QList<QAction *>>();

	if (!allowOverlap) {
		QWidget *w = new QWidget(menu);
		QHBoxLayout *layout = new QHBoxLayout(w);
		layout->setContentsMargins(12, 3, 12, 3);
		QCheckBox *check = new QCheckBox(QTStr("AutoCrossfade"), w);
		check->setToolTip(QTStr("AutoCrossfade.Tip"));
		check->setChecked(autoCrossfade);
		layout->addWidget(check);
		QWidgetAction *checkAction = new QWidgetAction(menu);
		checkAction->setDefaultWidget(w);
		menu->addAction(checkAction);

		QWidget *d = new QWidget(menu);
		QGridLayout *grid = new QGridLayout(d);
		grid->setContentsMargins(12, 3, 12, 3);
		grid->setHorizontalSpacing(6);
		grid->setColumnStretch(1, 1);
		addMsRow(d, grid, 0, QTStr("CrossfadeDuration"), crossfadeMs, this, [this](int v) { crossfadeMs = v; });
		QWidgetAction *duration = new QWidgetAction(menu);
		duration->setDefaultWidget(d);
		menu->addAction(duration);
		duration->setVisible(autoCrossfade);

		connect(check, &QCheckBox::toggled, menu, [this, own, duration](bool on) {
			autoCrossfade = on;
			duration->setVisible(on);
			for (QAction *a : *own)
				a->setVisible(!on);
		});
		*own << menu->addSeparator();
	}

	/* No media selected: the default fades of the board. They go to the
	 * media without fade, and to those that still follow the default; the
	 * others keep their own fades. */
	QStringList uuids = uuids_;
	if (boardDefault) {
		for (const QString &u : allMediaUuids()) {
			MediaObj *o = MediaObj::findByUUID(u);
			if (o && ((o->getFadeIn() == 0 && o->getFadeOut() == 0) ||
				  (o->getFadeIn() == fadeInMs && o->getFadeOut() == fadeOutMs)))
				uuids << u;
		}
	}
	QAction *heading = menu->addAction(title);
	heading->setEnabled(false);
	*own << heading;
	if (boardDefault) {
		*own << addFadeWidget(menu, uuids, fadeInMs, fadeOutMs,
				      [this](bool in, int v) { (in ? fadeInMs : fadeOutMs) = v; });
		int withFade = 0;
		for (const QString &u : allMediaUuids())
			if (MediaObj *o = MediaObj::findByUUID(u))
				withFade += (o->getFadeIn() > 0 || o->getFadeOut() > 0);
		*own << menu->addSeparator();
		QAction *info = menu->addAction(QTStr("FadesCount").arg(withFade));
		info->setEnabled(false);
		*own << info;
		*own << menu->addAction(QTStr("ResetAllFades"), this, [this]() {
			if (QMessageBox::question(this, QTStr("ResetAllFades"), QTStr("ConfirmResetFades")) !=
			    QMessageBox::Yes)
				return;
			for (const QString &u : allMediaUuids())
				if (MediaObj *o = MediaObj::findByUUID(u))
					o->setFades(0, 0);
			fadeInMs = fadeOutMs = 0;
		});
	} else {
		MediaObj *first = uuids.isEmpty() ? nullptr : MediaObj::findByUUID(uuids.first());
		*own << addFadeWidget(menu, uuids, first ? first->getFadeIn() : 0, first ? first->getFadeOut() : 0);
	}

	bool showOwn = allowOverlap || !autoCrossfade;
	for (QAction *a : *own)
		a->setVisible(showOwn);
	return menu;
}

QAction *Mediaboard::addFadeWidget(QMenu *menu, const QStringList &uuids, int in, int out,
				   std::function<void(bool, int)> onChange)
{
	QWidget *w = new QWidget(menu);
	QGridLayout *grid = new QGridLayout(w);
	grid->setContentsMargins(12, 3, 12, 3);
	grid->setHorizontalSpacing(6);
	grid->setVerticalSpacing(4);
	grid->setColumnStretch(1, 1);

	auto apply = [uuids, onChange](bool fadeIn, int v) {
		if (onChange)
			onChange(fadeIn, v);
		for (const QString &uuid : uuids) {
			MediaObj *o = MediaObj::findByUUID(uuid);
			if (!o)
				continue;
			if (fadeIn)
				o->setFades(v, o->getFadeOut());
			else
				o->setFades(o->getFadeIn(), v);
		}
	};
	QSpinBox *spinIn = nullptr, *spinOut = nullptr;
	addMsRow(w, grid, 0, QTStr("FadeIn"), in, this, [apply](int v) { apply(true, v); }, &spinIn);
	addMsRow(w, grid, 1, QTStr("FadeOut"), out, this, [apply](int v) { apply(false, v); }, &spinOut);

	/* Linked: moving one moves the other. */
	QCheckBox *link = new QCheckBox(QTStr("LinkFades"), w);
	link->setToolTip(QTStr("LinkFades.Tip"));
	link->setChecked(linkFades);
	connect(link, &QCheckBox::toggled, this, [this](bool on) { linkFades = on; });
	connect(spinIn, &QSpinBox::valueChanged, spinOut, [link, spinOut](int v) {
		if (link->isChecked())
			spinOut->setValue(v);
	});
	connect(spinOut, &QSpinBox::valueChanged, spinIn, [link, spinIn](int v) {
		if (link->isChecked())
			spinIn->setValue(v);
	});
	grid->addWidget(link, 2, 0, 1, 3);

	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(w);
	menu->addAction(action);
	return action;
}

/* Trim: start / end points of a sound, with live preview. */
void Mediaboard::openTrimDialog(MediaObj *obj)
{
	if (!obj)
		return;

	QString uuid = obj->getUUID();
	int64_t oldStart = obj->getTrimStart();
	int64_t oldEnd = obj->getTrimEnd();
	QString path = obj->getPath();

	QDialog dialog(this);
	dialog.setWindowTitle(QTStr("Trim.Title").arg(obj->getName()));
	dialog.setMinimumWidth(420);

	QVBoxLayout *layout = new QVBoxLayout(&dialog);
	QLabel *info = new QLabel(QTStr("Trim.Loading"), &dialog);
	info->setWordWrap(true);
	layout->addWidget(info);

	QGridLayout *grid = new QGridLayout();
	QSlider *startSlider = new QSlider(Qt::Horizontal, &dialog);
	QSlider *endSlider = new QSlider(Qt::Horizontal, &dialog);
	QDoubleSpinBox *startSpin = new QDoubleSpinBox(&dialog);
	QDoubleSpinBox *endSpin = new QDoubleSpinBox(&dialog);
	for (QDoubleSpinBox *spin : {startSpin, endSpin}) {
		spin->setDecimals(2);
		spin->setSingleStep(0.1);
		spin->setSuffix(" s");
		spin->setKeyboardTracking(false);
	}
	grid->addWidget(new QLabel(QTStr("Trim.Start"), &dialog), 0, 0);
	grid->addWidget(startSlider, 0, 1);
	grid->addWidget(startSpin, 0, 2);
	grid->addWidget(new QLabel(QTStr("Trim.End"), &dialog), 1, 0);
	grid->addWidget(endSlider, 1, 1);
	grid->addWidget(endSpin, 1, 2);
	grid->setColumnStretch(1, 1);
	layout->addLayout(grid);

	QHBoxLayout *buttonsRow = new QHBoxLayout();
	QPushButton *preview = new QPushButton(QString::fromUtf8("\u25B6 ") + QTStr("Trim.Preview"), &dialog);
	QPushButton *stop = new QPushButton(QString::fromUtf8("\u23F9"), &dialog);
	QPushButton *reset = new QPushButton(QTStr("Trim.Reset"), &dialog);
	buttonsRow->addWidget(preview);
	buttonsRow->addWidget(stop);
	buttonsRow->addStretch(1);
	buttonsRow->addWidget(reset);
	layout->addLayout(buttonsRow);

	QDialogButtonBox *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	layout->addWidget(box);
	connect(box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

	for (QWidget *wd : {(QWidget *)startSlider, (QWidget *)endSlider, (QWidget *)startSpin, (QWidget *)endSpin,
			    (QWidget *)preview, (QWidget *)reset})
		wd->setEnabled(false);

	int64_t duration = 0;
	bool updating = false;

	auto applyTrim = [&]() {
		MediaObj *o = MediaObj::findByUUID(uuid);
		if (!o || duration <= 0)
			return;
		int64_t start = startSlider->value();
		int64_t end = endSlider->value();
		o->setTrim(start, end >= duration - 5 ? 0 : end);
		updateItemTooltip(o);
	};
	auto sync = [&](int64_t start, int64_t end) {
		updating = true;
		startSlider->setValue((int)start);
		endSlider->setValue((int)end);
		startSpin->setValue(start / 1000.0);
		endSpin->setValue(end / 1000.0);
		updating = false;
		applyTrim();
	};

	connect(startSlider, &QSlider::valueChanged, &dialog, [&](int v) {
		if (updating)
			return;
		sync(std::min<int64_t>(v, endSlider->value() - 100), endSlider->value());
	});
	connect(endSlider, &QSlider::valueChanged, &dialog, [&](int v) {
		if (updating)
			return;
		sync(startSlider->value(), std::max<int64_t>(v, startSlider->value() + 100));
	});
	connect(startSpin, &QDoubleSpinBox::valueChanged, &dialog, [&](double v) {
		if (updating)
			return;
		sync(std::min<int64_t>((int64_t)std::lround(v * 1000), endSlider->value() - 100), endSlider->value());
	});
	connect(endSpin, &QDoubleSpinBox::valueChanged, &dialog, [&](double v) {
		if (updating)
			return;
		sync(startSlider->value(),
		     std::max<int64_t>((int64_t)std::lround(v * 1000), startSlider->value() + 100));
	});
	connect(reset, &QPushButton::clicked, &dialog, [&]() { sync(0, duration); });
	connect(preview, &QPushButton::clicked, &dialog, [&]() {
		MediaObj *o = MediaObj::findByUUID(uuid);
		if (!o)
			return;
		if (obs_source_t *src = sourceForUuid(uuid))
			hardStop(src);
		play(o);
	});
	connect(stop, &QPushButton::clicked, &dialog, [&]() {
		if (obs_source_t *src = sourceForUuid(uuid))
			hardStop(src);
		updateProgress();
	});

	/* Read the duration with a silent, private media source. */
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_bool(settings, "is_local_file", true);
	obs_data_set_string(settings, "local_file", QT_TO_UTF8(obj->getPath()));
	obs_data_set_bool(settings, "restart_on_activate", false);
	OBSSourceAutoRelease probe = obs_source_create_private("ffmpeg_source", "mediaboard-trim-probe", settings);
	if (probe)
		obs_source_set_muted(probe, true);

	QTimer poll;
	int tries = 0;
	connect(&poll, &QTimer::timeout, &dialog, [&]() {
		tries++;
		int64_t d = probe ? obs_source_media_get_duration(probe) : 0;
		if (d <= 0 && tries < 50)
			return;
		poll.stop();

		if (d <= 0) {
			probe = nullptr;
			info->setText(QTStr("FileNotFound.Text"));
			return;
		}
		duration = d;
		QString text = QTStr("Trim.Info").arg(MediaRenameDelegate::timerString(duration).mid(1));
		/* An audio file showing a picture has an embedded cover: OBS cannot
		 * seek in it, so the start point would be ignored. */
		if (isAudioFile(path) && obs_source_get_width(probe) > 0)
			text += "\n\n" + QTStr("Trim.CoverWarning");
		info->setText(text);
		dialog.adjustSize();
		for (QSlider *sl : {startSlider, endSlider})
			sl->setRange(0, (int)duration);
		for (QDoubleSpinBox *sp : {startSpin, endSpin})
			sp->setRange(0.0, duration / 1000.0);
		probe = nullptr;
		for (QWidget *wd : {(QWidget *)startSlider, (QWidget *)endSlider, (QWidget *)startSpin,
				    (QWidget *)endSpin, (QWidget *)preview, (QWidget *)reset})
			wd->setEnabled(true);
		sync(std::min(oldStart, duration), oldEnd > 0 ? std::min(oldEnd, duration) : duration);
	});
	poll.start(100);

	if (dialog.exec() != QDialog::Accepted) {
		if (MediaObj *o = MediaObj::findByUUID(uuid)) {
			o->setTrim(oldStart, oldEnd);
			updateItemTooltip(o);
		}
	}
	poll.stop();
}

bool Mediaboard::eventFilter(QObject *obj, QEvent *event)
{
	if (obj == ui->list->viewport()) {
		switch (event->type()) {
		case QEvent::ToolTip:
			if (ui->list->GetGridMode())
				return true; /* it would cover the buttons of the tile */
			break;
		case QEvent::MouseButtonPress:
		case QEvent::MouseButtonDblClick: {
			QMouseEvent *e = static_cast<QMouseEvent *>(event);
			if (volumeOverlay)
				hideVolumeOverlay();

			/* Empty space: nothing selected (gear menu then targets all). */
			if (e->button() == Qt::LeftButton && !ui->list->itemUnder(e->position().toPoint())) {
				ui->list->setProperty("clearing", true); /* see SceneTree::selectionChanged */
				ui->list->setCurrentItem(nullptr);
				ui->list->clearSelection();
				ui->list->setProperty("clearing", false);
				bindControls();
				pressedEmpty = true;
				return true;
			}
			pressedEmpty = false;

			/* Pause / resume / stop button on a playing row. */
			int row = -1, part = 0;
			if (e->button() == Qt::LeftButton && hitRowControl(e->position().toPoint(), &row, &part)) {
				longPressTimer.stop();
				swallowRelease = true;
				rowControlClicked(row, part);
				return true;
			}
			if (event->type() == QEvent::MouseButtonDblClick) {
				longPressTimer.stop();
				break;
			}
			if (e->button() == Qt::LeftButton) {
				pressPos = e->position().toPoint();
				if (ui->list->itemUnder(pressPos))
					longPressTimer.start();
			}
			break;
		}
		case QEvent::MouseMove: {
			QMouseEvent *e = static_cast<QMouseEvent *>(event);
			int row = -1, part = 0;
			hitRowControl(e->position().toPoint(), &row, &part);
			showLength(ui->list->itemUnder(e->position().toPoint()));
			if (row != hoverRow || part != hoverPart) {
				hoverRow = row;
				hoverPart = part;
				ui->list->viewport()->update();
			}
			/* No rubber band from the empty space. */
			if (swallowRelease || (pressedEmpty && (e->buttons() & Qt::LeftButton)))
				return true;
			if (volumeDragging && volumeOverlay) {
				volumeOverlay->dragTo((int)e->globalPosition().x());
				return true; /* no drag & drop of the sound meanwhile */
			}
			if (longPressTimer.isActive() &&
			    (e->position().toPoint() - pressPos).manhattanLength() > QApplication::startDragDistance())
				longPressTimer.stop();
			break;
		}
		case QEvent::MouseButtonRelease:
			longPressTimer.stop();
			if (swallowRelease) {
				swallowRelease = false;
				return true;
			}
			if (volumeDragging) {
				volumeDragging = false;
				overlayHideTimer.start();
				return true; /* not a click: don't play/stop the sound */
			}
			break;
		case QEvent::Leave:
			if (hoverRow != -1) {
				hoverRow = -1;
				hoverPart = 0;
				ui->list->viewport()->update();
			}
			break;
		default:
			break;
		}
	}

	if (event->type() == QEvent::KeyPress && obj->property("sbVolumeSpin").toBool()) {
		QKeyEvent *key = static_cast<QKeyEvent *>(event);
		if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
			QSpinBox *spin = static_cast<QSpinBox *>(obj);
			spin->interpretText();
			for (QWidget *w = spin->parentWidget(); w; w = w->parentWidget()) {
				if (QMenu *menu = qobject_cast<QMenu *>(w)) {
					/* close the whole menu chain */
					QMenu *top = menu;
					while (QMenu *parentMenu = qobject_cast<QMenu *>(top->parentWidget()))
						top = parentMenu;
					top->close();
					menu->close();
					break;
				}
			}
			return true;
		}
	}

	if (obj == stopAllButton) {
		if (event->type() == QEvent::Enter) {
			hoverStopAll = true;
			updateProgress();
		} else if (event->type() == QEvent::Leave) {
			hoverStopAll = false;
			updateProgress();
		}
	}

	return QWidget::eventFilter(obj, event);
}

void Mediaboard::updateActions()
{
	bool enable = ui->list->count() > 0;

	if (actionsEnabled == enable)
		return;

	ui->actionRemove->setEnabled(enable);

	for (QAction *action : ui->toolbar->actions()) {
		QWidget *widget = ui->toolbar->widgetForAction(action);

		if (!widget)
			continue;

		widget->style()->unpolish(widget);
		widget->style()->polish(widget);
	}

	actionsEnabled = enable;
}

void Mediaboard::on_actionRemove_triggered()
{
	if (selectedRows().size() > 1) {
		removeSelection();
		return;
	}

	if (isGroupItem(ui->list->currentItem())) {
		QRect row = ui->list->itemRect(ui->list->currentItem());
		removeMenu->exec(ui->list->viewport()->mapToGlobal(row.bottomLeft()));
		return;
	}

	MediaObj *obj = getCurrentMediaObj();

	if (!obj)
		return;

	QString name = obj->getName();

	QMessageBox::StandardButton reply = QMessageBox::question(this, MainStr("ConfirmRemove.Title"),
								  MainStr("ConfirmRemove.Text").arg(name),
								  QMessageBox::Yes | QMessageBox::No);

	if (reply == QMessageBox::No)
		return;

	QListWidgetItem *item = findItem(obj);
	delete ui->list->takeItem(ui->list->row(item));
	obj->deleteLater();

	updateActions();
}

void Mediaboard::on_actionDuplicate_triggered()
{
	QStringList uuids = selectedUuids();
	if (uuids.size() < 2) {
		MediaObj *obj = getCurrentMediaObj();
		uuids = obj ? QStringList{obj->getUUID()} : QStringList();
	}
	for (const QString &u : uuids) {
		MediaObj *obj = MediaObj::findByUUID(u);
		if (!obj)
			continue;
		MediaObj *copy = add(getDefaultString(obj->getName()), obj->getPath());
		copy->setLoopEnabled(obj->loopEnabled());
		copy->setVolume(obj->getVolume());
		copy->setFades(obj->getFadeIn(), obj->getFadeOut());
		copy->setTrim(obj->getTrimStart(), obj->getTrimEnd());
		updateItemTooltip(copy);
	}
}

/* In the Finder or the Explorer, with the file selected. */
static void showInFolder(const QString &path)
{
#if defined(__APPLE__)
	if (QFile::exists(path) && QProcess::startDetached("/usr/bin/open", {"-R", path}))
		return;
#elif defined(_WIN32)
	if (QFile::exists(path)) {
		QProcess explorer;
		explorer.setProgram("explorer.exe");
		explorer.setNativeArguments("/select,\"" + QDir::toNativeSeparators(path) + "\"");
		if (explorer.startDetached())
			return;
	}
#endif
	QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}

void Mediaboard::fillMediaMenu(QMenu *menu, QListWidgetItem *item)
{
	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj)
		return;
	menu->addAction(renameMedia);
	menu->addAction(ui->actionEdit);
	menu->addAction(ui->actionDuplicate);
	addMoveToGroupMenu(menu, {item});
	QString path = obj->getPath();
	menu->addAction(QTStr("OpenLocation"), this, [path]() {
		    showInFolder(path);
	    })->setEnabled(QFileInfo(path).absoluteDir().exists());
	menu->addSeparator();
	menu->addAction(ui->actionRemove);
}

void Mediaboard::on_list_customContextMenuRequested(const QPoint &pos)
{
	QListWidgetItem *item = ui->list->itemUnder(pos);

	/* Empty space: the menu of the gear. */
	if (!item) {
		ui->list->setProperty("clearing", true); /* see SceneTree::selectionChanged */
		ui->list->setCurrentItem(nullptr);
		ui->list->clearSelection();
		ui->list->setProperty("clearing", false);
		bindControls();
		gearMenu->exec(QCursor::pos());
		return;
	}

	QMenu popup(this);

	if (selectedRows().size() > 1 && item->isSelected()) {
		addSelectionMenu(&popup);
		MenuGuard::watch(&popup);
		popup.exec(QCursor::pos());
		return;
	}

	if (isGroupItem(item)) {
		fillAddMenu(popup.addMenu(QTStr("Add")));
		popup.addSeparator();
		popup.addAction(QTStr("RenameGroup") + "...", this, [this, item]() { renameGroupInteractive(item); });
		popup.addAction(QTStr("DeleteGroup"), this, [this, item]() { removeGroup(item); });
		popup.addAction(QTStr("DeleteGroupAndMedia") + "...", this,
				[this, item]() { removeGroupWithMedia(item); });
		addSortMenu(&popup, item);
		addFolderMenu(&popup, item);
		popup.addSeparator();
		QStringList members = groupUuids(item);
		MediaObj *first = members.isEmpty() ? nullptr : MediaObj::findByUUID(members.first());
		addFadesMenu(&popup, members, QTStr("FadesForGroup").arg(item->text()))->setEnabled(first != nullptr);
		addMediaSceneMenus(popup.addMenu(QTStr("Scenes")), members);
		MenuGuard::watch(&popup);
		popup.exec(QCursor::pos());
		return;
	}

	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj)
		return;
	bool still = isImageFile(obj->getPath());
	addMenuBox(&popup, QTStr("Loop"), obj->loopEnabled(), [this, obj](bool on) {
		setMediaLoop(obj, on);
	})->setEnabled(!still);
	addVolumeWidget(&popup, obj);
	popup.addSeparator();
	addFadesMenu(&popup, {obj->getUUID()}, obj->getName());
	popup.addAction(QTStr("Trim") + "...", this, [this, obj]() { openTrimDialog(obj); })->setEnabled(!still);
	addHotkeyMenu(&popup, obj);
	addPositionMenu(&popup, item);
	addMediaSceneMenus(popup.addMenu(QTStr("Scenes")), {obj->getUUID()});
	popup.addSeparator();
	fillMediaMenu(popup.addMenu(QTStr("Media")), item);
	MenuGuard::watch(&popup);
	popup.exec(QCursor::pos());
}

void Mediaboard::dragEnterEvent(QDragEnterEvent *event)
{
	// refuse drops of our own widgets
	if (event->source() != nullptr) {
		event->setDropAction(Qt::IgnoreAction);
		return;
	}

	if (event->mimeData()->hasUrls())
		event->acceptProposedAction();
}

void Mediaboard::dragLeaveEvent(QDragLeaveEvent *event)
{
	event->accept();
}

void Mediaboard::dragMoveEvent(QDragMoveEvent *event)
{
	event->acceptProposedAction();
}

void Mediaboard::dropEvent(QDropEvent *event)
{
	foreach(const QUrl &url, event->mimeData()->urls())
	{
		QString path = url.toLocalFile();
		QFileInfo fi(path);
		QString name = fi.fileName();
		if (fi.isDir()) {
			addFolder(path);
			continue;
		}
		if (!isSupportedFile(path))
			continue;

		add(name, path);
	}
}

void Mediaboard::editMediaName()
{
	QListWidgetItem *item = ui->list->currentItem();
	if (!item)
		return;
	if (isGroupItem(item)) {
		renameGroupInteractive(item);
		return;
	}
	removeAction(renameMedia);
	Qt::ItemFlags flags = item->flags();

	item->setFlags(flags | Qt::ItemIsEditable);
	ui->list->editItem(item);
	item->setFlags(flags);
}

void Mediaboard::mediaNameEdited(QWidget *editor)
{
	addAction(renameMedia);
	MediaObj *obj = getCurrentMediaObj();
	QLineEdit *edit = qobject_cast<QLineEdit *>(editor);
	QString name = edit->text().trimmed();

	if (!obj)
		return;

	QListWidgetItem *item = findItem(obj);
	QString origName = obj->getName();

	if (name == origName) {
		item->setText(origName);
		return;
	}

	if (name.isEmpty()) {
		item->setText(origName);
		QMessageBox::warning(this, MainStr("EmptyName.Title"), MainStr("EmptyName.Text"));
		return;
	}

	if (findByName(name)) {
		item->setText(origName);
		QMessageBox::warning(this, MainStr("NameExists.Title"), MainStr("NameExists.Text"));
		return;
	}

	obj->setName(name);
}

MediaRenameDelegate::MediaRenameDelegate(QObject *parent) : QStyledItemDelegate(parent) {}

void MediaRenameDelegate::setEditorData(QWidget *editor, const QModelIndex &index) const
{
	QStyledItemDelegate::setEditorData(editor, index);
	QLineEdit *lineEdit = qobject_cast<QLineEdit *>(editor);
	if (lineEdit)
		lineEdit->selectAll();
}

QString MediaRenameDelegate::timerString(qlonglong remaining)
{
	int secs = (int)((remaining + 999) / 1000);
	return QString::asprintf("-%d:%02d", secs / 60, secs % 60);
}

/* Readable from a distance, while the names stay light. */
static QFont timerFont(QFont font, bool grid)
{
	font.setBold(true);
	if (grid)
		return font;
	if (font.pointSizeF() > 0)
		font.setPointSizeF(font.pointSizeF() * 1.1);
	else
		font.setPixelSize(font.pixelSize() + 1);
	return font;
}

/* The buttons never move: they keep the same place whether the media plays or
 * not. */
MediaRenameDelegate::Controls MediaRenameDelegate::layoutControls(const QRect &visible, bool grid, const QFont &font,
								  bool still, qlonglong length)
{
	Controls c;
	QRect r = visible.adjusted(1, 1, -1, -1);
	QFontMetrics fm(timerFont(font, grid));

	if (grid) {
		/* A line at the bottom of the tile: stop in the middle, between
		 * loop and play, and the time on the right. */
		const int h = 18, top = r.bottom() - 6 - h;
		const char *widest = length >= 6000000 ? "-000:00" : length >= 600000 ? "-00:00" : "-0:00";
		int tw = still ? 0 : fm.horizontalAdvance(widest) + 2;
		c.timer = QRect(r.right() - 6 - tw, top, tw, h);
		c.stop = QRect(r.center().x() - h / 2, top, h, h);
		int over = still ? 0 : c.stop.right() + h + 3 - c.timer.left();
		if (over > 0) /* a long media in a narrow tile */
			c.stop.translate(-over, 0);
		c.icon = still ? c.stop : c.stop.translated(h + 1, 0);
		c.loop = c.stop.translated(-h - 1, 0);
		return c;
	}

	/* From the right: loop, play, stop, time. */
	int tw = still ? 0 : fm.horizontalAdvance(length >= 6000000 ? "-000:00" : "-00:00") + 6;
	int h = std::clamp(r.height() - 8, 10, 15);
	c.loop = QRect(r.right() - 5 - h, r.center().y() - h / 2 + 1, h, h);
	c.icon = still ? c.loop : c.loop.translated(-h - 1, 0);
	c.stop = c.icon.translated(-h - 1, 0);
	c.timer = QRect(c.stop.left() - tw - 4, r.top(), tw, r.height());
	return c;
}

int MediaRenameDelegate::indentFor(const QModelIndex &index, bool grid)
{
	if (grid || !index.isValid() || index.data(GroupRole).toBool())
		return 0;
	return index.data(MemberRole).toString().isEmpty() ? 0 : 22;
}

QRect MediaRenameDelegate::arrowRect(const QRect &visible)
{
	QRect r = visible.adjusted(1, 1, -1, -1);
	int s = std::clamp(r.height() - 4, 14, 20);
	return QRect(r.left() + 3, r.center().y() - s / 2 + 1, s, s);
}

namespace {
enum class Glyph { Play, Pause, Stop, Loop };

void drawGlyph(QPainter *p, const QRect &rect, Glyph glyph, const QColor &color, bool hovered, const QColor &hoverBg,
	       bool on = true)
{
	p->save();
	p->setRenderHint(QPainter::Antialiasing);

	if (hovered || (glyph == Glyph::Loop && on)) {
		QColor bg = hoverBg;
		if (glyph == Glyph::Loop && on && !hovered)
			bg.setAlpha(bg.alpha() * 2 / 3);
		p->setPen(Qt::NoPen);
		p->setBrush(bg);
		p->drawRoundedRect(QRectF(rect), 3, 3);
	}

	QRectF g = QRectF(rect).adjusted(rect.width() * 0.26, rect.height() * 0.26, -rect.width() * 0.26,
					 -rect.height() * 0.26);
	QColor c = color;
	if (glyph == Glyph::Loop && !on)
		c.setAlpha(110);
	p->setPen(Qt::NoPen);
	p->setBrush(c);

	switch (glyph) {
	case Glyph::Play: {
		QPolygonF tri;
		tri << QPointF(g.left() + g.width() * 0.1, g.top()) << QPointF(g.right(), g.center().y())
		    << QPointF(g.left() + g.width() * 0.1, g.bottom());
		p->drawPolygon(tri);
		break;
	}
	case Glyph::Pause: {
		qreal bw = g.width() * 0.34;
		p->drawRect(QRectF(g.left(), g.top(), bw, g.height()));
		p->drawRect(QRectF(g.right() - bw, g.top(), bw, g.height()));
		break;
	}
	case Glyph::Stop:
		p->drawRect(g.adjusted(g.width() * 0.05, g.height() * 0.05, -g.width() * 0.05, -g.height() * 0.05));
		break;
	case Glyph::Loop: {
		/* Circular arrow */
		QRectF ring = QRectF(rect).adjusted(rect.width() * 0.2, rect.height() * 0.2, -rect.width() * 0.2,
						    -rect.height() * 0.2);
		QPen pen(c, std::max(1.4, rect.width() / 9.0));
		pen.setCapStyle(Qt::FlatCap);
		p->setPen(pen);
		p->setBrush(Qt::NoBrush);
		p->drawArc(ring, 60 * 16, 280 * 16);

		/* Arrow head at the end of the arc (angle 60°, going clockwise). */
		const double a = 60.0 * M_PI / 180.0;
		QPointF end(ring.center().x() + ring.width() / 2 * std::cos(a),
			    ring.center().y() - ring.height() / 2 * std::sin(a));
		double hs = rect.width() * 0.22;
		QPolygonF head;
		head << QPointF(end.x() + hs * 0.9, end.y() - hs * 0.2) << QPointF(end.x() - hs * 0.5, end.y() - hs)
		     << QPointF(end.x() - hs * 0.3, end.y() + hs * 0.6);
		p->setPen(Qt::NoPen);
		p->setBrush(c);
		p->drawPolygon(head);
		break;
	}
	}

	p->restore();
}
} // namespace

void MediaRenameDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
{
	SceneTree *tree = qobject_cast<SceneTree *>(parent());
	bool grid = tree && tree->GetGridMode();

	/* A long name can make the row wider than the dock, and a tile can own
	 * the end of its line: work with the visible part only. */
	QRect visible = tree ? tree->itemRect(option.rect, index.data(GroupRole).toBool()) : option.rect;

	QPoint mouse;
	bool mouseIn = false;
	if (tree) {
		mouse = tree->viewport()->mapFromGlobal(QCursor::pos());
		mouseIn = (option.state & QStyle::State_MouseOver) && tree->viewport()->rect().contains(mouse) &&
			  visible.contains(mouse);
	}

	/* Group header row */
	if (index.data(GroupRole).toBool()) {
		painter->save();
		bool collapsed = index.data(CollapsedRole).toBool();
		bool selected = option.state & QStyle::State_Selected;

		QRect r = visible.adjusted(1, 1, -1, -1);
		QColor bg = selected ? option.palette.color(QPalette::Highlight) : QColor(255, 255, 255, 22);
		painter->setRenderHint(QPainter::Antialiasing);
		painter->setPen(Qt::NoPen);
		painter->setBrush(bg);
		painter->drawRoundedRect(QRectF(r), 3, 3);

		QColor fg = option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);

		/* Arrow, like the groups of the Sources dock: framed on hover. */
		QRect ar = arrowRect(visible);
		if (mouseIn && ar.contains(mouse)) {
			QColor frame = fg;
			frame.setAlpha(150);
			painter->setPen(QPen(frame, 1));
			painter->setBrush(Qt::NoBrush);
			painter->drawRoundedRect(QRectF(ar).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
		}
		QRectF g =
			QRectF(ar).adjusted(ar.width() * 0.3, ar.height() * 0.3, -ar.width() * 0.3, -ar.height() * 0.3);
		QPolygonF tri;
		if (collapsed)
			tri << g.topLeft() << QPointF(g.right(), g.center().y()) << g.bottomLeft();
		else
			tri << g.topLeft() << g.topRight() << QPointF(g.center().x(), g.bottom());
		painter->setPen(Qt::NoPen);
		painter->setBrush(fg);
		painter->drawPolygon(tri);

		QFont font = option.font;
		font.setBold(true);
		painter->setFont(font);
		painter->setPen(fg);
		QString text = index.data(Qt::DisplayRole).toString();
		QRect tr = r.adjusted(ar.right() - r.left() + 6, 0, -6, 0);
		QFontMetrics fm(font);
		text = fm.elidedText(text, Qt::ElideRight, tr.width());
		painter->drawText(tr, Qt::AlignLeft | Qt::AlignVCenter, text);
		painter->restore();
		return;
	}

	int indent = indentFor(index, grid);

	QVariant progressData = index.data(ProgressRole);
	bool paused = index.data(PausedRole).toBool();
	bool active = progressData.isValid();
	bool still = index.data(StillRole).toBool();
	bool loopOn = index.data(LoopRole).toBool();

	/* The remaining time, or the length of the media under the mouse. */
	qlonglong length = index.data(LengthRole).toLongLong();
	QString timerText;
	if (active && !still)
		timerText = timerString(index.data(RemainingRole).toLongLong());
	else if (mouseIn && !still && length > 0)
		timerText = timerString(length).mid(1);

	Controls controls = layoutControls(visible, grid, option.font, still, length);

	/* Loop button on an idle media: when the loop is on, or on hover. */
	bool showLoop = !still && (active || loopOn || mouseIn);
	bool selected = option.state & QStyle::State_Selected;
	QColor fg = option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
	QColor hoverBg = fg;
	hoverBg.setAlpha(50);

	if (grid) {
		/* A pad: the name on two lines, the buttons below. */
		QRectF pad = QRectF(visible).adjusted(3, 3, -3, -3);
		QColor bg = option.palette.color(selected ? QPalette::Highlight : QPalette::Text);
		if (!selected)
			bg.setAlpha(mouseIn ? 45 : 24);
		painter->save();
		painter->setRenderHint(QPainter::Antialiasing);
		painter->setPen(Qt::NoPen);
		painter->setBrush(bg);
		painter->drawRoundedRect(pad, 4, 4);
		painter->setFont(option.font);
		painter->setPen(fg);
		QFontMetrics fm(option.font);
		QRect area = pad.toRect().adjusted(6, 5, -6, 0);
		area.setHeight(fm.height() * 2);
		QTextLayout text(index.data(Qt::DisplayRole).toString(), option.font);
		QTextOption wrap(Qt::AlignHCenter);
		wrap.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
		text.setTextOption(wrap);
		QStringList lines;
		text.beginLayout();
		for (QTextLine line = text.createLine(); line.isValid() && lines.size() < 2; line = text.createLine()) {
			line.setLineWidth(area.width());
			lines << text.text().mid(line.textStart(), line.textLength()).trimmed();
			if (lines.size() == 2) /* the rest, shortened */
				lines[1] =
					fm.elidedText(text.text().mid(line.textStart()), Qt::ElideRight, area.width());
		}
		text.endLayout();
		painter->drawText(area, Qt::AlignCenter, lines.join("\n"));
		painter->restore();
	} else {
		/* Shorten long names ("...") to the visible width, keeping room
		 * for the buttons and the time when they are shown. */
		QStyleOptionViewItem opt(option);
		initStyleOption(&opt, index);
		opt.rect = visible.adjusted(indent, 0, 0, 0);
		QFontMetrics fm(opt.font);
		int left = visible.right() - 8;
		if (active || mouseIn)
			left = still ? controls.icon.left() : controls.timer.left();
		else if (showLoop)
			left = controls.loop.left();
		int reserved = visible.right() - left + 10 + indent;
		opt.text = fm.elidedText(opt.text, Qt::ElideRight, std::max(0, visible.width() - reserved));
		const QWidget *widget = option.widget;
		QStyle *style = widget ? widget->style() : QApplication::style();
		style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);
	}

	QColor dimmed = fg; /* like a loop that is off */
	dimmed.setAlpha(110);
	auto drawTime = [&](const QColor &color) {
		painter->save();
		painter->setFont(timerFont(option.font, grid));
		painter->setPen(color);
		painter->drawText(controls.timer, Qt::AlignRight | Qt::AlignVCenter, timerText);
		painter->restore();
	};

	if (!active) {
		if (showLoop)
			drawGlyph(painter, controls.loop, Glyph::Loop, fg, mouseIn && controls.loop.contains(mouse),
				  hoverBg, loopOn);
		if (mouseIn) {
			bool over = controls.icon.contains(mouse);
			drawGlyph(painter, controls.icon, Glyph::Play, over ? fg : dimmed, over, hoverBg);
			if (!still) /* nothing to stop yet */
				drawGlyph(painter, controls.stop, Glyph::Stop, dimmed, false, hoverBg);
			drawTime(dimmed);
		}
		return;
	}

	double progress = std::clamp(progressData.toDouble(), 0.0, 1.0);

	painter->save();

	/* The color of the text, so that it stands out in every theme, selected
	 * or not; lighter while paused. */
	QColor accent = fg;
	accent.setAlpha(paused ? 153 : 255);

	/* The playhead area: the row, without the group indent. */
	QRect r = grid ? visible.adjusted(3, 3, -3, -3) : visible.adjusted(1 + indent, 1, -1, -1);

	/* Fill the item according to the elapsed time. */
	QColor fill = accent;
	fill.setAlpha(paused ? 35 : 55);
	QRect filled = r;
	filled.setWidth((int)(r.width() * progress));
	painter->fillRect(filled, fill);

	/* Thin progress bar at the bottom. */
	QRect bar(r.left(), r.bottom() - 2, (int)(r.width() * progress), 3);
	painter->fillRect(bar, accent);

	/* Always the action the button does: pause while playing, play
	 * while paused, stop, and loop. */
	if (!still) {
		drawGlyph(painter, controls.icon, paused ? Glyph::Play : Glyph::Pause, fg,
			  mouseIn && controls.icon.contains(mouse), hoverBg);
		drawGlyph(painter, controls.loop, Glyph::Loop, fg, mouseIn && controls.loop.contains(mouse), hoverBg,
			  loopOn);
		drawTime(fg);
	}
	drawGlyph(painter, still ? controls.icon : controls.stop, Glyph::Stop, fg,
		  mouseIn && (still ? controls.icon : controls.stop).contains(mouse), hoverBg);

	painter->restore();
}

bool MediaRenameDelegate::eventFilter(QObject *editor, QEvent *event)
{
	if (event->type() == QEvent::KeyPress) {
		QKeyEvent *keyEvent = static_cast<QKeyEvent *>(event);
		switch (keyEvent->key()) {
		case Qt::Key_Escape: {
			QLineEdit *lineEdit = qobject_cast<QLineEdit *>(editor);
			if (lineEdit)
				lineEdit->undo();
			break;
		}
		case Qt::Key_Tab:
		case Qt::Key_Backtab:
			return false;
		}
	}

	return QStyledItemDelegate::eventFilter(editor, event);
}

/* ---------- obs-websocket: vendor "mediaboard" ----------
 * CallVendorRequest { vendorName: "mediaboard", requestType: ..., requestData: {...} }
 *   GetMediaboards                    -> { mediaboards: [ {name, id, sounds: [{name, uuid, group, state}]} ] }
 *   PlaySound / ToggleSound / StopSound / PauseSound  { sound: name or uuid, mediaboard?: name or id }
 *   StopAll                           { mediaboard?: name or id }  (all mediaboards if omitted)
 */
namespace {
void runOnUiThread(const std::function<void()> &fn)
{
	if (QThread::currentThread() == qApp->thread())
		fn();
	else
		QMetaObject::invokeMethod(qApp, fn, Qt::BlockingQueuedConnection);
}

Mediaboard *findBoard(const QString &key)
{
	for (Mediaboard *b : Mediaboard::all()) {
		if (b->boardName.compare(key, Qt::CaseInsensitive) == 0 || (!b->boardId.isEmpty() && b->boardId == key))
			return b;
	}
	return nullptr;
}

void wsGetMediaboards(obs_data_t *, obs_data_t *response, void *)
{
	runOnUiThread([response]() {
		OBSDataArrayAutoRelease list = obs_data_array_create();
		for (Mediaboard *b : Mediaboard::all()) {
			OBSDataAutoRelease d = obs_data_create();
			b->describe(d);
			obs_data_array_push_back(list, d);
		}
		obs_data_set_array(response, "boards", list);
		obs_data_set_bool(response, "success", true);
	});
}

void wsCommand(obs_data_t *request, obs_data_t *response, void *priv)
{
	QString command = QT_UTF8(static_cast<const char *>(priv));
	QString boardKey = QT_UTF8(obs_data_get_string(request, "board"));
	if (boardKey.isEmpty())
		boardKey = QT_UTF8(obs_data_get_string(request, "mediaboard"));
	QString soundKey = QT_UTF8(obs_data_get_string(request, "media"));
	if (soundKey.isEmpty())
		soundKey = QT_UTF8(obs_data_get_string(request, "sound"));

	runOnUiThread([&]() {
		QString error;
		std::vector<Mediaboard *> targets;
		if (!boardKey.isEmpty()) {
			if (Mediaboard *b = findBoard(boardKey))
				targets.push_back(b);
			else
				error = "media board not found";
		} else {
			targets = boards;
		}

		bool done = false;
		if (error.isEmpty()) {
			if (command == "StopAll") {
				for (Mediaboard *b : targets)
					b->remoteCommand(command, nullptr);
				done = true;
			} else if (soundKey.isEmpty()) {
				error = "missing \"media\"";
			} else {
				for (Mediaboard *b : targets) {
					if (MediaObj *obj = b->findSound(soundKey)) {
						done = b->remoteCommand(command, obj);
						break;
					}
				}
				if (!done)
					error = "media not found";
			}
		}

		obs_data_set_bool(response, "success", done);
		if (!error.isEmpty())
			obs_data_set_string(response, "error", QT_TO_UTF8(error));
	});
}

void registerWebsocketVendor()
{
	obs_websocket_vendor vendor = obs_websocket_register_vendor("mediaboard");
	if (!vendor) {
		blog(LOG_INFO, "[Mediaboard] obs-websocket not available: no remote control");
		return;
	}
	obs_websocket_vendor_register_request(vendor, "GetMediaBoards", wsGetMediaboards, nullptr);
	static const char *commands[] = {"PlayMedia", "ToggleMedia", "StopMedia", "PauseMedia", "LoopMedia", "StopAll"};
	for (const char *c : commands)
		obs_websocket_vendor_register_request(vendor, c, wsCommand, (void *)c);
	blog(LOG_INFO, "[Mediaboard] obs-websocket vendor 'mediaboard' registered");
}
} // namespace

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("cg2121");
OBS_MODULE_USE_DEFAULT_LOCALE("Mediaboard", "en-US")

bool obs_module_load(void)
{
	blog(LOG_INFO, "Mediaboard plugin version %s is loaded", PLUGIN_VERSION);
	BoardOutput::registerSource();

	return true;
}

void obs_module_post_load(void)
{
	obs_frontend_push_ui_translation(obs_module_get_string);

	Mediaboard *sb = new Mediaboard(QString(), QTStr("Mediaboard"), PRIMARY_CHANNEL);
	obs_frontend_add_dock_by_id("MediaboardDock", obs_module_text("Mediaboard"), sb);

	obs_frontend_pop_ui_translation();

	obs_frontend_add_event_callback(onEvent, nullptr);
	obs_frontend_add_save_callback(onSave, nullptr);

	registerWebsocketVendor();

	/* Tools > Mediaboard plugin */
	QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	QMenu *tools = new QMenu(window);
	tools->addAction(QTStr("AddBoard") + "...", []() { addBoardInteractive(); });
	tools->addAction(QTStr("ImportBoard") + "...", []() { primaryBoard()->importBoard(); });
	tools->addAction(QTStr("ExportBoards") + "...", &Mediaboard::exportSeveral);
	tools->addAction(QTStr("ShowTrash") + "...", &Mediaboard::showTrash);
	tools->addSeparator();
	tools->addAction(QTStr("MidiControl") + "...", [window]() { MidiControl::instance().showDialog(window); });
	tools->addAction(MainStr("Settings") + "...", [window]() { PluginSettings::showDialog(window); });
	static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(obs_module_text("PluginMenu")))->setMenu(tools);
}

void obs_module_unload(void)
{
	MidiControl::instance().shutdown();
	DeviceOutput::shutdown();
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Description");
}

MODULE_EXPORT const char *obs_module_name(void)
{
	return obs_module_text("Mediaboard");
}

QStringList Mediaboard::allMediaUuids()
{
	QStringList out;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		if (!isGroupItem(it))
			out << it->data(Qt::UserRole).toString();
	}
	return out;
}

QStringList Mediaboard::groupUuids(QListWidgetItem *header)
{
	QStringList out;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		if (!isGroupItem(it) && it->data(MediaRenameDelegate::MemberRole).toString() == header->text())
			out << it->data(Qt::UserRole).toString();
	}
	return out;
}

void Mediaboard::removeGroupWithMedia(QListWidgetItem *header)
{
	if (!isGroupItem(header))
		return;
	QStringList members = groupUuids(header);
	if (QMessageBox::question(this, QTStr("DeleteGroupAndMedia"),
				  QTStr("ConfirmDeleteGroupAndMedia").arg(header->text()).arg(members.size())) !=
	    QMessageBox::Yes)
		return;
	for (const QString &uuid : members) {
		MediaObj *o = MediaObj::findByUUID(uuid);
		if (!o)
			continue;
		if (obs_source_t *src = sourceForUuid(uuid))
			hardStop(src);
		if (QListWidgetItem *it = findItem(o))
			delete ui->list->takeItem(ui->list->row(it));
		o->deleteLater();
	}
	removeGroup(header);
	updateActions();
}

void Mediaboard::addMediaSceneMenus(QMenu *menu, const QStringList &uuids)
{
	MediaObj *first = uuids.isEmpty() ? nullptr : MediaObj::findByUUID(uuids.first());
	for (bool include : {false, true}) {
		QMenu *sub = menu->addMenu(QTStr(include ? "IncludeScenes" : "ExcludeScenes"));
		sub->setEnabled(first != nullptr);
		addSceneChecklist(
			sub,
			[uuids, include](const std::string &n) {
				QString name = QT_UTF8(n.c_str());
				for (const QString &u : uuids) {
					MediaObj *o = MediaObj::findByUUID(u);
					if (o &&
					    !(include ? o->getIncludeScenes() : o->getExcludeScenes()).contains(name))
						return false;
				}
				return !uuids.isEmpty();
			},
			[this, uuids, include](const std::string &n, bool on) {
				QString name = QT_UTF8(n.c_str());
				for (const QString &u : uuids) {
					MediaObj *o = MediaObj::findByUUID(u);
					if (!o)
						continue;
					QStringList &l = include ? o->getIncludeScenes() : o->getExcludeScenes();
					l.removeAll(name);
					if (on)
						l.append(name);
				}
				applyOutput(); /* stops (or dims) what isn't allowed here */
			});
		sub->addSeparator();
		/* Elsewhere: play quieter instead of stopping (0 % = stop). */
		addPercentWidget(
			sub, QTStr("DimOutside"), 100, [first]() { return first ? first->getDimPercent() : 0; },
			[this, uuids](int v) {
				for (const QString &u : uuids)
					if (MediaObj *o = MediaObj::findByUUID(u))
						o->setDimPercent(v);
				applyOutput();
			});
		if (include) {
			QAction *autoPlay = sub->addAction(QTStr("AutoPlayOnInclude"));
			autoPlay->setCheckable(true);
			autoPlay->setChecked(first && first->getAutoPlay());
			connect(autoPlay, &QAction::toggled, this, [uuids](bool on) {
				for (const QString &u : uuids)
					if (MediaObj *o = MediaObj::findByUUID(u))
						o->setAutoPlay(on);
			});
		}
	}
}

/* Media OBS can't seek well in: videos (key frames only), audio files with an
 * embedded picture, files where a seek already failed. */
bool Mediaboard::isProblemMedia(MediaObj *obj, obs_source_t *src)
{
	if (!obj || isImageFile(obj->getPath()))
		return false;
	if (!isAudioFile(obj->getPath()))
		return true;
	return src && (unseekable.count(src) || obs_source_get_base_width(src) > 0);
}

static QString clockText(int64_t ms)
{
	int64_t t = std::max<int64_t>(0, ms) / 1000;
	return t >= 3600 ? QString::asprintf("%d:%02d:%02d", (int)(t / 3600), (int)(t / 60 % 60), (int)(t % 60))
			 : QString::asprintf("%d:%02d", (int)(t / 60), (int)(t % 60));
}

void Mediaboard::updateSeekBar()
{
	MediaObj *obj = getCurrentMediaObj();
	obs_source_t *src = obj ? sourceForUuid(obj->getUUID()) : nullptr;

	/* Time of the selected media next to the gear, and its seek bar. When
	 * it does not play: its length, and where it will start. */
	QString full, small;
	bool playable = false;
	QListWidgetItem *current = ui->list->currentItem();
	obs_media_state state = src ? obs_source_media_get_state(src) : OBS_MEDIA_STATE_NONE;
	if (src && !isStillSource(src) && (state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED)) {
		int64_t duration = obs_source_media_get_duration(src);
		if (duration > 0) {
			small = clockText(obs_source_media_get_time(src));
			full = small + " / " + clockText(duration);
		}
		playable = true;
	} else if (obj && state != OBS_MEDIA_STATE_OPENING && state != OBS_MEDIA_STATE_BUFFERING && current &&
		   current->isSelected() && !isImageFile(obj->getPath())) {
		QString path = obj->getPath();
		/* The date of the file is only looked at now and then. */
		if (path != idlePath) {
			idlePath = path;
			if (QFileInfo::exists(path) && !lengthKnown(path))
				requestLength(path);
		}
		MediaLength length = lengthCache.value(path);
		if (length.length > 0) {
			int64_t start = startPoint(obj);
			small = clockText(length.length);
			full = start > 0 ? clockText(start) + " / " + small : small;
			ui->mediaControls->SetIdle(length.length, start, length.seekable);
			playable = true;
		}
	} else {
		idlePath.clear();
	}

	if (timeLabel) {
		int room = toolbarRoom({timeAction, spacerAction, playingLabelAction}) - 14 -
			   (playingLabelAction->isVisible() ? 30 : 0);
		QFontMetrics fm(timeLabel->font());
		QString text = fm.horizontalAdvance(full) <= room    ? full
			       : fm.horizontalAdvance(small) <= room ? small
								     : QString();
		if (timeLabel->text() != text)
			timeLabel->setText(text);
		if (timeLabel->toolTip() != full)
			timeLabel->setToolTip(full);
	}

	/* Always there, so the toolbar doesn't move with the selection. */
	if (!playable)
		ui->mediaControls->SetIdle(0, 0, false);
	if (!ui->mediaControls->SliderShown()) {
		ui->mediaControls->SetSliderVisible(true);
		ui->mediaControls->SetBarVisible(true);
	}
}
