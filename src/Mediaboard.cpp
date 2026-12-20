#include "Mediaboard.hpp"
#include "ui_Mediaboard.h"

#include <obs-frontend-api.h>
#include <obs-hotkey.h>
#include <obs-module.h>
#include <util/platform.h>
#include <util/util.hpp>

#include "plugin-support.h"

#include "components/SceneTree.hpp"
#include "components/MediaControls.hpp"
#include "dialogs/MediaEdit.hpp"
#include "models/MediaData.hpp"

#include <algorithm>
#include <QAction>
#include <QActionGroup>
#include <QCheckBox>
#include <QHash>
#include <QLabel>
#include <QPainter>
#include <QToolButton>
#include <QWidgetAction>
#include <QApplication>
#include <QHBoxLayout>
#include <QSlider>
#include <QSpinBox>
#include <cmath>
#include <QDateTime>
#include <QDialog>
#include <QScopeGuard>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QPushButton>
#include <QVBoxLayout>
#include <QInputDialog>
#include <QMouseEvent>
#include <QScrollBar>
#include <QWheelEvent>
#include <functional>
#include <QDockWidget>
#include <QDragEnterEvent>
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
	static const QStringList audio = {"mp3", "aac", "ogg", "oga", "opus", "wav", "flac", "m4a", "wma", "aif", "aiff"};
	return audio.contains(QFileInfo(path).suffix().toLower());
}

static bool isImageFile(const QString &path)
{
	static const QStringList images = {"png", "jpg", "jpeg", "bmp", "webp", "tga", "psd", "jxr"};
	return images.contains(QFileInfo(path).suffix().toLower());
}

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

	QString suggestion = QTStr("Mediaboard") + " " + QString::number((int)boards.size() + 1);
	bool ok = false;
	QString name = QInputDialog::getText(window, QTStr("NewBoard.Title"), QTStr("NewBoard.Text"),
					     QLineEdit::Normal, suggestion, &ok)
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
		return;
	}

	migrateLegacyKeys(saveData);
	if (primary)
		primary->load(saveData);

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
		if (!tagged && QString::fromUtf8(obs_source_get_name(src)).startsWith(QString::fromUtf8("\U0001F50A "))) {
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
			if (b->boardId.isEmpty())
				b->clear();
			else
				b->destroyBoard();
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
	ui->mediaControls->SetSource(nullptr); /* idle state from the start */
	ui->mediaControls->SetBarVisible(false); /* only the seek bar, for some media */
	ui->mediaControls->SetSliderVisible(false);
	timeLabel = new QLabel(this);
	timeLabel->setContentsMargins(6, 0, 0, 0);
	ui->toolbar->addWidget(timeLabel);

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
	renameMedia->setShortcut({Qt::Key_Return});
#else
	renameMedia->setShortcut({Qt::Key_F2});
#endif

	addAction(renameMedia);

	connect(ui->list->itemDelegate(), &QAbstractItemDelegate::closeEditor, this, &Mediaboard::mediaNameEdited);

	/* Gear button: opens a menu (properties, filters, options) instead of
	 * directly opening the sound properties. */
	ui->actionEdit->setEnabled(true);
	gearMenu = new QMenu(this);
	connect(gearMenu, &QMenu::aboutToShow, this, &Mediaboard::buildGearMenu);
	QToolButton *gearButton = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(ui->actionEdit));
	if (gearButton) {
		gearButton->setMenu(gearMenu);
		gearButton->setPopupMode(QToolButton::InstantPopup);
		gearButton->setStyleSheet("QToolButton::menu-indicator { image: none; width: 0px; }");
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
		bindControls();
	});
	connect(ui->mediaControls, &MediaControls::playRequested, this, [this]() { play(getCurrentMediaObj()); });

	/* Click-select mode: a double click starts the sound. */
	connect(ui->list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
		if (!clickSelectMode || !doubleClickToggle || !item)
			return;
		pendingSeekTimer.stop();
		lastDoubleClickAt = QDateTime::currentMSecsSinceEpoch();
		/* Double click: start the sound, or stop it if it plays. */
		toggle(MediaObj::findByUUID(item->data(Qt::UserRole).toString()));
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
		[this](const QModelIndex &, int start, int) { movedItem = ui->list->item(start); });
	connect(ui->list->model(), &QAbstractItemModel::rowsMoved, this,
		[this]() { QTimer::singleShot(0, this, &Mediaboard::handleDrop); });

	connect(&engineTimer, &QTimer::timeout, this, &Mediaboard::engineTick);
	engineTimer.start(20);
}

Mediaboard::~Mediaboard()
{
	progressTimer.stop();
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
		QString wanted = QString::fromUtf8("\U0001F50A ") + name;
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

bool Mediaboard::remoteCommand(const QString &command, MediaObj *obj)
{
	if (command == "StopAll") {
		stopAll();
		return true;
	}
	if (!obj)
		return false;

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
	else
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
void Mediaboard::exportBoard()
{
	QString suggestion = QDir::home().filePath(boardName + ".mediaboard");
	QString file = QFileDialog::getSaveFileName(this, QTStr("ExportBoard"), suggestion,
						    QTStr("BoardFile") + " (*.mediaboard)");
	if (file.isEmpty())
		return;
	if (!file.endsWith(".mediaboard", Qt::CaseInsensitive))
		file += ".mediaboard";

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

	if (!obs_data_save_json_pretty_safe(root, QT_TO_UTF8(file), "tmp", "bak"))
		QMessageBox::warning(this, QTStr("ExportBoard"), QTStr("Import.Failed"));
}

void Mediaboard::importBoard()
{
	QString file = QFileDialog::getOpenFileName(this, QTStr("ImportBoard"), QDir::homePath(),
						    QTStr("BoardFile") + " (*.mediaboard *.json)");
	if (file.isEmpty())
		return;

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
					QString name = QFileInfo(QT_UTF8(obs_data_get_string(m, "path"))).fileName().toLower();
					if (found.contains(name))
						obs_data_set_string(m, "path", QT_TO_UTF8(found.value(name)));
				}
			}
		}
	}

	QMessageBox box(this);
	box.setWindowTitle(QTStr("ImportBoard"));
	box.setText(QTStr("Import.Question").arg(QT_UTF8(obs_data_get_string(board, "board_name"))));
	QPushButton *asNew = box.addButton(QTStr("Import.AsNew"), QMessageBox::AcceptRole);
	QPushButton *replace = box.addButton(QTStr("Import.Replace"), QMessageBox::DestructiveRole);
	box.addButton(QMessageBox::Cancel);
	box.setDefaultButton(asNew);
	box.exec();

	if (box.clickedButton() == asNew) {
		QString name = QT_UTF8(obs_data_get_string(board, "board_name"));
		if (name.isEmpty())
			name = QFileInfo(file).completeBaseName();
		BPtr<char> uuid = os_generate_uuid();
		Mediaboard *sb = createBoard(QString(uuid.Get()).left(8), name);
		if (!sb) {
			QMessageBox::warning(this, QTStr("ImportBoard"), QTStr("NewBoard.Failed"));
			return;
		}
		sb->loadImported(board, file);
		QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
		if (QDockWidget *dock = qobject_cast<QDockWidget *>(sb->parentWidget())) {
			dock->setFloating(true);
			dock->resize(320, 420);
			dock->move(window->geometry().center() - QPoint(160, 210));
			dock->show();
			dock->raise();
		}
	} else if (box.clickedButton() == replace) {
		obs_data_erase(board, "board_name"); /* keep this board's name */
		QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget());
		bool visible = dock ? dock->isVisible() : true;
		bool floating = dock ? dock->isFloating() : false;

		/* The current main source goes away with the old content. */
		OBSSource old = source.Get();
		clear();
		if (old)
			obs_source_remove(old);

		obs_data_set_bool(board, "dock_visible", visible);
		obs_data_set_bool(board, "dock_floating", floating);
		loadImported(board, file);
	}
}

bool Mediaboard::loadImported(obs_data_t *board, const QString &)
{
	for (const char *key : {"dock_geometry", "dock_area"})
		obs_data_erase(board, key);
	if (!obs_data_has_user_value(board, "dock_visible"))
		obs_data_set_bool(board, "dock_visible", true);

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
	if (boardId.isEmpty())
		return;

	QMessageBox::StandardButton reply = QMessageBox::question(
		this, QTStr("DeleteBoard.Title"), QTStr("DeleteBoard.Text").arg(boardName),
		QMessageBox::Yes | QMessageBox::No);
	if (reply != QMessageBox::Yes)
		return;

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
	if (obs_obj_invalid(source)) {
		QString name = boardId.isEmpty() ? QTStr("Mediaboard")
						 : uniqueSourceName(QTStr("Mediaboard") + " - " + boardName);
		source = obs_source_create("ffmpeg_source", QT_TO_UTF8(name), nullptr, nullptr);
		obs_source_set_hidden(source, true);
	}

	if (!scene) {
		QString name = QString("%1 [%2]").arg(QTStr("Mediaboard"), boardId.isEmpty() ? "main" : boardId);
		scene = obs_scene_create_private(QT_TO_UTF8(name));
	}
	ensureMainItem();
	applyCoverFilter();

	bindControls();

	/* Keep playing (silently) while the mediaboard is excluded from the
	 * current scene, instead of restarting when it comes back. */
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_bool(settings, "restart_on_activate", false);
	obs_source_update(source, settings);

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
			excluded = excludeScenes.count(name) > 0 || (!includeScenes.empty() && !includeScenes.count(name));
		}
	}

	bool wasExcluded = outputExcluded;
	outputExcluded = excluded;

	/* Entering an excluded scene: stop everything (a sound would otherwise
	 * stay frozen and resume when coming back to a normal scene). */
	if (excluded && !wasExcluded) {
		if (!obs_obj_invalid(source))
			obs_source_media_stop(source);
		clearVoices();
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
	if (active && outputChannel >= 0)
		obs_set_output_source(outputChannel, excluded ? nullptr : obs_scene_get_source(active));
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
	if (!active || obs_obj_invalid(source))
		return;

	obs_sceneitem_t *item = findSceneItem(active, source);
	if (!item) {
		item = obs_scene_add(active, source);
		if (item && savedTransform)
			loadItemTransform(item, savedTransform);
	}

	/* A hidden item would also be silent. */
	if (item && !obs_sceneitem_visible(item))
		obs_sceneitem_set_visible(item, true);
}

void Mediaboard::addVoiceItem(obs_source_t *voice)
{
	obs_scene_t *active = activeScene();
	if (!active)
		return;

	obs_sceneitem_t *item = obs_scene_add(active, voice);
	obs_sceneitem_t *mainItem = findSceneItem(active, source);
	if (item && mainItem)
		copyItemTransform(mainItem, item); /* same place as the main cover */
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
	QString name = uniqueSourceName(boardName);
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

	shownRemovedSignal.Disconnect();

	/* Keep the layout made in the visible scene. */
	OBSScene pub = shownScene.Get();
	obs_scene_t *priv = nullptr;
	if (scene)
		priv = obs_scene_duplicate(pub, obs_source_get_name(obs_scene_get_source(scene)),
					   OBS_SCENE_DUP_PRIVATE_REFS);

	if (obs_sceneitem_t *item = findSceneItem(pub, source)) {
		OBSDataAutoRelease t = obs_data_create();
		saveItemTransform(item, t);
		savedTransform = t.Get();
		obs_data_addref(savedTransform);
	}

	shownScene = nullptr;
	if (priv) {
		scene = priv;
		showAllItems(scene);
	}
	ensureMainItem();
	applyCoverFilter();
	applyOutput();

	obs_source_t *ps = obs_scene_get_source(pub);
	if (!obs_source_removed(ps))
		obs_source_remove(ps);
}

bool Mediaboard::isMainActive()
{
	if (obs_obj_invalid(source) || mainUuid.isEmpty())
		return false;

	obs_media_state state = obs_source_media_get_state(source);
	return state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED ||
	       state == OBS_MEDIA_STATE_OPENING || state == OBS_MEDIA_STATE_BUFFERING;
}

void Mediaboard::syncVoiceWithMain(obs_source_t *voice)
{
	if (obs_obj_invalid(source))
		return;

	/* Same filters and audio settings as the main mediaboard source. */
	obs_source_copy_filters(voice, source);
	obs_source_set_volume(voice, obs_source_get_volume(source));
	obs_source_set_muted(voice, obs_source_muted(source));
	obs_source_set_monitoring_type(voice, obs_source_get_monitoring_type(source));
	obs_source_set_audio_mixers(voice, obs_source_get_audio_mixers(source));
	obs_source_set_balance_value(voice, obs_source_get_balance_value(source));
	obs_source_set_sync_offset(voice, obs_source_get_sync_offset(source));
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

	if (!still)
		syncVoiceWithMain(v.source);
	v.uuid = obj->getUUID();
	v.path = obj->getPath();
	setCoverFilter(v.source, v.path);

	/* Plays inside the mediaboard's hidden scene. */
	addVoiceItem(v.source);

	obs_source_t *raw = v.source.Get();
	voices.push_back(std::move(v));
	return raw;
}

void Mediaboard::removeVoice(size_t idx)
{
	if (idx >= voices.size())
		return;

	Voice &v = voices[idx];

	/* Detach the playback bar before the source goes away. */
	OBSSource bound = ui->mediaControls->GetSource();
	if (bound.Get() == v.source.Get())
		ui->mediaControls->SetSource(nullptr);
	removeSourceItems(v.source);
	forgetSource(v.source);

	obs_source_media_stop(v.source);
	voices.erase(voices.begin() + (long)idx);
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
	if (!obs_obj_invalid(source) && isMainActive())
		list.push_back(source.Get());
	for (auto &v : voices)
		list.push_back(v.source.Get());
	return list;
}

QString Mediaboard::uuidForSource(obs_source_t *src)
{
	if (!src)
		return QString();
	if (src == source.Get())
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
	if (src == source.Get())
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
	handoffs.erase(src);
}

int Mediaboard::fadeInFor(obs_source_t *src)
{
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	return obj ? obj->getFadeIn() : 0;
}

int Mediaboard::fadeOutFor(obs_source_t *src)
{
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
	if (src == source.Get())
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
	if (obj && !sceneNow.isEmpty() && obj->getDimPercent() > 0 && !obj->allowedOnScene(sceneNow))
		factor *= obj->getDimPercent() / 100.0;
	if (!isStillSource(src))
		setSourceGain(src, (float)(volume * factor));

	/* Pictures and videos fade visually too. */
	QString path = pathForSource(src);
	if (!path.isEmpty() && !isAudioFile(path))
		setFadeOpacity(src, factor);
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
void Mediaboard::beginStart(obs_source_t *src)
{
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	bool trimmed = obj && obj->getTrimStart() > 0;

	fades.erase(src);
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

	if (src == source.Get())
		obs_source_media_stop(source);
}

void Mediaboard::fadeStopOthers(const QString &keepUuid)
{
	for (obs_source_t *src : activeSources()) {
		if (uuidForSource(src) != keepUuid)
			requestStop(src, false);
	}
}

void Mediaboard::engineTick()
{
	qint64 now = QDateTime::currentMSecsSinceEpoch();
	std::vector<obs_source_t *> toStop;

	/* Hand-offs: the old media continues at the same point, then fades out. */
	for (auto it = handoffs.begin(); it != handoffs.end();) {
		obs_source_t *src = it->first;
		Handoff h = it->second;
		if (!isOwnSource(src)) {
			it = handoffs.erase(it);
			continue;
		}
		if (now - h.at > 1500) {
			it = handoffs.erase(it);
			toStop.push_back(src);
			continue;
		}
		if (obs_source_media_get_state(src) != OBS_MEDIA_STATE_PLAYING || obs_source_media_get_time(src) <= 0) {
			++it;
			continue;
		}
		int64_t target = h.time + (now - h.at);
		if (!h.seeked) {
			obs_source_media_set_time(src, target);
			it->second.seeked = true;
			++it;
			continue;
		}
		/* Heard again only once it plays from the right point. */
		if (std::llabs(obs_source_media_get_time(src) - target) < 250) {
			it = handoffs.erase(it);
			gainFactor[src] = h.gain;
			applyGain(src);
			requestStop(src, false);
			continue;
		}
		++it;
	}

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
		obs_media_state state = obs_source_media_get_state(src);
		if (state != OBS_MEDIA_STATE_PLAYING) {
			/* A seek sent too early can end the file: start it again. */
			if ((state == OBS_MEDIA_STATE_ENDED || state == OBS_MEDIA_STATE_STOPPED) && seekIssued.count(src)) {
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
		int64_t trimStart = obj ? obj->getTrimStart() : 0;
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
		retries.erase(src);
		seekIssued.erase(src);

		it = pendingStarts.erase(it);
		startFade(src, 1.0, fadeInFor(src), false);
	}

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
		int out = obj->getFadeOut();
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

	if (!obs_obj_invalid(source))
		collect(source, mainUuid);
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
		int used = 0;
		for (QAction *a : ui->toolbar->actions()) {
			if (a == playingLabelAction || a == spacerAction || !a->isVisible())
				continue;
			if (a->isSeparator()) {
				used += 8;
				continue;
			}
			if (QWidget *w = ui->toolbar->widgetForAction(a))
				used += std::max(0, w->sizeHint().width());
		}
		int available = ui->toolbar->contentsRect().width() - used - 20;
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
		if (!desired && uuid == mainUuid && !obs_obj_invalid(source))
			desired = source.Get();
	}

	OBSSource bound = ui->mediaControls->GetSource();
	if (bound.Get() != desired)
		ui->mediaControls->SetSource(desired);
}

void Mediaboard::buildGearMenu()
{
	gearMenu->clear();

	/* The selected media */
	MediaObj *cur = getCurrentMediaObj();
	QListWidgetItem *curItem = ui->list->currentItem();
	if (contextGear)
		gearMenu->addAction(ui->actionAdd);
	QAction *props = gearMenu->addAction(QTStr("MediaProps") + "...", this, &Mediaboard::on_actionEdit_triggered);
	props->setEnabled(cur != nullptr);
	QAction *filters = gearMenu->addAction(QTStr("AudioFilters") + "...", this, &Mediaboard::openFilters);
	filters->setEnabled(!obs_obj_invalid(source));
	/* Here the volume is the master: the source fader in the Audio Mixer. */
	if (!obs_obj_invalid(source))
		addPercentWidget(
			gearMenu, QTStr("MasterVolume"), 100,
			[this]() { return (int)std::lround(obs_source_get_volume(source) * 100.0f); },
			[this](int v) {
				obs_source_set_volume(source, v / 100.0f);
				for (auto &voice : voices)
					obs_source_set_volume(voice.source, v / 100.0f);
			});

	/* Playback */
	gearMenu->addSeparator();
	/* Play mode: several media at once, or one at a time. */
	QActionGroup *modes = new QActionGroup(gearMenu);
	QAction *overlap = gearMenu->addAction(QTStr("AllowOverlap"));
	QAction *single = gearMenu->addAction(QTStr("PlayModeSingle"));
	for (QAction *a : {overlap, single}) {
		a->setCheckable(true);
		modes->addAction(a);
	}
	(allowOverlap ? overlap : single)->setChecked(true);
	connect(overlap, &QAction::triggered, this, [this]() { allowOverlap = true; });
	connect(single, &QAction::triggered, this, [this]() { allowOverlap = false; });

	QAction *clickSelect = gearMenu->addAction(QTStr("ClickSelectMode"));
	clickSelect->setCheckable(true);
	clickSelect->setChecked(clickSelectMode);
	connect(clickSelect, &QAction::toggled, this, [this](bool checked) { clickSelectMode = checked; });

	QAction *dblClick = gearMenu->addAction(QTStr("DoubleClickToggle"));
	dblClick->setCheckable(true);
	dblClick->setChecked(doubleClickToggle);
	dblClick->setEnabled(clickSelectMode); /* with a plain click = play, a double click would play + stop */
	connect(dblClick, &QAction::toggled, this, [this](bool checked) { doubleClickToggle = checked; });

	/* Processing and output */
	gearMenu->addSeparator();
	QAction *trim = gearMenu->addAction(QTStr("Trim") + "...", this, [this]() { openTrimDialog(getCurrentMediaObj()); });
	trim->setEnabled(cur != nullptr && !isImageFile(cur->getPath()));
	/* Fades: the selected media, the selected group, or (nothing selected)
	 * every media that has no fade yet. */
	QMenu *fadeMenu = gearMenu->addMenu(QTStr("Fades"));
	if (cur) {
		addMediaFadeWidget(fadeMenu, cur);
	} else if (curItem && isGroupItem(curItem)) {
		QStringList targets = groupUuids(curItem);
		QAction *title = fadeMenu->addAction(QTStr("FadesForGroup").arg(curItem->text()));
		title->setEnabled(false);
		MediaObj *first = targets.isEmpty() ? nullptr : MediaObj::findByUUID(targets.first());
		addFadeWidget(fadeMenu, targets, first ? first->getFadeIn() : 0, first ? first->getFadeOut() : 0);
	} else {
		/* Nothing selected: the default fades of the board. They go to the
		 * media without fade, and to those that still follow the default;
		 * the others keep their own fades. */
		QStringList targets;
		for (const QString &u : allMediaUuids()) {
			MediaObj *o = MediaObj::findByUUID(u);
			if (o && ((o->getFadeIn() == 0 && o->getFadeOut() == 0) ||
				  (o->getFadeIn() == fadeInMs && o->getFadeOut() == fadeOutMs)))
				targets << u;
		}
		QAction *title = fadeMenu->addAction(QTStr("FadesDefault"));
		title->setEnabled(false);
		addFadeWidget(fadeMenu, targets, fadeInMs, fadeOutMs, [this](bool in, int v) { (in ? fadeInMs : fadeOutMs) = v; });
	}
	int withFade = 0;
	for (const QString &u : allMediaUuids())
		if (MediaObj *o = MediaObj::findByUUID(u))
			withFade += (o->getFadeIn() > 0 || o->getFadeOut() > 0);
	QAction *info = fadeMenu->addAction(QTStr("FadesCount").arg(withFade));
	info->setEnabled(false);
	fadeMenu->addSeparator();
	fadeMenu->addAction(QTStr("ResetAllFades"), this, [this]() {
		if (QMessageBox::question(this, QTStr("ResetAllFades"), QTStr("ConfirmResetFades")) != QMessageBox::Yes)
			return;
		for (const QString &u : allMediaUuids())
			if (MediaObj *o = MediaObj::findByUUID(u))
				o->setFades(0, 0);
		fadeInMs = fadeOutMs = 0;
	});

	QMenu *exclude = gearMenu->addMenu(QTStr("ExcludeScenes"));
	addSceneChecklist(
		exclude, [this](const std::string &n) { return excludeScenes.count(n) > 0; },
		[this](const std::string &n, bool on) {
			if (on)
				excludeScenes.insert(n);
			else
				excludeScenes.erase(n);
			applyOutput();
		});
	QMenu *include = gearMenu->addMenu(QTStr("IncludeScenes"));
	addSceneChecklist(
		include, [this](const std::string &n) { return includeScenes.count(n) > 0; },
		[this](const std::string &n, bool on) {
			if (on)
				includeScenes.insert(n);
			else
				includeScenes.erase(n);
			applyOutput();
		});


	/* Display */
	gearMenu->addSeparator();

	QAction *covers = gearMenu->addAction(QTStr("HideCovers"));
	covers->setCheckable(true);
	covers->setChecked(hideCovers);
	connect(covers, &QAction::toggled, this, [this](bool checked) {
		hideCovers = checked;
		applyCoverFilter();
	});
	QAction *showScene = gearMenu->addAction(QTStr("ShowHiddenScene"));
	showScene->setCheckable(true);
	showScene->setChecked(shownScene.Get() != nullptr);
	showScene->setEnabled(scene.Get() != nullptr);
	connect(showScene, &QAction::toggled, this, [this](bool checked) { setSceneShown(checked); });

	QMenu *viewMenu = gearMenu->addMenu(MainStr("Basic.Main.ListMode"));
	QAction *listMode = viewMenu->addAction(MainStr("List"), this, [this]() { ui->list->SetGridMode(false); });
	QAction *gridMode = viewMenu->addAction(MainStr("Grid"), this, [this]() { ui->list->SetGridMode(true); });
	listMode->setCheckable(true);
	gridMode->setCheckable(true);
	(ui->list->GetGridMode() ? gridMode : listMode)->setChecked(true);

	/* Groups and media boards */
	gearMenu->addSeparator();
	gearMenu->addAction(QTStr("NewGroup") + "...", this, &Mediaboard::newGroupInteractive);
	gearMenu->addAction(QTStr("RenameBoard") + "...", this, &Mediaboard::renameBoard);
	gearMenu->addAction(QTStr("AddBoard") + "...", this, []() { addBoardInteractive(); });
	gearMenu->addAction(QTStr("ExportBoard") + "...", this, &Mediaboard::exportBoard);
	gearMenu->addAction(QTStr("ImportBoard") + "...", this, &Mediaboard::importBoard);
	if (!boardId.isEmpty())
		gearMenu->addAction(QTStr("DeleteBoard") + "...", this, &Mediaboard::deleteBoard);

	gearMenu->addSeparator();
	gearMenu->addAction(QTStr("StopAll"), this, &Mediaboard::stopAll);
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
		connect(checkBox, &QCheckBox::toggled, this, [setChecked, name](bool checked) { setChecked(name, checked); });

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
		for (bool include : {false, true}) {
			OBSDataArrayAutoRelease list = obs_data_array_create();
			for (const QString &n : include ? obj->getIncludeScenes() : obj->getExcludeScenes()) {
				OBSDataAutoRelease d = obs_data_create();
				obs_data_set_string(d, "name", QT_TO_UTF8(n));
				obs_data_array_push_back(list, d);
			}
			obs_data_set_array(settings, include ? "include_scenes" : "exclude_scenes", list);
		}

		obs_data_array_push_back(array, settings);
	};

	return array.Get();
}

void Mediaboard::loadMedia(OBSDataArray array)
{
	loadingMedia = true;
	auto done = qScopeGuard([this]() { loadingMedia = false; });
	for (size_t i = 0; i < obs_data_array_count(array); i++) {
		OBSDataAutoRelease settings = obs_data_array_item(array, i);

		obs_data_set_default_string(settings, "name", obs_module_text("Sound"));
		obs_data_set_default_double(settings, "volume", 1.0);

		QString name = obs_data_get_string(settings, "name");
		QString path = obs_data_get_string(settings, "path");
		bool loop = obs_data_get_bool(settings, "loop");
		float volume = (float)obs_data_get_double(settings, "volume");

		OBSDataArrayAutoRelease hotkeyArray = obs_data_get_array(settings, "sound_hotkey");

		MediaObj *obj = add(name, path);
		obs_hotkey_load(obj->getHotkey(), hotkeyArray);
		OBSDataArrayAutoRelease pauseArray = obs_data_get_array(settings, "sound_pause_hotkey");
		obs_hotkey_load(obj->getPauseHotkey(), pauseArray);
		OBSDataArrayAutoRelease stopArray = obs_data_get_array(settings, "sound_stop_hotkey");
		obs_hotkey_load(obj->getStopHotkey(), stopArray);
		obj->setTrim(obs_data_get_int(settings, "trim_start"), obs_data_get_int(settings, "trim_end"));
		/* Older versions had one fade setting for the whole board. */
		obj->setFades(obs_data_has_user_value(settings, "fade_in_ms") ? (int)obs_data_get_int(settings, "fade_in_ms")
									      : fadeInMs,
			      obs_data_has_user_value(settings, "fade_out_ms")
				      ? (int)obs_data_get_int(settings, "fade_out_ms")
				      : fadeOutMs);
		obj->setDimPercent((int)obs_data_get_int(settings, "dim_percent"));
		obj->setAutoPlay(obs_data_get_bool(settings, "auto_play"));
		for (bool include : {false, true}) {
			OBSDataArrayAutoRelease list =
				obs_data_get_array(settings, include ? "include_scenes" : "exclude_scenes");
			QStringList &target = include ? obj->getIncludeScenes() : obj->getExcludeScenes();
			for (size_t j = 0; j < obs_data_array_count(list); j++) {
				OBSDataAutoRelease d = obs_data_array_item(list, j);
				target.append(QT_UTF8(obs_data_get_string(d, "name")));
			}
		}
		obj->setLoopEnabled(loop);
		obj->setVolume(volume);
		updateItemTooltip(obj);
	}
}

void Mediaboard::save(OBSData saveData)
{
	QMainWindow *window = (QMainWindow *)obs_frontend_get_main_window();
	QDockWidget *dock = static_cast<QDockWidget *>(parent());

	OBSDataArray array = saveMedia();
	obs_data_set_array(saveData, "mediaboard_array", array);

	if (!obs_obj_invalid(source)) {
		OBSDataAutoRelease sourceData = obs_save_source(source);
		obs_data_set_obj(saveData, "mediaboard_source", sourceData);
	}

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
	obs_data_set_int(saveData, "fade_in_ms", fadeInMs);
	obs_data_set_int(saveData, "fade_out_ms", fadeOutMs);
	obs_data_set_bool(saveData, "click_select_mode", clickSelectMode);
	obs_data_set_bool(saveData, "double_click_toggle", doubleClickToggle);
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
		obs_data_array_push_back(groups, g);
	}
	obs_data_set_array(saveData, "groups", groups);

	/* Where the cover art sits in the hidden scene. */
	obs_sceneitem_t *item = findSceneItem(activeScene(), source);
	if (item) {
		OBSDataAutoRelease t = obs_data_create();
		saveItemTransform(item, t);
		obs_data_set_obj(saveData, "scene_item_transform", t);
	} else if (savedTransform) {
		obs_data_set_obj(saveData, "scene_item_transform", savedTransform);
	}
}

void Mediaboard::loadSource(OBSData saveData)
{
	OBSDataAutoRelease sourceData = obs_data_get_obj(saveData, "mediaboard_source");

	if (sourceData) {
		obs_data_set_obj(sourceData, "settings", nullptr);
		source = obs_load_source(sourceData);
		obs_source_set_hidden(source, true);

		if (obs_obj_invalid(source))
			return;
	}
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
			sounds[i]->setData(MediaRenameDelegate::MemberRole, QT_UTF8(obs_data_get_string(settings, "group")));
		}

		/* Each group comes after a number of media without group (older
		 * versions: after all of them). */
		std::vector<std::pair<QListWidgetItem *, int>> headers;
		OBSDataArrayAutoRelease groups = obs_data_get_array(saveData, "groups");
		for (size_t g = 0; g < obs_data_array_count(groups); g++) {
			OBSDataAutoRelease gd = obs_data_array_item(groups, g);
			QListWidgetItem *header = addGroup(QT_UTF8(obs_data_get_string(gd, "name")),
							   obs_data_get_bool(gd, "collapsed"));
			int pos = obs_data_has_user_value(gd, "ungrouped_before") ? (int)obs_data_get_int(gd, "ungrouped_before")
										  : INT_MAX;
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
	clickSelectMode = obs_data_get_bool(saveData, "click_select_mode");
	obs_data_set_default_bool(saveData, "double_click_toggle", true);
	doubleClickToggle = obs_data_get_bool(saveData, "double_click_toggle");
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
	clearVoices();

	/* Leave the output channel. */
	if (outputChannel >= 0) {
		obs_source_t *current = obs_get_output_source(outputChannel);
		obs_scene_t *active = activeScene();
		if (current && active && current == obs_scene_get_source(active))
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
	source = nullptr;

	prevPath = "";
	mainUuid.clear();
	excludeScenes.clear();
	includeScenes.clear();
	allowOverlap = true;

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
	if (!obj || obs_obj_invalid(source))
		return;

	/* Mediaboard disabled on this scene. */
	if (outputExcluded)
		return;

	/* Not allowed on the current scene (media scene rules). */
	if (!allowedHere(obj) && obj->getDimPercent() == 0)
		return;

	QString path = obj->getPath();
	QString uuid = obj->getUUID();
	QListWidgetItem *item = findItem(obj);

	/* "One media at a time": the others stop (with their fade out). */
	if (!allowOverlap)
		fadeStopOthers(uuid);

	/* Pictures: shown on their own source until stopped. */
	if (isImageFile(path)) {
		for (auto &v : voices) {
			if (v.uuid == uuid) {
				ui->list->setCurrentItem(item);
				return;
			}
		}
		if (obs_source_t *voice = playOnVoice(obj))
			beginStart(voice);
		ui->list->setCurrentItem(item);
		updateProgress();
		return;
	}

	/* Already playing on an extra voice: restart it. */
	for (auto &v : voices) {
		if (v.uuid == uuid) {
			obs_source_media_restart(v.source);
			beginStart(v.source);
			ui->list->setCurrentItem(item);
			return;
		}
	}

	/* One media at a time: the new media takes the main source, the one the
	 * Audio Mixer shows; the old one ends its fade out on an extra voice. */
	if (!allowOverlap && isMainActive() && mainUuid != uuid)
		handOffMain();

	/* Main source busy with another sound (or fading out): play on top. */
	if (isMainActive() && mainUuid != uuid) {
		if (obs_source_t *voice = playOnVoice(obj))
			beginStart(voice);
		ui->list->setCurrentItem(item);
		updateProgress();
		return;
	}

	mainUuid = uuid;

	if (prevPath == path) {
		obs_source_media_restart(source);
		beginStart(source);
		ui->list->setCurrentItem(item);
		bindControls();
		return;
	}

	prevPath = path;
	unseekable.erase(source.Get());
	setCoverFilter(source, path);

	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_bool(settings, "looping", obj->loopEnabled());
	obs_data_set_string(settings, "local_file", QT_TO_UTF8(path));
	obs_data_set_bool(settings, "is_local_file", true);
	obs_data_set_bool(settings, "restart_on_activate", false);
	obs_source_update(source, settings);
	beginStart(source);

	ui->list->setCurrentItem(item);
	bindControls();
}

void Mediaboard::itemRenamed(MediaObj *obj)
{
	QListWidgetItem *item = findItem(obj);

	if (item)
		item->setText(obj->getName());
	updateItemTooltip(obj);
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

	connect(obj, &MediaObj::hotkeyPressed, this, &Mediaboard::toggle);
	connect(obj, &MediaObj::pauseHotkeyPressed, this, &Mediaboard::togglePause);
	connect(obj, &MediaObj::stopHotkeyPressed, this, &Mediaboard::stopSound);
	connect(obj, &MediaObj::renamed, this, &Mediaboard::itemRenamed);

	updateItemTooltip(obj);
	updateActions();

	return obj;
}

void Mediaboard::on_actionAdd_triggered()
{
	MediaEdit edit(this);

	auto added = [&, this]() {
		QString name = edit.getName();
		QString path = edit.getPath();
		bool loop = edit.loopChecked();

		MediaObj *obj = add(name, path);
		obj->setLoopEnabled(loop);
		updateItemTooltip(obj);
	};

	connect(&edit, &QDialog::accepted, this, added);

	edit.setName(getDefaultString());
	edit.exec();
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
	if (QListWidgetItem *current = ui->list->currentItem()) {
		if (isGroupItem(current)) {
			QPoint pos = ui->list->viewport()->mapFromGlobal(QCursor::pos());
			if (ui->list->itemAt(pos) == current)
				toggleGroup(current);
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
		QRect rect = ui->list->visualItemRect(item);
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
	if (uuid == mainUuid && !obs_obj_invalid(source))
		return source;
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

	if (!obs_obj_invalid(source))
		setCoverFilter(source, prevPath);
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

	if (uuid == mainUuid && !obs_obj_invalid(source)) {
		obs_media_state state = obs_source_media_get_state(source);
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

	if (uuid == mainUuid && !obs_obj_invalid(source))
		applyGain(source);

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
	item->setToolTip(tip);
	item->setData(MediaRenameDelegate::LoopRole, obj->loopEnabled());
	item->setData(MediaRenameDelegate::StillRole, isImageFile(obj->getPath()));
}

void Mediaboard::addPercentWidget(QMenu *menu, const QString &labelText, int max, std::function<int()> get,
				  std::function<void(int)> set)
{
	QWidget *w = new QWidget(menu);
	QHBoxLayout *layout = new QHBoxLayout(w);
	layout->setContentsMargins(12, 3, 12, 3);
	layout->setSpacing(6);

	QLabel *label = new QLabel(labelText, w);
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

bool Mediaboard::hitRowControl(const QPoint &pos, int *row, int *part)
{
	QListWidgetItem *item = ui->list->itemAt(pos);
	if (!item)
		return false;

	QRect visible = ui->list->visualItemRect(item);
	bool grid = ui->list->GetGridMode();
	if (!grid)
		visible.setRight(std::min(visible.right(), ui->list->viewport()->width() - 1));

	/* Group header: the arrow. */
	if (isGroupItem(item)) {
		if (!MediaRenameDelegate::arrowRect(visible).contains(pos))
			return false;
		*row = ui->list->row(item);
		*part = MediaRenameDelegate::PartArrow;
		return true;
	}

	if (grid && visible.width() <= 62)
		return false;

	bool active = item->data(MediaRenameDelegate::ProgressRole).isValid();
	bool still = item->data(MediaRenameDelegate::StillRole).toBool();
	bool loopOn = item->data(MediaRenameDelegate::LoopRole).toBool();

	QString timer;
	if (active && !grid && !still)
		timer = MediaRenameDelegate::timerString(item->data(MediaRenameDelegate::RemainingRole).toLongLong());
	auto c = MediaRenameDelegate::layoutControls(visible, grid, ui->list->font(), timer);

	int p = MediaRenameDelegate::PartNone;
	if (active) {
		if (still)
			p = c.icon.contains(pos) ? MediaRenameDelegate::PartStop : MediaRenameDelegate::PartNone;
		else
			p = c.icon.contains(pos)   ? MediaRenameDelegate::PartIcon
			    : c.stop.contains(pos) ? MediaRenameDelegate::PartStop
			    : c.loop.contains(pos) ? MediaRenameDelegate::PartLoop
						   : MediaRenameDelegate::PartNone;
	} else if (!grid && c.stop.contains(pos)) {
		p = MediaRenameDelegate::PartPlay;
	} else if (!still && (!grid || loopOn) && c.loop.contains(pos)) {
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
	QListWidgetItem *item = ui->list->itemAt(pressPos);
	if (!item)
		return;

	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj)
		return;

	hideVolumeOverlay();

	QWidget *viewport = ui->list->viewport();
	QRect rect = ui->list->visualItemRect(item);
	rect.setLeft(rect.left() + MediaRenameDelegate::indentFor(ui->list->indexFromItem(item), ui->list->GetGridMode()));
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
	volumeOverlay->onInteract = [this]() { overlayHideTimer.start(); };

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
		ui->list->setRowHidden(i, !isGroupItem(item) &&
						  collapsed.contains(item->data(MediaRenameDelegate::MemberRole).toString()));
	}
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
				if (!isGroupItem(m) && m->data(MediaRenameDelegate::MemberRole).toString() == it->text())
					order << m;
		} else if (!names.contains(it->data(MediaRenameDelegate::MemberRole).toString())) {
			it->setData(MediaRenameDelegate::MemberRole, QString());
			order << it;
		}
	}
	if (order != items) {
		QListWidgetItem *cur = ui->list->currentItem();
		QSignalBlocker block(ui->list);
		while (ui->list->count())
			ui->list->takeItem(0);
		for (QListWidgetItem *it : order)
			ui->list->addItem(it);
		if (cur)
			ui->list->setCurrentItem(cur);
	}
	applyGroupVisibility();
}

/* After a drag: a media dropped under an open group header, or between two
 * media of a group, joins it; anywhere else it has no group. A header
 * takes its media along. */
void Mediaboard::handleDrop()
{
	QListWidgetItem *it = movedItem;
	movedItem = nullptr;
	int r = it ? ui->list->row(it) : -1;
	if (r >= 0 && !isGroupItem(it)) {
		auto neighbor = [&](int step) -> QListWidgetItem * {
			for (int i = r + step; i >= 0 && i < ui->list->count(); i += step)
				if (!ui->list->isRowHidden(i))
					return ui->list->item(i);
			return nullptr;
		};
		QListWidgetItem *above = neighbor(-1), *below = neighbor(1);
		QString g;
		if (above && isGroupItem(above)) {
			if (!above->data(MediaRenameDelegate::CollapsedRole).toBool())
				g = above->text();
		} else if (above && below && !isGroupItem(below)) {
			QString ga = above->data(MediaRenameDelegate::MemberRole).toString();
			if (ga == below->data(MediaRenameDelegate::MemberRole).toString())
				g = ga;
		}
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
		int row = ui->list->row(header) + 1 + (int)members.size() - (members.contains(item->data(Qt::UserRole).toString()) ? 1 : 0);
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

void Mediaboard::addMoveToGroupMenu(QMenu *menu, QListWidgetItem *item)
{
	std::vector<QListWidgetItem *> headers;
	for (int i = 0; i < ui->list->count(); i++) {
		if (isGroupItem(ui->list->item(i)))
			headers.push_back(ui->list->item(i));
	}
	if (headers.empty())
		return;

	QMenu *sub = menu->addMenu(QTStr("MoveToGroup"));
	QListWidgetItem *current = groupOf(item);

	QAction *none = sub->addAction(QTStr("NoGroup"), this, [this, item]() { moveToGroup(item, nullptr); });
	none->setCheckable(true);
	none->setChecked(current == nullptr);
	sub->addSeparator();
	for (QListWidgetItem *h : headers) {
		QAction *a = sub->addAction(h->text(), this, [this, item, h]() { moveToGroup(item, h); });
		a->setCheckable(true);
		a->setChecked(current == h);
	}
}

void Mediaboard::addFadeWidget(QMenu *menu, const QStringList &uuids, int in, int out,
				std::function<void(bool, int)> onChange)
{
	QWidget *w = new QWidget(menu);
	QGridLayout *grid = new QGridLayout(w);
	grid->setContentsMargins(12, 3, 12, 3);
	grid->setHorizontalSpacing(6);
	grid->setVerticalSpacing(4);

	auto addRow = [&](int row, const QString &label, bool fadeIn) {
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
		spin->installEventFilter(this);
		spin->setProperty("sbVolumeSpin", true); /* Return applies and closes */

		int value = fadeIn ? in : out;
		slider->setValue(value);
		spin->setValue(value);

		auto apply = [uuids, fadeIn, onChange](int v) {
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
		connect(slider, &QSlider::valueChanged, spin, [spin](int v) {
			QSignalBlocker b(spin);
			spin->setValue(v);
		});
		connect(spin, &QSpinBox::valueChanged, slider, [slider](int v) {
			QSignalBlocker b(slider);
			slider->setValue(v);
		});
		connect(slider, &QSlider::valueChanged, this, apply);
		connect(spin, &QSpinBox::valueChanged, this, apply);

		grid->addWidget(new QLabel(label, w), row, 0);
		grid->addWidget(slider, row, 1);
		grid->addWidget(spin, row, 2);
	};
	addRow(0, QTStr("FadeIn"), true);
	addRow(1, QTStr("FadeOut"), false);
	grid->setColumnStretch(1, 1);

	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(w);
	menu->addAction(action);
}

void Mediaboard::addMediaFadeWidget(QMenu *menu, MediaObj *obj)
{
	addFadeWidget(menu, {obj->getUUID()}, obj->getFadeIn(), obj->getFadeOut());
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
		sync(startSlider->value(), std::max<int64_t>((int64_t)std::lround(v * 1000), startSlider->value() + 100));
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
		case QEvent::MouseButtonPress:
		case QEvent::MouseButtonDblClick: {
			QMouseEvent *e = static_cast<QMouseEvent *>(event);
			if (volumeOverlay)
				hideVolumeOverlay();

			/* Empty space: nothing selected (gear menu then targets all). */
			if (e->button() == Qt::LeftButton && !ui->list->itemAt(e->position().toPoint())) {
				ui->list->setCurrentItem(nullptr);
				ui->list->clearSelection();
				bindControls();
				return true;
			}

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
				if (ui->list->itemAt(pressPos))
					longPressTimer.start();
			}
			break;
		}
		case QEvent::MouseMove: {
			QMouseEvent *e = static_cast<QMouseEvent *>(event);
			int row = -1, part = 0;
			hitRowControl(e->position().toPoint(), &row, &part);
			if (row != hoverRow || part != hoverPart) {
				hoverRow = row;
				hoverPart = part;
				ui->list->viewport()->update();
			}
			if (swallowRelease)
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
	ui->actionEdit->setEnabled(enable);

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
	if (isGroupItem(ui->list->currentItem())) {
		removeGroup(ui->list->currentItem());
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
	MediaObj *obj = getCurrentMediaObj();

	if (!obj)
		return;

	QString name = getDefaultString(obj->getName());
	QString path = obj->getPath();
	bool loop = obj->loopEnabled();
	MediaObj *newObj = add(name, path);
	newObj->setLoopEnabled(loop);
}

void Mediaboard::on_list_customContextMenuRequested(const QPoint &pos)
{
	QListWidgetItem *item = ui->list->itemAt(pos);

	/* Empty space: deselect, and show the same menu as the gear. */
	if (!item) {
		ui->list->setCurrentItem(nullptr);
		ui->list->clearSelection();
		bindControls();
		contextGear = true;
		gearMenu->exec(QCursor::pos());
		contextGear = false;
		return;
	}

	QMenu popup(this);

	popup.addAction(ui->actionAdd);
	popup.addAction(MainStr("Basic.Filters"), this, [this]() { obs_frontend_open_source_filters(source); });
	popup.addSeparator();

	if (item && isGroupItem(item)) {
		popup.addAction(QTStr("RenameGroup") + "...", this, [this, item]() { renameGroupInteractive(item); });
		popup.addAction(QTStr("DeleteGroup"), this, [this, item]() { removeGroup(item); });
		popup.addAction(QTStr("DeleteGroupAndMedia") + "...", this, [this, item]() { removeGroupWithMedia(item); });
		popup.addSeparator();
		QStringList members = groupUuids(item);
		MediaObj *first = members.isEmpty() ? nullptr : MediaObj::findByUUID(members.first());
		QMenu *fades = popup.addMenu(QTStr("Fades"));
		fades->setEnabled(first != nullptr);
		if (first)
			addFadeWidget(fades, members, first->getFadeIn(), first->getFadeOut());
		addMediaSceneMenus(&popup, members);
		popup.addSeparator();
		popup.addAction(QTStr("NewGroup") + "...", this, &Mediaboard::newGroupInteractive);
		popup.exec(QCursor::pos());
		return;
	}

	if (item) {
		MediaObj *itemObj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
		if (itemObj) {
			addVolumeWidget(&popup, itemObj);
			addMediaFadeWidget(&popup, itemObj);
			popup.addSeparator();
			QAction *trim = popup.addAction(QTStr("Trim") + "...", this,
							[this, itemObj]() { openTrimDialog(itemObj); });
			trim->setEnabled(!isImageFile(itemObj->getPath()));
			addMoveToGroupMenu(&popup, item);

			addMediaSceneMenus(&popup, {itemObj->getUUID()});
			popup.addSeparator();
		}
		popup.addAction(renameMedia);
		popup.addAction(ui->actionEdit);
		popup.addAction(ui->actionRemove);
		popup.addAction(ui->actionDuplicate);
	}

	popup.addSeparator();
	popup.addAction(QTStr("NewGroup") + "...", this, &Mediaboard::newGroupInteractive);

	QMenu subMenu(MainStr("Basic.Main.ListMode"));
	QAction *listAction = subMenu.addAction(MainStr("List"), this, [this]() { ui->list->SetGridMode(false); });
	listAction->setCheckable(true);
	QAction *gridAction = subMenu.addAction(MainStr("Grid"), this, [this]() { ui->list->SetGridMode(true); });
	gridAction->setCheckable(true);

	bool grid = ui->list->GetGridMode();

	if (grid)
		gridAction->setChecked(true);
	else
		listAction->setChecked(true);

	popup.addMenu(&subMenu);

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
	QStringList supportedExt;
	supportedExt << "mp3" << "aac" << "ogg" << "opus" << "wav" << "flac" << "m4a"
		     << "mp4" << "mov" << "mkv" << "webm" << "avi" << "gif" << "png" << "jpg" << "jpeg" << "bmp"
		     << "webp" << "tga";

	foreach(const QUrl &url, event->mimeData()->urls())
	{
		QString path = url.toLocalFile();
		QFileInfo fi(path);
		QString name = fi.fileName();
		QString ext = fi.suffix();

		if (!supportedExt.contains(ext.toLower()))
			continue;

		add(name, path);
	}
}

void Mediaboard::editMediaName()
{
	removeAction(renameMedia);
	QListWidgetItem *item = ui->list->currentItem();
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

MediaRenameDelegate::Controls MediaRenameDelegate::layoutControls(const QRect &visible, bool grid, const QFont &font,
								  const QString &timerText)
{
	Controls c;
	QRect r = visible.adjusted(1, 1, -1, -1);

	if (grid) {
		int h = std::clamp(r.height() / 4, 12, 16);
		c.icon = QRect(r.left() + 3, r.center().y() - h / 2, h, h);
		c.stop = QRect(c.icon.right() + 1, c.icon.top(), h, h);
		c.loop = QRect(c.stop.right() + 1, c.icon.top(), h, h);
		return c;
	}

	int h = std::clamp(r.height() - 8, 10, 15);
	QFontMetrics fm(font);
	int tw = timerText.isEmpty() ? 2 : fm.horizontalAdvance(timerText) + 6;
	c.timer = QRect(r.right() - 3 - tw, r.top(), tw, r.height());
	c.icon = QRect(c.timer.left() - h - 1, r.center().y() - h / 2 + 1, h, h);
	c.stop = QRect(c.icon.left() - h - 1, c.icon.top(), h, h);
	c.loop = QRect(c.stop.left() - h - 1, c.icon.top(), h, h);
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

void MediaRenameDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
				const QModelIndex &index) const
{
	SceneTree *tree = qobject_cast<SceneTree *>(parent());
	bool grid = tree && tree->GetGridMode();

	/* In list mode a long name can make the item wider than the dock:
	 * work with the visible part only. */
	QRect visible = option.rect;
	if (tree && !grid) {
		int right = tree->viewport()->width() - 1;
		if (visible.right() > right)
			visible.setRight(right);
	}

	QPoint mouse;
	bool mouseIn = false;
	if (tree) {
		mouse = tree->viewport()->mapFromGlobal(QCursor::pos());
		mouseIn = (option.state & QStyle::State_MouseOver) && tree->viewport()->rect().contains(mouse);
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

		int count = 0;
		const QAbstractItemModel *model = index.model();
		QString name = index.data(Qt::DisplayRole).toString();
		for (int row = 0; row < model->rowCount(); row++) {
			QModelIndex i = model->index(row, 0);
			if (!i.data(GroupRole).toBool() && i.data(MemberRole).toString() == name)
				count++;
		}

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
		QRectF g = QRectF(ar).adjusted(ar.width() * 0.3, ar.height() * 0.3, -ar.width() * 0.3, -ar.height() * 0.3);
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
		QString text = QString("%1  (%2)").arg(index.data(Qt::DisplayRole).toString()).arg(count);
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

	QString timerText;
	if (active && !grid && !still)
		timerText = timerString(index.data(RemainingRole).toLongLong());

	Controls controls = layoutControls(visible, grid, option.font, timerText);

	/* Loop button on an idle row: when the loop is on, or on hover. */
	bool showLoop = !still && (active || loopOn || (mouseIn && !grid));
	if (grid && !active)
		showLoop = !still && loopOn;

	if (grid) {
		QStyledItemDelegate::paint(painter, option, index);
	} else {
		/* Shorten long names ("...") to the visible width, keeping room
		 * for the buttons and the remaining time while the media plays. */
		QStyleOptionViewItem opt(option);
		initStyleOption(&opt, index);
		opt.rect = visible.adjusted(indent, 0, 0, 0);
		QFontMetrics fm(opt.font);
		int left = active ? (still ? controls.stop.left() : controls.loop.left())
				  : (showLoop || (mouseIn && !grid) ? controls.loop.left() : visible.right() - 8);
		int reserved = visible.right() - left + 10 + indent;
		opt.text = fm.elidedText(opt.text, Qt::ElideRight, std::max(0, visible.width() - reserved));
		const QWidget *widget = option.widget;
		QStyle *style = widget ? widget->style() : QApplication::style();
		style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);
	}

	bool selected = option.state & QStyle::State_Selected;
	QColor fg = option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
	QColor hoverBg = fg;
	hoverBg.setAlpha(50);
	bool buttonsFit = !grid || visible.width() > 62;

	if (!active) {
		if (showLoop && buttonsFit)
			drawGlyph(painter, controls.loop, Glyph::Loop, fg, mouseIn && controls.loop.contains(mouse), hoverBg,
				  loopOn);
		/* Hover: a greyed play button next to the loop. */
		if (mouseIn && !grid) {
			QColor dim = fg;
			dim.setAlpha(140);
			drawGlyph(painter, controls.stop, Glyph::Play, dim, controls.stop.contains(mouse), hoverBg);
		}
		return;
	}

	double progress = std::clamp(progressData.toDouble(), 0.0, 1.0);

	painter->save();

	QColor accent = option.palette.color(QPalette::Highlight);
	if (selected)
		accent = option.palette.color(QPalette::HighlightedText); // visible over the selection color
	if (paused)
		accent = option.palette.color(QPalette::Mid);

	/* The playhead area: the row, without the group indent. */
	QRect r = visible.adjusted(1 + indent, 1, -1, -1);

	/* Fill the item according to the elapsed time. */
	QColor fill = accent;
	fill.setAlpha(selected ? 45 : (grid ? 90 : 60));
	QRect filled = r;
	filled.setWidth((int)(r.width() * progress));
	painter->fillRect(filled, fill);

	/* Thin progress bar at the bottom. */
	QRect bar(r.left(), r.bottom() - 2, (int)(r.width() * progress), 3);
	painter->fillRect(bar, accent);

	/* Always the action the button does: pause while playing, play
	 * while paused, stop, and loop. */
	if (buttonsFit) {
		if (!still) {
			drawGlyph(painter, controls.icon, paused ? Glyph::Play : Glyph::Pause, fg,
				  mouseIn && controls.icon.contains(mouse), hoverBg);
			drawGlyph(painter, controls.loop, Glyph::Loop, fg, mouseIn && controls.loop.contains(mouse),
				  hoverBg, loopOn);
		}
		drawGlyph(painter, still ? controls.icon : controls.stop, Glyph::Stop, fg,
			  mouseIn && (still ? controls.icon : controls.stop).contains(mouse), hoverBg);
	}

	/* Remaining time (list mode). */
	if (!grid && !still) {
		painter->setFont(option.font);
		painter->setPen(fg);
		painter->drawText(controls.timer, Qt::AlignRight | Qt::AlignVCenter, timerText);
	}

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
	for (Mediaboard *b : boards) {
		if (b->boardName.compare(key, Qt::CaseInsensitive) == 0 || (!b->boardId.isEmpty() && b->boardId == key))
			return b;
	}
	return nullptr;
}

void wsGetMediaboards(obs_data_t *, obs_data_t *response, void *)
{
	runOnUiThread([response]() {
		OBSDataArrayAutoRelease list = obs_data_array_create();
		for (Mediaboard *b : boards) {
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
		blog(LOG_INFO, "[Media board] obs-websocket not available: no remote control");
		return;
	}
	obs_websocket_vendor_register_request(vendor, "GetMediaBoards", wsGetMediaboards, nullptr);
	static const char *commands[] = {"PlayMedia", "ToggleMedia", "StopMedia", "PauseMedia", "LoopMedia", "StopAll"};
	for (const char *c : commands)
		obs_websocket_vendor_register_request(vendor, c, wsCommand, (void *)c);
	blog(LOG_INFO, "[Media board] obs-websocket vendor 'mediaboard' registered");
}
} // namespace

OBS_DECLARE_MODULE()
OBS_MODULE_AUTHOR("cg2121");
OBS_MODULE_USE_DEFAULT_LOCALE("Mediaboard", "en-US")

bool obs_module_load(void)
{
	blog(LOG_INFO, "Mediaboard plugin version %s is loaded", PLUGIN_VERSION);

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

	/* Tools > Add a new mediaboard (and the same at the top of Docks). */
	obs_frontend_add_tools_menu_item(obs_module_text("AddBoard"), [](void *) { addBoardInteractive(); }, nullptr);

	QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	if (QMenu *docks = window ? window->findChild<QMenu *>("menuDocks") : nullptr) {
		QAction *first = docks->actions().value(0);
		QAction *add = new QAction(QTStr("AddBoard") + "...", docks);
		QObject::connect(add, &QAction::triggered, []() { addBoardInteractive(); });
		docks->insertAction(first, add);
		docks->insertSeparator(first);
	}
}

void obs_module_unload(void) {}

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
					if (o && !(include ? o->getIncludeScenes() : o->getExcludeScenes()).contains(name))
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

	/* Elapsed / total time of the selected media, next to the gear. */
	QString text;
	obs_media_state state = src ? obs_source_media_get_state(src) : OBS_MEDIA_STATE_NONE;
	if (src && !isStillSource(src) && (state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED)) {
		int64_t duration = obs_source_media_get_duration(src);
		if (duration > 0)
			text = clockText(obs_source_media_get_time(src)) + " / " + clockText(duration);
	}
	if (timeLabel && timeLabel->text() != text)
		timeLabel->setText(text);

	bool problem = src && isProblemMedia(obj, src);
	if (problem == seekBarShown)
		return;
	seekBarShown = problem;
	ui->mediaControls->SetSliderVisible(problem);
	ui->mediaControls->SetBarVisible(problem);
}

/* One media at a time: the main source (the one the Audio Mixer shows) goes
 * to the new media; the old one continues on a voice and fades out there. */
void Mediaboard::handOffMain()
{
	obs_source_t *src = source;
	MediaObj *old = MediaObj::findByUUID(mainUuid);
	bool canFade = old && fadeOutFor(src) > 0 && !isProblemMedia(old, src) &&
		       obs_source_media_get_state(src) == OBS_MEDIA_STATE_PLAYING;
	auto g = gainFactor.find(src);
	double gain = g == gainFactor.end() ? 1.0 : g->second;
	int64_t time = obs_source_media_get_time(src);

	fades.erase(src);
	pendingStarts.erase(src);
	handoffs.erase(src);
	gainFactor[src] = 1.0;
	mainUuid.clear();

	if (!canFade)
		return;
	if (obs_source_t *voice = playOnVoice(old)) {
		gainFactor[voice] = 0.0;
		applyGain(voice);
		handoffs[voice] = {time, gain, QDateTime::currentMSecsSinceEpoch()};
	}
}
