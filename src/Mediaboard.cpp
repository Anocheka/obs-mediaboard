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
#include "components/MediaStrips.hpp"
#include "FileJobs.hpp"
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
#include <QAbstractButton>
#include <QCollator>
#include <QtEndian>
#include <QHelpEvent>
#include <QColorDialog>
#include <QHash>
#include <QLabel>
#include <QPainter>
#include <QStandardPaths>
#include <QTextLayout>
#include <QToolButton>
#include <QToolTip>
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
#include <QEventLoop>
#include <QPainterPath>
#include <QProgressDialog>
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

/* The buttons in the language of OBS: those of Qt are often in English. */
static void translateButtons(QMessageBox &box)
{
	for (auto [which, text] : {std::pair{QMessageBox::Yes, "Yes"}, std::pair{QMessageBox::No, "No"},
				   std::pair{QMessageBox::Cancel, "Cancel"}})
		if (QAbstractButton *b = box.button(which))
			b->setText(MainStr(text));
}

/* Wide enough for its title. Empty: nothing to do. */
static QString askName(QWidget *parent, const QString &title, const QString &label, const QString &name)
{
	QPointer<QInputDialog> dialog = new QInputDialog(parent);
	dialog->setWindowTitle(title);
	dialog->setLabelText(label);
	dialog->setTextValue(name);
	dialog->setOkButtonText(MainStr("OK"));
	dialog->setCancelButtonText(MainStr("Cancel"));
	dialog->resize(std::max(320, dialog->fontMetrics().horizontalAdvance(title) + 160),
		       dialog->sizeHint().height());
	const QString text = dialog->exec() == QDialog::Accepted && dialog ? dialog->textValue().trimmed() : QString();
	delete dialog;
	return text;
}

static bool confirmed(QWidget *parent, const QString &title, const QString &text,
		      QMessageBox::StandardButton preset = QMessageBox::NoButton)
{
	QPointer<QMessageBox> box =
		new QMessageBox(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::No, parent);
	box->setDefaultButton(preset);
	translateButtons(*box);
	const int answer = box->exec();
	delete box; /* may be gone with its parent */
	return answer == QMessageBox::Yes;
}

#define PRIMARY_CHANNEL 63
#define LAST_CHANNEL 40
#define LAST_AUDIO_CHANNEL 8 /* the tabs, under those of the boards */
#define MAX_VOICES 8

/* A volume as a place on a line, like a fader: 0 dB in the middle, +18 dB at
 * the end. */
static constexpr double MostVolume = 7.943;

static double volumePlace(double amplitude)
{
	return std::cbrt(std::clamp(amplitude / MostVolume, 0.0, 1.0));
}

static double volumeAt(double place)
{
	place = std::clamp(place, 0.0, 1.0);
	/* Small magnet on 0 dB */
	return std::fabs(place - volumePlace(1.0)) < 0.012 ? 1.0 : MostVolume * place * place * place;
}

static void showVolumeTip(double amplitude, QWidget *widget)
{
	QToolTip::showText(QCursor::pos() + QPoint(14, -34), PluginSettings::volumeText(amplitude), widget);
}

/* A long press on a media: a thin line at its bottom, its name can be read. */
class VolumeOverlay : public QWidget {
public:
	std::function<void(double)> onChange;
	std::function<void()> onInteract;
	double value = 1.0;
	int dragX = 0;
	double dragPlace = 0;
	static constexpr int Height = 7;

	VolumeOverlay(QWidget *parent) : QWidget(parent)
	{
		setAttribute(Qt::WA_NoMousePropagation);
		setCursor(Qt::SizeHorCursor);
	}

	void setValue(double v)
	{
		value = v;
		update();
		if (onChange)
			onChange(v);
		showTip();
	}

	/* Under it: the name stays readable. */
	void showTip()
	{
		QToolTip::showText(QPoint(QCursor::pos().x() - 20, mapToGlobal(QPoint(0, height())).y() - 10),
				   PluginSettings::volumeText(value), this);
	}

	void beginDrag(int globalX)
	{
		dragX = globalX;
		dragPlace = volumePlace(value);
	}

	void dragTo(int globalX)
	{
		/* Relative to where the drag started: no jump. */
		setValue(volumeAt(dragPlace + (double)(globalX - dragX) / std::max(160, width())));
		if (onInteract)
			onInteract();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(20, 20, 22, 235));
		p.drawRoundedRect(r, 3, 3);
		QRectF fill = r.adjusted(1.5, 1.5, -1.5, -1.5);
		const double whole = fill.width();
		fill.setWidth(whole * volumePlace(value));
		p.setBrush(QColor(0xE8, 0xE8, 0xEA));
		p.drawRoundedRect(fill, 2, 2);
		const double x = r.left() + 2 + whole * volumePlace(1.0); /* 0 dB */
		p.fillRect(QRectF(x, r.top(), 1, r.height()), QColor(0x8C, 0x8C, 0x92));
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
		setValue(1.0);
		if (onInteract)
			onInteract();
	}

	void wheelEvent(QWheelEvent *e) override
	{
		int delta = e->angleDelta().y() != 0 ? e->angleDelta().y() : e->angleDelta().x();
		if (delta != 0)
			setValue(volumeAt(volumePlace(value) + (delta > 0 ? 0.03 : -0.03)));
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

/* Group rows linked to a folder */
enum {
	FolderRole = Qt::UserRole + 100,
	FolderAutoRole,
	FolderKnownRole, /* files already seen */
	TabRole,         /* tab of a media or of a group */
	ImageTimeRole,   /* seconds of a picture when the group plays, 0: default */
};

static bool isSupportedFile(const QString &path)
{
	static const QStringList formats = {"mp3",  "aac", "ogg", "opus", "wav", "flac", "m4a", "mp4",  "mov", "mkv",
					    "webm", "avi", "gif", "png",  "jpg", "jpeg", "bmp", "webp", "tga"};
	return formats.contains(QFileInfo(path).suffix().toLower());
}

/* Video formats that (in practice) have no transparency. */
static bool isOpaqueVideo(const QString &path)
{
	static const QStringList formats = {"mp4",  "m4v", "mkv",  "avi", "ts", "mts",
					    "m2ts", "mpg", "mpeg", "wmv", "flv"};
	return formats.contains(QFileInfo(path).suffix().toLower());
}

/* Lengths already read, in ms (0: none), with the date of the file. */
struct MediaLength {
	qint64 modified = 0;
	int64_t length = 0;
	bool seekable = true;
};
static QHash<QString, MediaLength> lengthCache;

namespace {
/* The whole line can be clicked, not only the text. */
class MenuBox : public QCheckBox {
public:
	using QCheckBox::QCheckBox;

protected:
	bool hitButton(const QPoint &pos) const override { return rect().contains(pos); }
};

/* Painted here: a theme can give any button a height of its own. */
class ColorSquare : public QAbstractButton {
public:
	ColorSquare(const QColor &color_, bool chosen_, QWidget *parent)
		: QAbstractButton(parent),
		  color(color_),
		  chosen(chosen_)
	{
		setFixedSize(24, 24);
		setCursor(Qt::PointingHandCursor);
	}
	QSize sizeHint() const override { return QSize(24, 24); }

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		QRectF r = QRectF((width() - 24) / 2.0, (height() - 24) / 2.0, 24, 24).adjusted(1, 1, -1, -1);
		p.setPen(chosen || underMouse() ? QPen(Qt::white, 2) : QPen(Qt::NoPen));
		p.setBrush(color);
		p.drawRoundedRect(r, 4, 4);
	}

private:
	QColor color;
	bool chosen;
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
int allocateChannel(int first, int last)
{
	for (int ch = first; ch >= last; ch--) {
		bool used = false;
		for (Mediaboard *b : boards) {
			if (b->usesChannel(ch))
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
	int channel = allocateChannel(PRIMARY_CHANNEL - 1, LAST_CHANNEL);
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
	const QString name = askName(window, QTStr("NewBoard.Title"), QTStr("NewBoard.Text"), suggestion);
	if (name.isEmpty())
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

/* Stops every mediaboard, at once. */
static obs_hotkey_id stopAllHotkey = OBS_INVALID_HOTKEY_ID;
static const char *const StopAllHotkeyKey = "mediaboard_stop_all_hotkey";

static void registerStopAllHotkey()
{
	stopAllHotkey = obs_hotkey_register_frontend(
		"Mediaboard.StopAll", QT_TO_UTF8(QTStr("StopAllHotkey")),
		[](void *, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (pressed)
				QMetaObject::invokeMethod(qApp, []() {
					for (Mediaboard *b : boards)
						b->remoteCommand("StopAll", nullptr, -1);
				});
		},
		nullptr);
}

void onSave(obs_data_t *saveData, bool saving, void *)
{
	Mediaboard *primary = primaryBoard();

	if (saving) {
		OBSDataArrayAutoRelease keys = obs_hotkey_save(stopAllHotkey);
		obs_data_set_array(saveData, StopAllHotkeyKey, keys);
	} else if (OBSDataArrayAutoRelease keys = obs_data_get_array(saveData, StopAllHotkeyKey)) {
		/* A collection made before: the keys stay. */
		obs_hotkey_load(stopAllHotkey, keys);
	}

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
		Mediaboard::checkMissingFiles();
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
	case OBS_FRONTEND_EVENT_EXIT:
		/* The last event: nothing of ours may be called after it. */
		obs_frontend_remove_save_callback(onSave, nullptr);
		obs_frontend_remove_event_callback(onEvent, nullptr);
		obs_hotkey_unregister(stopAllHotkey);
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
	ui->list->mediaOf = [this](const QModelIndex &index, QString *path, qint64 *start, qint64 *end, int *indent) {
		MediaObj *obj = MediaObj::findByUUID(index.data(Qt::UserRole).toString());
		if (!obj)
			return false;
		*path = obj->getPath();
		*start = obj->getTrimStart();
		*end = obj->getTrimEnd();
		*indent = MediaRenameDelegate::indentFor(index, false);
		return true;
	};
	connect(ui->list, &SceneTree::sizesChanged, this, [this](int strip, int pad) {
		cfg().stripHeight = strip;
		cfg().padWidth = pad;
	});
	ui->mediaControls->SetSource(nullptr);   /* idle state from the start */
	ui->mediaControls->SetBarVisible(false); /* only the seek bar, for some media */
	ui->mediaControls->SetSliderVisible(false);
	timeLabel = new QLabel(this);
	timeLabel->setContentsMargins(6, 0, 0, 0);
	/* The tabs, and the button that adds one */
	tabBar = new BoardTabs(ui->list, this);
	tabRow = new QWidget(this);
	QHBoxLayout *tabLayout = new QHBoxLayout(tabRow);
	tabLayout->setContentsMargins(2, 0, 2, 0);
	tabLayout->setSpacing(2);
	tabView = new BoardTabsView(tabBar, tabRow);
	tabLayout->addWidget(tabView);
	/* Not enough room for all the tabs: a list of the others. */
	tabList = new QToolButton(tabRow);
	tabList->setText(QString(QChar(0xBB)));
	tabList->setAutoRaise(true);
	tabList->setFocusPolicy(Qt::NoFocus);
	tabList->setStyleSheet(
		"QToolButton { padding: 0 6px; margin: 0; min-width: 12px; min-height: 0; border: none; }");
	tabList->hide();
	tabLayout->addWidget(tabList);
	connect(tabList, &QToolButton::clicked, this, [this]() {
		QMenu menu(this);
		for (int i = 0; i < tabs.size(); i++) {
			QString id = tabs[i].id;
			if (!tabView->shows(i))
				menu.addAction(QString(tabs[i].name).replace("&", "&&"), this,
					       [this, id]() { showTab(id); });
		}
		menu.exec(tabList->mapToGlobal(QPoint(0, tabList->height())));
	});
	connect(
		tabView, &BoardTabsView::overflowChanged, tabList,
		[this](bool) {
			/* As if the button was not there, or it would come and go. */
			tabList->setVisible(tabBar->width() > tabRow->width() - 36);
		},
		Qt::QueuedConnection);
	QToolButton *plus = new QToolButton(tabRow);
	plus->setText("+");
	plus->setToolTip(QTStr("AddTab"));
	plus->setAutoRaise(true);
	plus->setFocusPolicy(Qt::NoFocus);
	plus->setStyleSheet("QToolButton { padding: 0 7px; margin: 0; min-width: 12px; min-height: 0; border: none; "
			    "font-weight: bold; }");
	tabLayout->addWidget(plus);
	tabLayout->addStretch(1);
	ui->verticalLayout->insertWidget(0, tabRow);
	connect(plus, &QToolButton::clicked, this, &Mediaboard::addTab);
	tabBar->canLeave = [this]() {
		return tabs.size() > 1 || std::any_of(boards.begin(), boards.end(),
						      [this](Mediaboard *b) { return b != this && !b->deleted; });
	};
	connect(tabBar, &QTabBar::currentChanged, this, [this](int i) {
		if (i >= 0 && i < tabs.size())
			showTab(tabs[i].id);
	});
	connect(tabBar, &QTabBar::tabMoved, this, [this](int from, int to) {
		tabs.move(from, to);
		updateTabs();
		normalizeGroups();
		applyStacking();
	});
	connect(tabBar, &BoardTabs::renamed, this, [this](int i, const QString &name) {
		if (i < tabs.size())
			tabs[i].name = name;
		updateTabs();
	});
	connect(tabBar, &BoardTabs::muteClicked, this, [this](int i) {
		auto st = i < tabs.size() ? strips.find(tabs[i].id) : strips.end();
		if (st == strips.end())
			return;
		obs_source_set_muted(st->second->source, !obs_source_muted(st->second->source));
		updateToolbarIcons();
		updateTabMarks();
	});
	connect(tabBar, &BoardTabs::mediaDropped, this, [this](int i) {
		if (i < tabs.size())
			moveToTab(selectedRows(), tabs[i].id);
	});
	connect(tabBar, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
		int i = tabBar->tabAt(pos);
		if (i >= 0)
			showTabMenu(i, tabBar->mapToGlobal(pos));
	});
	loadTabs(nullptr, TabSettings());

	addToolbarMenus();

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

	/* On the right: what is particular now. */
	QWidget *spacer = new QWidget(ui->toolbar);
	spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	spacerAction = ui->toolbar->addWidget(spacer);

	playingLabel = new QLabel(ui->toolbar);
	playingLabel->setStyleSheet("QLabel { padding: 0px 4px; }");
	playingLabelAction = ui->toolbar->addWidget(playingLabel);
	playingLabelAction->setVisible(false);

	/* "> 4": how many are playing. Under the mouse, a click stops them all. */
	counter = new QWidget(ui->toolbar);
	counter->setObjectName("mediaboardCounter");
	counter->setAttribute(Qt::WA_StyledBackground);
	counter->setAttribute(Qt::WA_Hover);
	counter->setStyleSheet("#mediaboardCounter { border-radius: 4px; }"
			       "#mediaboardCounter:hover { background: rgba(128, 128, 128, 90); }");
	counter->installEventFilter(this);
	QHBoxLayout *counterLayout = new QHBoxLayout(counter);
	counterLayout->setContentsMargins(6, 4, 6, 4);
	counterLayout->setSpacing(4);
	countIcon = new QLabel(counter);
	countLabel = new QLabel(counter);
	counterLayout->addWidget(countIcon);
	counterLayout->addWidget(countLabel);
	countAction = ui->toolbar->addWidget(counter);
	countAction->setVisible(false);

	auto transport = [this](auto &&clicked) {
		QAction *action = ui->toolbar->addAction(QString());
		connect(action, &QAction::triggered, this, clicked);
		if (QToolButton *b = qobject_cast<QToolButton *>(ui->toolbar->widgetForAction(action)))
			b->setToolButtonStyle(Qt::ToolButtonIconOnly);
		return action;
	};
	/* At the end: they never move when the count appears. */
	timeAction = ui->toolbar->addWidget(timeLabel);
	playPauseAction = transport([this]() { transportClicked(false); });
	stopAction = transport([this]() { transportClicked(true); });

	/* The playback bar controls the selected sound (left click = play +
	 * select, right click = select only). */
	connect(ui->list, &QListWidget::currentItemChanged, this, [this]() {
		/* A playhead placed earlier is not kept for later: a hotkey would
		 * start the media in the middle. */
		MediaObj *now = getCurrentMediaObj();
		for (auto it = cues.begin(); it != cues.end();)
			it = (!now || it.key() != now->getUUID()) ? cues.erase(it) : ++it;
		updateProgress();
		bindControls();
	});
	connect(ui->mediaControls, &MediaControls::idleSeek, this, [this](qint64 ms) {
		if (MediaObj *obj = getCurrentMediaObj()) {
			setCue(obj, ms);
		}
	});
	ui->mediaControls->seekTo = [this](obs_source_t *src, int64_t ms) {
		seekTo(src, ms);
	};
	ui->mediaControls->timeOf = [this](obs_source_t *src) {
		return shownTime(src);
	};
	connect(ui->mediaControls, &MediaControls::playRequested, this, [this]() { play(getCurrentMediaObj()); });

	/* Click-select mode: a double click starts the sound. */
	connect(ui->list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
		/* On a group: the same, for the whole group. */
		if (item && isGroupItem(item)) {
			if (!cfg().doubleClickToggle || item->data(MediaRenameDelegate::StillRole).toBool() ||
			    (QApplication::keyboardModifiers() &
			     (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier)))
				return;
			rowControlClicked(ui->list->row(item),
					  !groupRuns.contains(item->text()) ? MediaRenameDelegate::PartPlay
					  : cfg().doubleClickPause          ? MediaRenameDelegate::PartIcon
									    : MediaRenameDelegate::PartStop);
			return;
		}
		if (!cfg().clickSelectMode || !cfg().doubleClickToggle || !item ||
		    (QApplication::keyboardModifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier)))
			return;
		/* Double click: start the sound, or stop / pause it if it plays. */
		MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
		obs_source_t *src = obj && cfg().doubleClickPause ? sourceForUuid(obj->getUUID()) : nullptr;
		obs_media_state state = src && !isStillSource(src) ? obs_source_media_get_state(src)
								   : OBS_MEDIA_STATE_NONE;
		if (state == OBS_MEDIA_STATE_PLAYING || state == OBS_MEDIA_STATE_PAUSED)
			togglePause(obj);
		else
			toggle(obj);
	});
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

	connect(&MediaStrips::instance(), &MediaStrips::factsReady, this, &Mediaboard::factsReady);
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
					if (lengthTab == currentTab)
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
	while (!strips.empty())
		dropStrip(strips.begin()->first, false);
	lengthTimer.stop();
	lengthProbes.clear();
	clearVoices();
	boards.erase(std::remove(boards.begin(), boards.end(), this), boards.end());
}

void Mediaboard::setBoardName(const QString &name)
{
	boardName = name;

	updateTitle();

	syncStrips();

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
		/* From afar: all the tabs. */
		if (command == "BoardVolume") {
			for (auto &st : strips)
				obs_source_set_volume(st.second->source, percent / 100.0f);
		} else if (command == "BoardMute") {
			bool mute = std::any_of(strips.begin(), strips.end(),
						[](const auto &st) { return !obs_source_muted(st.second->source); });
			for (auto &st : strips)
				obs_source_set_muted(st.second->source, mute);
		} else if (command == "Monitoring") {
			bool on = std::none_of(tabs.begin(), tabs.end(), [this](const BoardTabs::Tab &tab) {
				return tabSettings[tab.id].listen;
			});
			for (const BoardTabs::Tab &tab : tabs)
				tabSettings[tab.id].listen = on;
			routeNow();
		} else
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
		for (const BoardTabs::Tab &tab : tabs)
			if (tab.id == item->data(TabRole).toString())
				obs_data_set_string(d, "tab", QT_TO_UTF8(tab.name));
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

/* Leaves only these tabs in a saved board, with their media and groups. */
static void keepTabs(obs_data_t *board, const QStringList &ids)
{
	auto kept = [&](obs_data_t *data, const char *key) {
		return ids.contains(QT_UTF8(obs_data_get_string(data, key)));
	};
	OBSDataArrayAutoRelease tabs = obs_data_get_array(board, "tabs");
	OBSDataArrayAutoRelease newTabs = obs_data_array_create();
	for (size_t i = 0; i < obs_data_array_count(tabs); i++) {
		OBSDataAutoRelease tab = obs_data_array_item(tabs, i);
		if (kept(tab, "id"))
			obs_data_array_push_back(newTabs, tab);
	}

	OBSDataArrayAutoRelease media = obs_data_get_array(board, "mediaboard_array");
	OBSDataArrayAutoRelease newMedia = obs_data_array_create();
	std::vector<bool> loose; /* media without group: stays or not */
	for (size_t i = 0; i < obs_data_array_count(media); i++) {
		OBSDataAutoRelease m = obs_data_array_item(media, i);
		bool stays = kept(m, "tab");
		if (!*obs_data_get_string(m, "group"))
			loose.push_back(stays);
		if (stays)
			obs_data_array_push_back(newMedia, m);
	}

	OBSDataArrayAutoRelease groups = obs_data_get_array(board, "groups");
	OBSDataArrayAutoRelease newGroups = obs_data_array_create();
	for (size_t i = 0; i < obs_data_array_count(groups); i++) {
		OBSDataAutoRelease g = obs_data_array_item(groups, i);
		if (!kept(g, "tab"))
			continue;
		size_t before = std::min((size_t)obs_data_get_int(g, "ungrouped_before"), loose.size());
		obs_data_set_int(g, "ungrouped_before",
				 std::count(loose.begin(), loose.begin() + (ptrdiff_t)before, true));
		obs_data_array_push_back(newGroups, g);
	}

	/* The board itself has the settings of its first tab. */
	if (obs_data_array_count(newTabs)) {
		OBSDataAutoRelease first = obs_data_array_item(newTabs, 0);
		OBSDataAutoRelease settings = obs_data_create();
		obs_data_apply(settings, first);
		OBSDataAutoRelease mixer = obs_data_get_obj(settings, "mixer");
		for (const char *key : {"id", "name", "color", "mixer"})
			obs_data_erase(settings, key);
		obs_data_apply(board, settings);
		if (mixer) {
			OBSDataAutoRelease copy = obs_data_create();
			obs_data_apply(copy, mixer);
			obs_data_set_string(copy, "id", "ffmpeg_source");
			obs_data_set_string(copy, "versioned_id", "ffmpeg_source");
			obs_data_set_obj(board, "mediaboard_source", copy);
		}
		OBSDataAutoRelease sorts = obs_data_get_obj(board, "sorts");
		if (sorts) {
			obs_data_erase(sorts, " ");
			if (obs_data_get_int(first, "sort") >= 0)
				obs_data_set_int(sorts, " ", obs_data_get_int(first, "sort"));
		}
	}
	obs_data_set_array(board, "tabs", newTabs);
	obs_data_set_array(board, "mediaboard_array", newMedia);
	obs_data_set_array(board, "groups", newGroups);
}

/* A box for each tab; OK needs one at least. */
class TabBoxes {
public:
	TabBoxes(QVBoxLayout *layout, QWidget *parent, int indent = 0)
	{
		column = new QVBoxLayout();
		column->setContentsMargins(indent, 0, 0, 0);
		layout->addLayout(column);
		owner = parent;
	}
	void add(const QString &id, const QString &name)
	{
		QCheckBox *box = new QCheckBox(QString(name).replace("&", "&&"), owner);
		box->setChecked(true);
		column->addWidget(box);
		boxes.emplace_back(box, id);
	}
	QStringList chosen() const
	{
		QStringList ids;
		for (auto &b : boxes)
			if (b.first->isChecked())
				ids << b.second;
		return ids;
	}
	void require(QPushButton *ok) const
	{
		for (auto &b : boxes)
			QObject::connect(b.first, &QCheckBox::toggled, ok,
					 [ok, copy = *this]() { ok->setEnabled(!copy.chosen().isEmpty()); });
	}
	std::vector<std::pair<QCheckBox *, QString>> boxes;

private:
	QVBoxLayout *column;
	QWidget *owner;
};

/* Without a list of tabs: asks which ones, when there are several. */
bool Mediaboard::exportBoard(const QStringList &tabs_)
{
	QStringList ids = tabs_;
	if (ids.isEmpty() && tabs.size() > 1) {
		QDialog dialog(this);
		dialog.setWindowTitle(QTStr("ExportBoard"));
		QVBoxLayout *layout = new QVBoxLayout(&dialog);
		layout->addWidget(new QLabel(QTStr("Export.Tabs"), &dialog));
		TabBoxes boxes(layout, &dialog);
		for (const BoardTabs::Tab &tab : tabs)
			boxes.add(tab.id, tab.name);
		QDialogButtonBox *buttons =
			new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
		connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
		boxes.require(buttons->button(QDialogButtonBox::Ok));
		layout->addWidget(buttons);
		if (dialog.exec() != QDialog::Accepted)
			return false;
		ids = boxes.chosen();
	}

	QString name = boardName;
	if (ids.size() == 1 && tabs.size() > 1)
		name += " - " + tabs.value(tabIndex(ids.first())).name;
	QString suggestion = QDir::home().filePath(fileName(name) + ".mediaboard");
	QString file = QFileDialog::getSaveFileName(this, QTStr("ExportBoard"), suggestion,
						    QTStr("BoardFile") + " (*.mediaboard)");
	if (file.isEmpty())
		return false;
	if (!file.endsWith(".mediaboard", Qt::CaseInsensitive))
		file += ".mediaboard";

	if (writeBoard(file, QString(), ids))
		return true;
	QMessageBox::warning(this, QTStr("ExportBoard"), QTStr("Import.Failed"));
	return false;
}

bool Mediaboard::writeBoard(const QString &file, const QString &collection, const QStringList &ids)
{
	OBSDataAutoRelease board = obs_data_create();
	save(board.Get());
	for (const char *key : {"dock_visible", "dock_floating", "dock_geometry", "dock_area"})
		obs_data_erase(board, key);

	QDir base = QFileInfo(file).absoluteDir();
	migrateLegacyKeys(board);
	/* So that an import makes tabs of them, even of a single one. */
	obs_data_set_bool(board, "as_tabs", tabs.size() > 1);
	if (!ids.isEmpty() && ids.size() < tabs.size())
		keepTabs(board, ids);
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
	std::vector<TabBoxes> tabBoxes;
	for (Mediaboard *b : all()) {
		/* Closed with its cross: still there, in the Docks menu. */
		QDockWidget *dock = qobject_cast<QDockWidget *>(b->parentWidget());
		bool open = !dock || dock->toggleViewAction()->isChecked();
		QString text = open ? b->boardName : QTStr("BoardClosed").arg(b->boardName);
		QCheckBox *box = new QCheckBox(text.replace("&", "&&"), &dialog);
		box->setChecked(open);
		layout->addWidget(box);
		boxes.emplace_back(box, b);
		tabBoxes.emplace_back(layout, &dialog, 24);
		if (b->tabs.size() < 2)
			continue;
		for (const BoardTabs::Tab &tab : b->tabs) {
			tabBoxes.back().add(tab.id, tab.name);
			QCheckBox *one = tabBoxes.back().boxes.back().first;
			one->setEnabled(open);
			connect(box, &QCheckBox::toggled, one, &QWidget::setEnabled);
		}
	}
	QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);
	if (dialog.exec() != QDialog::Accepted)
		return;

	QList<Mediaboard *> chosen;
	QList<QStringList> chosenTabs;
	for (size_t i = 0; i < boxes.size(); i++) {
		QStringList ids = tabBoxes[i].chosen();
		if (!boxes[i].first->isChecked() || !boxes[i].second || (ids.isEmpty() && !tabBoxes[i].boxes.empty()))
			continue;
		chosen << boxes[i].second.data();
		chosenTabs << ids;
	}
	if (chosen.isEmpty())
		return;
	if (chosen.size() == 1) {
		chosen.first()->exportBoard(chosenTabs.first());
		return;
	}
	QString folder = QFileDialog::getExistingDirectory(window, QTStr("ExportBoards"), QDir::homePath());
	if (folder.isEmpty())
		return;
	for (int i = 0; i < chosen.size(); i++) {
		QString file = freeFile(folder, fileName(chosen[i]->boardName));
		if (!chosen[i]->writeBoard(file, QString(), chosenTabs[i])) {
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
		if (!confirmed(&dialog, QTStr("EmptyTrash"), QTStr("EmptyTrash.Text")))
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

/* By name in lower case, the first one found. */
QHash<QString, QString> Mediaboard::filesUnder(const QString &folder)
{
	struct Search {
		QHash<QString, QString> found;
		std::atomic<bool> cancelled{false};
	};
	auto search = std::make_shared<Search>();
	QProgressDialog progress(QTStr("SearchingFiles"), QString(), 0, 0, this);
	progress.setCancelButtonText(MainStr("Cancel"));
	progress.setWindowModality(Qt::WindowModal);
	progress.setMinimumDuration(400);
	progress.setValue(0);
	QEventLoop loop;
	connect(&progress, &QProgressDialog::canceled, &progress, [search]() { search->cancelled = true; });
	FileJobs::post(
		&loop,
		[folder, search]() {
			QDirIterator it(folder, QDir::Files, QDirIterator::Subdirectories);
			for (int n = 0; n < 200000 && it.hasNext() && !search->cancelled && !FileJobs::stopping();
			     n++) {
				QString path = it.next(), key = it.fileName().toLower();
				if (!search->found.contains(key))
					search->found.insert(key, path);
			}
		},
		[&loop]() { loop.quit(); });
	loop.exec(QEventLoop::AllEvents);
	return search->found;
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
		if (confirmed(this, QTStr("ImportBoard"), QTStr("Import.Missing").arg((int)missing.size()))) {
			QString folder = QFileDialog::getExistingDirectory(this, QTStr("ImportBoard"), base.path());
			if (!folder.isEmpty()) {
				const QHash<QString, QString> found = filesUnder(folder);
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
		OBSDataArrayAutoRelease list = obs_data_get_array(board, "tabs");
		const size_t count = obs_data_array_count(list);
		if (count > 1) {
			layout->addSpacing(8);
			layout->addWidget(new QLabel(QTStr("Import.Tabs"), &dialog));
		}
		TabBoxes boxes(layout, &dialog);
		for (size_t t = 0; count > 1 && t < count; t++) {
			OBSDataAutoRelease tab = obs_data_array_item(list, t);
			boxes.add(QT_UTF8(obs_data_get_string(tab, "id")), QT_UTF8(obs_data_get_string(tab, "name")));
		}
		if (count > 1)
			layout->addSpacing(8);
		QDialogButtonBox *buttons =
			new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
		connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
		connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
		boxes.require(buttons->button(QDialogButtonBox::Ok));
		layout->addWidget(buttons);
		if (dialog.exec() != QDialog::Accepted)
			return;
		if (count > 1)
			obs_data_set_bool(board, "as_tabs", true);
		if (count > 1 && (size_t)boxes.chosen().size() < count)
			keepTabs(board, boxes.chosen());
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
		/* Their names are for the new ones. */
		while (!strips.empty())
			dropStrip(strips.begin()->first, true);
		clear();

		loadImported(board, file);
	}
}

/* The media and groups of an exported board, without its settings. */
void Mediaboard::importMedia(obs_data_t *board, bool keepCurrent)
{
	QByteArray before = boardState(false);
	OBSDataAutoRelease state = obs_data_create_from_json(before.constData());
	OBSDataArrayAutoRelease rows = keepCurrent ? obs_data_get_array(state, "rows") : obs_data_array_create();

	/* Its tabs come with it; a board that had only one goes to the shown tab. */
	OBSDataArrayAutoRelease newTabs = obs_data_get_array(board, "tabs");
	QHash<QString, QString> tabIds;
	if (!keepCurrent) {
		/* The media and the tabs, with the settings of here. */
		OBSDataArrayAutoRelease list = obs_data_array_create();
		for (size_t i = 0; i < obs_data_array_count(newTabs); i++) {
			OBSDataAutoRelease t = obs_data_array_item(newTabs, i);
			OBSDataAutoRelease copy = obs_data_create();
			for (const char *key : {"id", "name", "color"})
				obs_data_set_string(copy, key, obs_data_get_string(t, key));
			writeTab(copy, cfg(), false);
			obs_data_array_push_back(list, copy);
		}
		if (obs_data_array_count(list))
			obs_data_set_array(state, "tabs", list);
	} else if (obs_data_array_count(newTabs) > 1 ||
		   (obs_data_array_count(newTabs) && obs_data_get_bool(board, "as_tabs"))) {
		OBSDataArrayAutoRelease all = obs_data_get_array(state, "tabs");
		for (size_t i = 0; i < obs_data_array_count(newTabs); i++) {
			OBSDataAutoRelease t = obs_data_array_item(newTabs, i);
			OBSDataAutoRelease copy = obs_data_create();
			obs_data_apply(copy, t);
			OBSDataAutoRelease mixer = obs_data_get_obj(copy, "mixer");
			if (mixer) {
				obs_data_erase(mixer, "uuid");
				obs_data_erase(mixer, "name");
			}
			BPtr<char> uuid = os_generate_uuid();
			QString id = QString(uuid.Get()).left(8);
			tabIds.insert(QT_UTF8(obs_data_get_string(t, "id")), id);
			obs_data_set_string(copy, "id", QT_TO_UTF8(id));
			obs_data_array_push_back(all, copy);
		}
	}
	auto setTab = [&](obs_data_t *row) {
		if (keepCurrent)
			obs_data_set_string(
				row, "tab",
				QT_TO_UTF8(tabIds.value(QT_UTF8(obs_data_get_string(row, "tab")), currentTab)));
	};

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
		setTab(header);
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
		setTab(row);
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

	/* New sources: their own names and ids. */
	auto renew = [](obs_data_t *data, const char *key) {
		OBSDataAutoRelease mixer = obs_data_get_obj(data, key);
		if (mixer) {
			obs_data_erase(mixer, "uuid");
			obs_data_erase(mixer, "name");
		}
	};
	renew(board, "mediaboard_source");
	OBSDataArrayAutoRelease list = obs_data_get_array(board, "tabs");
	for (size_t i = 0; i < obs_data_array_count(list); i++) {
		OBSDataAutoRelease tab = obs_data_array_item(list, i);
		renew(tab, "mixer");
	}

	load(board);
	createSource();
	return true;
}

void Mediaboard::renameBoard()
{
	const QString name = askName(this, QTStr("RenameBoard.Title"), QTStr("NewBoard.Text"), boardName);
	if (!name.isEmpty() && name != boardName)
		setBoardName(name);
}

void Mediaboard::deleteBoard()
{
	QMessageBox box(QMessageBox::Question, QTStr("DeleteBoard.Title"), QTStr("DeleteBoard.Text").arg(boardName),
			QMessageBox::Yes | QMessageBox::No, this);
	QPushButton *exportFirst = box.addButton(QTStr("ExportBoard") + "...", QMessageBox::ActionRole);
	box.setDefaultButton(QMessageBox::No);
	translateButtons(box);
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

/* Where the boards that went away were: an undo brings them back there. */
QHash<QString, Mediaboard::Place> Mediaboard::places;

void Mediaboard::rememberPlace()
{
	QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget());
	if (!dock || dockId.isEmpty())
		return;
	Place place;
	place.geometry = dock->saveGeometry();
	const QRect me = dock->geometry();
	for (Mediaboard *b : boards) {
		QDockWidget *other = b == this ? nullptr : qobject_cast<QDockWidget *>(b->parentWidget());
		if (dock->isFloating() || !other || other->isFloating() || !other->isVisible())
			continue;
		const QRect it = other->geometry();
		const bool sameRow = me.top() < it.bottom() && it.top() < me.bottom();
		const bool sameColumn = me.left() < it.right() && it.left() < me.right();
		auto near = [](int a, int c) {
			return std::abs(a - c) < 16;
		};
		const Side side = sameRow && near(it.right(), me.left())      ? Side::Right
				  : sameRow && near(me.right(), it.left())    ? Side::Left
				  : sameColumn && near(it.bottom(), me.top()) ? Side::Bottom
				  : sameColumn && near(me.bottom(), it.top()) ? Side::Top
									      : Side::None;
		if (side == Side::None)
			continue;
		place.beside = b->dockId;
		place.side = side;
		break;
	}
	places[dockId] = place;
}

void Mediaboard::restorePlace()
{
	QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget());
	if (!dock)
		return;
	const Place place = places.value(dockId);
	for (Mediaboard *b : boards) {
		if (b != this && !place.beside.isEmpty() && b->dockId == place.beside) {
			b->placeBeside(this, place.side);
			return;
		}
	}
	dock->setFloating(true);
	dock->resize(320, 420);
	if (!place.geometry.isEmpty() && place.beside.isEmpty())
		dock->restoreGeometry(place.geometry);
	dock->setFloating(true);
	dock->show();
}

void Mediaboard::destroyBoard()
{
	rememberPlace();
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
		/* Only shows the pictures: the sound is in the strips. */
		QString name = QString("%1 [%2] screen").arg(QTStr("Mediaboard"), boardId.isEmpty() ? "main" : boardId);
		source = obs_source_create_private(BoardOutput::Id, QT_TO_UTF8(name), nullptr);
	}
	syncStrips();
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
	routeNow();

	applyOutput();
}

void Mediaboard::sceneChanged()
{
	const QString comes = currentSceneName();
	if (comes != sceneNow && !sceneNow.isEmpty())
		followScene(comes);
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
	/* Off when no tab can play on this scene. */
	bool excluded = std::all_of(tabs.begin(), tabs.end(),
				    [this](const BoardTabs::Tab &tab) { return excludedOn(tab.id, sceneNow); });

	bool wasExcluded = outputExcluded;
	outputExcluded = excluded;

	/* Entering an excluded scene: stop everything (a sound would otherwise
	 * stay frozen and resume when coming back to a normal scene). */
	if (excluded && !wasExcluded) {
		if (!obs_obj_invalid(player))
			obs_source_media_stop(player);
		clearVoices();
		replaces.clear();
		groupRuns.clear();
		opaqueUnder.clear();
		gainFactor.clear();
		fades.clear();
		pendingStarts.clear();
	}

	/* Media not allowed on the new scene stop (with their fade out). */
	if (!excluded) {
		for (obs_source_t *src : activeSources()) {
			MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
			if (obj && ((!allowedHere(obj) && obj->getDimPercent() == 0) ||
				    excludedOn(tabOf(obj->getUUID()), sceneNow)))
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
	for (auto &st : strips) {
		if (st.second->channel >= 0)
			obs_set_output_source(st.second->channel,
					      excludedOn(st.first, sceneNow) ? nullptr : st.second->source.Get());
	}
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
	QAction *showScene = menu->addAction(QTStr("ShowHiddenScene"));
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
		int tab;
		int row;
		quint64 started;
	};
	std::vector<Entry> own;
	std::vector<size_t> slots_;
	for (size_t i = 0; i < items.size(); i++) {
		obs_source_t *src = obs_sceneitem_get_source(items[i]);
		if (!isOwnSource(src))
			continue;
		int row = INT_MAX, tab = INT_MAX;
		if (MediaObj *obj = MediaObj::findByUUID(uuidForSource(src))) {
			if (QListWidgetItem *li = findItem(obj)) {
				row = ui->list->row(li);
				tab = tabIndex(li->data(TabRole).toString());
			}
		}
		auto it = startOrder.find(src);
		own.push_back({items[i], tab, row, it == startOrder.end() ? 0 : it->second});
		slots_.push_back(i);
	}
	if (own.size() < 2)
		return;

	std::set<int> fading;
	for (const Entry &e : own)
		if (fadeOutFor(obs_sceneitem_get_source(e.item)) > 0)
			fading.insert(e.tab);

	std::stable_sort(own.begin(), own.end(), [&](const Entry &a, const Entry &b) {
		/* true: a is behind b */
		/* Between tabs: the first one in front, like the top of a list,
		 * or the last one. */
		if (a.tab != b.tab)
			return lastTabFront ? a.tab < b.tab : a.tab > b.tab;
		const TabSettings &tab = a.tab < tabs.size() ? tabSettings[tabs[a.tab].id] : cfg();
		if (!tab.allowOverlap) {
			/* The media that leaves fades out over the new one; without
			 * a fade, the new one comes on top. */
			return fading.count(a.tab) ? a.started > b.started : a.started < b.started;
		}
		if (tab.stackByList && a.row != b.row)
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
			QMetaObject::invokeMethod(
				sb, [sb]() { sb->hideSceneNow(); }, Qt::QueuedConnection);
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
		obs_data_set_bool(settings, "clear_on_media_end", !keepsLast(obj->getUUID()));
	}

	QString name = QString("%1 (%2)").arg(QTStr("Mediaboard"), obj->getName());

	Voice v;
	v.still = still;
	bool ready = false;
	for (GroupRun &run : groupRuns) {
		if (!run.next || run.nextUuid != obj->getUUID())
			continue;
		v.source = obs_source_get_ref(run.next);
		run.next = nullptr;
		run.nextUuid.clear();
		ready = true;
		break;
	}
	if (!v.source)
		v.source =
			obs_source_create_private(still ? "image_source" : "ffmpeg_source", QT_TO_UTF8(name), settings);
	if (!v.source)
		return nullptr;

	v.uuid = obj->getUUID();
	v.path = obj->getPath();
	/* Plays inside the mediaboard's hidden scene. */
	addVoiceItem(v.source, obj);

	obs_source_t *raw = v.source.Get();
	if (ready) { /* it waits on its first picture */
		OBSDataAutoRelease now = obs_data_create();
		obs_data_set_bool(now, "looping", obj->loopEnabled());
		if (obj->loopEnabled())
			obs_source_update(raw, now);
		obs_source_media_play_pause(raw, false);
		obs_source_media_restart(raw);
	}
	voices.push_back(std::move(v));
	setCoverFilter(raw, obj->getPath());
	updateMix();
	return raw;
}

void Mediaboard::updateMix()
{
	std::map<QString, std::vector<obs_source_t *>> media;
	media[tabOf(mainUuid)].push_back(player.Get());
	for (auto &v : voices)
		if (!v.still)
			media[tabOf(v.uuid)].push_back(v.source.Get());
	for (auto &st : strips)
		BoardOutput::setMedia(st.second->source, media[st.first]);
}

/* ---------- The tabs in the Audio Mixer ---------- */

void Mediaboard::Strip::watchLevel()
{
	meter = obs_volmeter_create(OBS_FADER_LOG);
	obs_volmeter_attach_source(meter, source);
	obs_volmeter_add_callback(
		meter,
		[](void *param, const float *, const float peak[MAX_AUDIO_CHANNELS], const float *) {
			for (int c = 0; c < MAX_AUDIO_CHANNELS; c++)
				if (std::isfinite(peak[c]) && peak[c] > -80.0f)
					static_cast<Strip *>(param)->heardAt = os_gettime_ns();
		},
		this);
}

/* Kept a moment: the icon must not blink in the silences of a voice. */
bool Mediaboard::Strip::heard() const
{
	return heardAt && os_gettime_ns() - heardAt < 1000000000ULL;
}

Mediaboard::Strip::~Strip()
{
	if (!meter)
		return;
	obs_volmeter_detach_source(meter);
	obs_volmeter_destroy(meter);
}

obs_source_t *Mediaboard::strip()
{
	auto it = strips.find(currentTab);
	return it == strips.end() ? nullptr : it->second->source.Get();
}

bool Mediaboard::usesChannel(int channel)
{
	return outputChannel == channel || std::any_of(strips.begin(), strips.end(), [channel](const auto &st) {
		       return st.second->channel == channel;
	       });
}

/* "Mediaboard 1 - Tab 1"; with a single tab, the board. */
QString Mediaboard::stripName(const QString &tab)
{
	if (tabs.size() > 1)
		return boardName + " - " + tabs.value(tabIndex(tab)).name;
	const QString word = QTStr("Mediaboard");
	return boardId.isEmpty() ? word : boardName.startsWith(word) ? boardName : word + " - " + boardName;
}

OBSDataAutoRelease Mediaboard::saveStrip(const QString &tab)
{
	auto it = strips.find(tab);
	if (it != strips.end() && !obs_obj_invalid(it->second->source))
		return obs_save_source(it->second->source);
	OBSDataAutoRelease copy;
	if (tabSettings[tab].mixer) {
		copy = obs_data_create();
		obs_data_apply(copy, tabSettings[tab].mixer);
	}
	return copy;
}

/* Its fader, filters... are kept, in case the tab comes back. */
void Mediaboard::dropStrip(const QString &tab, bool remove)
{
	auto it = strips.find(tab);
	if (it == strips.end())
		return;
	std::unique_ptr<Strip> st = std::move(it->second);
	strips.erase(it);
	st->outputs.clear();
	if (st->channel >= 0) {
		OBSSourceAutoRelease current = obs_get_output_source(st->channel);
		if (current && current == st->source)
			obs_set_output_source(st->channel, nullptr);
	}
	if (!st->source)
		return;
	BoardOutput::setMedia(st->source, {});
	if (!remove)
		return;
	OBSDataAutoRelease data = obs_save_source(st->source);
	obs_data_erase(data, "uuid");
	obs_data_erase(data, "name");
	tabSettings[tab].mixer = data.Get();
	obs_source_set_name(st->source, QT_TO_UTF8(uniqueSourceName(QTStr("Mediaboard") + " (old)")));
	obs_source_remove(st->source);
}

/* Nobody uses it: no strip in the Audio Mixer of such a scene collection. */
bool Mediaboard::unused()
{
	QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget());
	return boardId.isEmpty() && strips.empty() && tabs.size() <= 1 && !ui->list->count() && dock &&
	       !dock->toggleViewAction()->isChecked();
}

/* One strip for each tab, with its name. */
void Mediaboard::syncStrips()
{
	if (obs_obj_invalid(source) || deleted || unused())
		return;
	QStringList gone;
	for (auto &st : strips)
		if (tabIndex(st.first) >= tabs.size())
			gone << st.first;
	for (const QString &tab : gone)
		dropStrip(tab, true);

	bool created = false;
	for (const BoardTabs::Tab &tab : tabs) {
		QString name = stripName(tab.id);
		std::unique_ptr<Strip> &st = strips[tab.id];
		if (st && !obs_obj_invalid(st->source)) {
			if (st->name != name) {
				st->name = name;
				if (name != obs_source_get_name(st->source))
					obs_source_set_name(st->source, QT_TO_UTF8(uniqueSourceName(name)));
			}
			continue;
		}
		st = std::make_unique<Strip>();
		st->name = name;
		if (OBSData saved = tabSettings[tab.id].mixer) {
			OBSDataAutoRelease data = obs_data_create();
			obs_data_apply(data, saved);
			/* A board with a single tab keeps the name given in the mixer. */
			QString own = QT_UTF8(obs_data_get_string(data, "name"));
			if (own.isEmpty() || tabs.size() > 1)
				own = name;
			obs_data_set_string(data, "name", QT_TO_UTF8(uniqueSourceName(own)));
			obs_data_set_obj(data, "settings", nullptr);
			obs_data_set_string(data, "id", BoardOutput::Id);
			obs_data_set_string(data, "versioned_id", BoardOutput::Id);
			st->source = obs_load_source(data);
			/* Older versions played a media on this source. */
			if (st->source)
				for (const char *filter :
				     {"Mediaboard Volume", "Mediaboard Hide Covers", "Media Board Fade",
				      "Soundboard Volume", "Soundboard Hide Covers"})
					removeLegacyFilter(st->source, filter);
		}
		if (!st->source)
			st->source = obs_source_create(BoardOutput::Id, QT_TO_UTF8(uniqueSourceName(name)), nullptr,
						       nullptr);
		obs_source_set_hidden(st->source, true);
		st->watchLevel();
		st->knownMonitored = monitorsObs(st->source);
		st->knownSent = listenSends(st->source);
		st->channel = allocateChannel(LAST_CHANNEL - 1, LAST_AUDIO_CHANNEL);
		if (st->channel < 0)
			st->channel = allocateChannel(PRIMARY_CHANNEL - 1, LAST_CHANNEL);
		created = true;
	}
	if (created) {
		updateMix();
		applyOutput();
		routeNow();
	}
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

	groupRuns.clear();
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

/* Play / pause and stop of the toolbar: the selected media or group, like the
 * seek bar under them. */
void Mediaboard::transportClicked(bool stop)
{
	QListWidgetItem *item = ui->list->currentItem();
	if (!item)
		return;
	const bool running = item->data(MediaRenameDelegate::ProgressRole).isValid();
	rowControlClicked(ui->list->row(item), stop      ? MediaRenameDelegate::PartStop
					       : running ? MediaRenameDelegate::PartIcon
							 : MediaRenameDelegate::PartPlay);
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
	seeks.erase(src);
	glides.erase(src);
	parted.erase(src);
	retries.erase(src);
	unseekable.erase(src);
	seekCount.erase(src);
	startOrder.erase(src);
	startedAt.erase(src);
	opaqueUnder.erase(src);
	keepers.erase(src);
	for (auto &r : replaces)
		r.second.erase(std::remove(r.second.begin(), r.second.end(), src), r.second.end());
}

int Mediaboard::fadeInFor(obs_source_t *src)
{
	const TabSettings &tab = cfgFor(src);
	if (tab.crossfades())
		return tab.crossfadeMs;
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	return obj ? obj->getFadeIn() : 0;
}

int Mediaboard::fadeOutFor(obs_source_t *src)
{
	const TabSettings &tab = cfgFor(src);
	if (tab.crossfades())
		return tab.crossfadeMs;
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

/* The volume of a media on a scene: the one chosen for that scene, or its own,
 * lower outside its scenes if that was asked. */
double Mediaboard::levelFor(MediaObj *obj, const QString &scene)
{
	if (!obj)
		return 1.0;
	auto own = obj->getSceneVolumes().constFind(scene);
	if (own != obj->getSceneVolumes().constEnd())
		return own.value();
	const bool lower = !scene.isEmpty() && obj->getDimPercent() > 0 && !obj->allowedOnScene(scene);
	return (double)obj->getVolume() * (lower ? obj->getDimPercent() / 100.0 : 1.0);
}

/* Changes what is heard now: the volume for this scene if it has one. */
void Mediaboard::setLevel(MediaObj *obj, double amplitude)
{
	if (!obj)
		return;
	if (obj->getSceneVolumes().contains(sceneNow))
		obj->getSceneVolumes()[sceneNow] = amplitude;
	else if (!sceneNow.isEmpty() && obj->getDimPercent() > 0 && !obj->allowedOnScene(sceneNow) &&
		 obj->getVolume() > 0)
		obj->setDimPercent(std::clamp((int)std::lround(amplitude / obj->getVolume() * 100), 1, 100));
	else
		obj->setVolume((float)amplitude);
	if (obs_source_t *src = sourceForUuid(obj->getUUID()))
		glides.erase(src);
	applyVolume(obj);
}

double Mediaboard::levelNow(obs_source_t *src)
{
	const double level = levelFor(MediaObj::findByUUID(uuidForSource(src)), sceneNow);
	auto it = glides.find(src);
	if (it == glides.end())
		return level;
	const double t = (double)(QDateTime::currentMSecsSinceEpoch() - it->second.start) / std::max(1, it->second.ms);
	if (t >= 1)
		return level;
	/* Even to the ear. */
	const double at =
		std::cbrt(it->second.from) + (std::cbrt(level) - std::cbrt(it->second.from)) * std::max(0.0, t);
	return at * at * at;
}

/* 1, then 0 for what left with a change of scene. */
double Mediaboard::partLeft(obs_source_t *src, bool picture)
{
	auto it = parted.find(src);
	if (it == parted.end() || !(picture ? it->second.picture : it->second.sound))
		return 1.0;
	const double t = (double)(QDateTime::currentMSecsSinceEpoch() - it->second.start) / std::max(1, it->second.ms);
	return std::clamp(1.0 - t, 0.0, 1.0);
}

/* How long a media takes to follow a change of scene. */
int Mediaboard::sceneFadeMs(MediaObj *obj)
{
	if (obj && obj->getSceneFade() >= 0)
		return obj->getSceneFade();
	OBSSourceAutoRelease transition = obs_frontend_get_current_transition();
	if (transition && !strcmp(obs_source_get_unversioned_id(transition), "cut_transition"))
		return 0;
	return std::clamp(obs_frontend_get_transition_duration(), 0, 20000);
}

/* Another scene comes: what plays follows, each media in its way. */
void Mediaboard::followScene(const QString &scene)
{
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	for (obs_source_t *src : activeSources()) {
		MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
		if (!obj || excludedOn(tabOf(obj->getUUID()), scene))
			continue;
		const int ms = sceneFadeMs(obj);
		const double from = levelNow(src);
		if (std::fabs(from - levelFor(obj, scene)) > 0.001)
			glides[src] = {from, now, std::max(ms, 60)}; /* no click, even with a cut */
		else
			glides.erase(src);

		/* Chosen for that scene: it stays. */
		if (obj->getIncludeScenes().contains(scene) || (!obj->allowedOnScene(scene) && !obj->getDimPercent()))
			continue;
		int mode = obj->getSceneSwitch() >= 0 ? obj->getSceneSwitch() : cfgFor(src).sceneSwitch;
		bool picture = mode == SceneSound || mode == SceneLeave;
		bool sound = mode == ScenePicture || mode == SceneLeave;
		if (obj->getSceneVolumes().contains(scene))
			sound = false; /* it has a volume there */
		part(src, picture, sound, ms);
	}
}

void Mediaboard::part(obs_source_t *src, bool picture, bool sound, int ms)
{
	MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
	if (!obj || (!picture && !sound))
		return;
	const bool seen = !isAudioFile(obj->getPath()), heard = hasSound(obj);
	if ((!seen || picture) && (!heard || sound)) {
		/* Nothing of it stays. */
		endRunAt(obj->getUUID());
		pendingStarts.erase(src);
		startFade(src, 0.0, ms, true);
		return;
	}
	Parted &p = parted[src];
	if (!p.picture && !p.sound)
		p = {picture, sound, QDateTime::currentMSecsSinceEpoch(), ms};
	for (GroupRun &run : groupRuns)
		if (run.uuid == obj->getUUID())
			run.parted = picture ? SceneSound : ScenePicture;
}

void Mediaboard::applyGain(obs_source_t *src)
{
	const TabSettings &tab = cfgFor(src);
	auto it = gainFactor.find(src);
	double factor = it == gainFactor.end() ? 1.0 : it->second;
	/* Crossfade: equal power, so the level does not dip in the middle. */
	double audio = tab.crossfades() ? std::sin(std::clamp(factor, 0.0, 1.0) * 1.57079632679) : factor;
	if (!isStillSource(src))
		setSourceGain(src, (float)(levelNow(src) * audio * partLeft(src, false)));

	/* Pictures and videos fade visually too. */
	QString path = pathForSource(src);
	if (!path.isEmpty() && !isAudioFile(path))
		setFadeOpacity(src, (opaqueUnder.count(src) ? 1.0 : factor) * partLeft(src, true));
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
	seeks.erase(src);
	glides.erase(src);
	parted.erase(src);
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

	/* Stopped, or replaced by something else: its group stops there. When
	 * the group goes on by itself, it is already at the next one. */
	endRunAt(uuidForSource(src));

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
		/* It stops a little later: silent until its next start, or the
		 * end of a fade would be heard at full volume. */
		gainFactor[src] = 0.0;
		applyGain(src);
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

	routeListen(now);
	auto bypass = [this](bool on) {
		for (auto &st : strips)
			BoardOutput::setBypass(st.second->source, on);
	};
	if (shownScene) /* on air as a normal scene */
		bypass(sceneInProgram(shownScene));
	else
		bypass(false);

	tickGroups(now);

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
			if (timeOf(src) > limit) {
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
		int64_t time = timeOf(src);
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

	/* The media that were replaced leave when the new one can be seen (or
	 * heard): the scene must not show between them. */
	for (auto it = replaces.begin(); it != replaces.end();) {
		obs_source_t *src = it->first;
		if (isOwnSource(src) && !hasPicture(src)) {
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
			if (cfgFor(src).crossfades() && isOwnSource(src) && isOpaqueVideo(pathForSource(src)) &&
			    isOpaqueVideo(pathForSource(old))) {
				opaqueUnder.insert(src);
				applyGain(src);
			}
			toFade.push_back(old);
		}
	}
	for (obs_source_t *old : toFade)
		requestStop(old, false);

	/* Last picture kept for the next media of a group, that never came. */
	for (obs_source_t *src : std::set<obs_source_t *>(keepers)) {
		bool awaited = std::any_of(replaces.begin(), replaces.end(), [src](const auto &r) {
			return std::find(r.second.begin(), r.second.end(), src) != r.second.end();
		});
		QString uuid = uuidForSource(src);
		awaited = awaited || std::any_of(groupRuns.begin(), groupRuns.end(),
						 [&](const GroupRun &run) { return run.uuid == uuid; });
		if (!awaited && obs_source_media_get_state(src) == OBS_MEDIA_STATE_ENDED)
			hardStop(src);
	}

	/* Trim end, loops inside the trimmed part, fade out before the end. */
	for (obs_source_t *src : activeSources()) {
		if (pendingStarts.count(src) || obs_source_media_get_state(src) != OBS_MEDIA_STATE_PLAYING)
			continue;

		MediaObj *obj = MediaObj::findByUUID(uuidForSource(src));
		if (!obj)
			continue;

		int64_t time = timeOf(src);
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

	/* Volumes and pictures that follow a change of scene */
	for (auto it = glides.begin(); it != glides.end();) {
		obs_source_t *src = it->first;
		const bool done = now - it->second.start >= it->second.ms;
		it = done || !isOwnSource(src) ? glides.erase(it) : std::next(it);
		if (isOwnSource(src))
			applyGain(src);
		if (QListWidgetItem *item = findItem(MediaObj::findByUUID(uuidForSource(src))))
			item->setData(MediaRenameDelegate::LevelRole, levelNow(src));
	}
	for (auto &p : parted)
		if (now - p.second.start < p.second.ms + 100 && isOwnSource(p.first))
			applyGain(p.first);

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
	bool busy = !groupRuns.isEmpty() || !pendingStarts.empty() || !replaces.empty() || !fades.empty() ||
		    !glides.empty() || !parted.empty() || !activeSources().empty();
	if (!busy && engineTimer.interval() != IdleMs)
		engineTimer.setInterval(IdleMs);
	else if (busy)
		wake();
}

void Mediaboard::openFilters()
{
	if (strip())
		obs_frontend_open_source_filters(strip());
}

void Mediaboard::updateProgress()
{
	updateSeekBar();
	/* Release voices that finished playing. */
	for (size_t i = voices.size(); i-- > 0;) {
		obs_media_state state = obs_source_media_get_state(voices[i].source);
		if (keepers.count(voices[i].source.Get()))
			continue; /* see engineTick */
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
		int64_t time = shownTime(src);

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
		if (isGroupItem(item))
			continue;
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

		QVariant cue;
		if (it == playing.end() && cues.contains(uuid)) {
			MediaObj *o = MediaObj::findByUUID(uuid);
			int64_t from = o ? o->getTrimStart() : 0, to = o ? lengthCache.value(o->getPath()).length : 0;
			if (o && o->getTrimEnd() > 0)
				to = std::min(to, o->getTrimEnd());
			if (to > from)
				cue = std::clamp((double)(startPoint(o) - from) / (double)(to - from), 0.0, 1.0);
		}
		if (item->data(MediaRenameDelegate::CueRole) != cue)
			item->setData(MediaRenameDelegate::CueRole, cue);
		showLevel(item);
	}

	updateGroupRows();
	updateTabMarks();

	if (strips.empty() && !unused())
		syncStrips();

	int count = (int)playing.size();
	if (count == 0 && progressTimer.interval() != IdleMs)
		progressTimer.setInterval(IdleMs);
	bool several = count >= 2;
	bool excludedNow = outputExcluded || (count == 0 && excludedOn(currentTab, sceneNow));
	/* A narrow dock keeps play and stop. */
	const bool showCount = several && toolbarRoom({countAction, spacerAction, timeAction}) >= 50;
	if (countAction->isVisible() != showCount)
		countAction->setVisible(showCount);
	if (several && countLabel->text() != QString::number(count)) {
		countLabel->setText(QString::number(count));
		counter->setToolTip(QTStr("SoundsPlaying").arg(count) + "\n" + QTStr("StopAll"));
	}
	if (excludedNow) {
		const QString full = QTStr("ExcludedHere");
		const int room = toolbarRoom({playingLabelAction, spacerAction}) - 20;
		QFontMetrics fm(playingLabel->font());
		const QString text = fm.horizontalAdvance(full) + 8 <= room ? full
				     : fm.horizontalAdvance(QTStr("ExcludedShort")) + 8 <= room
					     ? QTStr("ExcludedShort")
					     : QString::fromUtf8("\u2298");
		if (playingLabel->text() != text)
			playingLabel->setText(text);
		if (playingLabel->toolTip() != full)
			playingLabel->setToolTip(full);
	}

	if (playingLabelAction->isVisible() != excludedNow)
		playingLabelAction->setVisible(excludedNow);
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

	addTabHeading(gearMenu);
	fillAddMenu(gearMenu->addMenu(QTStr("Add")));
	addListenMenu(gearMenu);

	/* Playback */
	QMenu *playMenu = gearMenu->addMenu(QTStr("Playback"));
	playMenu->setToolTipsVisible(true);
	playMenu->addAction(QTStr("StopAll"), this, &Mediaboard::stopAll);
	playMenu->addSeparator();
	addFadesMenu(playMenu, {}, QTStr("FadesDefault"), true);
	playMenu->addSeparator();
	playMenu->addAction(QTStr("SceneSwitch"))->setEnabled(false);
	addMenuChoice(playMenu, sceneSwitchTexts(), cfg().sceneSwitch, [this](int i) { cfg().sceneSwitch = i; });
	playMenu->addSeparator();
	playMenu->addAction(QTStr("WhenMediaStarts"))->setEnabled(false);
	auto modes = addMenuChoice(playMenu, {QTStr("AllowOverlap"), QTStr("PlayModeSingle")},
				   cfg().allowOverlap ? 0 : 1, [this](int i) {
					   cfg().allowOverlap = i == 0;
					   applyStacking();
				   });
	modes[0]->setToolTip(QTStr("AllowOverlap.Tip"));
	modes[1]->setToolTip(QTStr("PlayModeSingle.Tip"));

	/* Pictures and videos shown together: which one is in front. */
	QCheckBox *stack = addMenuBox(
		playMenu, QTStr("StackByList"), cfg().stackByList,
		[this](bool checked) {
			cfg().stackByList = checked;
			applyStacking();
		},
		QTStr("StackByList.Tip"));
	stack->setEnabled(cfg().allowOverlap); /* one at a time: nothing to order */
	connect(modes[0], &QCheckBox::toggled, stack, &QWidget::setEnabled);

	if (tabs.size() > 1) {
		playMenu->addSeparator();
		playMenu->addAction(QTStr("TabOrder"))->setEnabled(false);
		addMenuChoice(playMenu, {QTStr("TabOrder.First"), QTStr("TabOrder.Last")}, lastTabFront ? 1 : 0,
			      [this](int i) {
				      lastTabFront = i == 1;
				      applyStacking();
			      });
	}

	playMenu->addSeparator();
	playMenu->addAction(QTStr("WhenClicked"))->setEnabled(false);
	auto clicks = addMenuChoice(playMenu, {QTStr("ClickPlay"), QTStr("ClickSelectMode")},
				    cfg().clickSelectMode ? 1 : 0, [this](int i) { cfg().clickSelectMode = i == 1; });
	playMenu->addSeparator();
	playMenu->addAction(QTStr("DoubleClick"))->setEnabled(false);
	auto doubles = addMenuChoice(
		playMenu, {QTStr("DoubleClickToggle"), QTStr("DoubleClickPause"), QTStr("DoubleClickNothing")},
		!cfg().doubleClickToggle ? 2
		: cfg().doubleClickPause ? 1
					 : 0,
		[this](int i) {
			cfg().doubleClickToggle = i != 2;
			cfg().doubleClickPause = i == 1;
		});
	/* With a plain click = play, a double click would play + stop. */
	auto enableDoubles = [doubles](bool selectOnly) {
		for (QCheckBox *box : doubles) {
			box->setEnabled(selectOnly);
			box->setToolTip(selectOnly ? QString() : QTStr("DoubleClick.Tip"));
		}
	};
	enableDoubles(cfg().clickSelectMode);
	connect(clicks[1], &QCheckBox::toggled, this, enableDoubles);

	addSortMenu(gearMenu, nullptr);

	/* Where it plays */
	for (bool inc : {false, true}) {
		QMenu *sub = gearMenu->addMenu(QTStr(inc ? "IncludeScenes" : "ExcludeScenes"));
		auto scenes = [this, inc]() -> std::set<std::string> & {
			return inc ? cfg().includeScenes : cfg().excludeScenes;
		};
		addSceneChecklist(
			sub, [scenes](const std::string &n) { return scenes().count(n) > 0; },
			[this, scenes](const std::string &n, bool on) {
				if (on)
					scenes().insert(n);
				else
					scenes().erase(n);
				applyOutput();
				updateProgress();
			});
	}
	gearMenu->addSeparator();

	/* This mediaboard */
	QMenu *boardMenu = gearMenu->addMenu(QTStr("Mediaboard"));
	boardMenu->addAction(QTStr("RenameBoard") + "...", this, &Mediaboard::renameBoard);
	boardMenu->addAction(QTStr("AddBoard") + "...", this, []() { addBoardInteractive(); });
	boardMenu->addSeparator();
	boardMenu->addAction(QTStr("ExportBoard") + "...", this, [this]() { exportBoard(); });
	boardMenu->addAction(QTStr("ImportBoard") + "...", this, &Mediaboard::importBoard);
	boardMenu->addSeparator();
	boardMenu->addAction(QTStr("DeleteBoard") + "...", this, &Mediaboard::deleteBoard, Qt::QueuedConnection);

	gearMenu->addAction(QTStr("AudioFilters") + "...", this, &Mediaboard::openFilters)
		->setEnabled(!obs_obj_invalid(source));
	addBoardVolume(gearMenu);
	MenuGuard::watch(gearMenu);
}

/* The button next to the volume */
void Mediaboard::buildDisplayMenu()
{
	displayMenu->clear();
	displayMenu->setToolTipsVisible(true);
	addTabHeading(displayMenu);
	auto looks = addMenuChoice(displayMenu, {MainStr("List"), QTStr("Grid"), QTStr("Filmstrip")},
				   cfg().grid        ? 1
				   : cfg().filmstrip ? 2
						     : 0,
				   [this](int i) {
					   cfg().grid = i == 1;
					   cfg().filmstrip = i == 2;
					   applyLook();
				   });
	looks[2]->setToolTip(QTStr("Filmstrip.Tip"));
	addSizeSlider(displayMenu, looks);
	displayMenu->addSeparator();
	QCheckBox *full = addMenuBox(displayMenu, QTStr("StripFull"), cfg().stripFull, [this](bool on) {
		cfg().stripFull = on;
		applyLook();
	});
	QCheckBox *names = addMenuBox(displayMenu, QTStr("StripNames"), cfg().stripNames, [this, full](bool on) {
		cfg().stripNames = on;
		if (!on) { /* both in one go: never an empty line */
			cfg().stripFull = true;
			QSignalBlocker block(full);
			full->setChecked(true);
		}
		applyLook();
	});
	/* For the filmstrip only. The line under it is for the names: without
	 * them, always the full height. */
	auto link = [full, names, strip = looks[2]]() {
		full->setEnabled(strip->isChecked() && names->isChecked());
		names->setEnabled(strip->isChecked());
	};
	link();
	for (QCheckBox *box : {full, names, looks[2]})
		connect(box, &QCheckBox::toggled, full, link);
	displayMenu->addSeparator();
	addMenuBox(
		displayMenu, QTStr("HideCovers"), cfg().hideCovers,
		[this](bool checked) {
			cfg().hideCovers = checked;
			applyCoverFilter();
		},
		QTStr("HideCovers.Tip"));
	addMenuBox(displayMenu, QTStr("HideExtensions"), cfg().hideExtensions, [this](bool checked) {
		cfg().hideExtensions = checked;
		ui->list->SetHideExtensions(checked);
	});
	displayMenu->addSeparator();
	addShowSceneAction(displayMenu);
	MenuGuard::watch(displayMenu);
}

/* The height of the filmstrips, or the width of the pads. */
void Mediaboard::addSizeSlider(QMenu *menu, const std::vector<QCheckBox *> &looks)
{
	QWidget *line = new QWidget(menu);
	QHBoxLayout *layout = new QHBoxLayout(line);
	layout->setContentsMargins(12, 4, 12, 4); /* like the boxes above */
	layout->setSpacing(8);
	QLabel *label = new QLabel(QTStr("DisplaySize"), line);
	QSlider *slider = new QSlider(Qt::Horizontal, line);
	slider->setMinimumWidth(130);
	slider->setRange(0, 100);
	layout->addWidget(label);
	layout->addWidget(slider, 1);
	auto bounds = [this]() {
		return cfg().grid ? QPair<double, double>(SceneTree::MinPad, SceneTree::MaxPad)
				  : QPair<double, double>(SceneTree::MinStrip, SceneTree::MaxStrip);
	};
	/* By ratio: as fine for the small sizes as for the large ones. */
	auto show = [this, slider, label, line, bounds]() {
		QSignalBlocker block(slider);
		auto [least, most] = bounds();
		double size = std::clamp<double>(cfg().grid ? cfg().padWidth : cfg().stripHeight, least, most);
		slider->setValue((int)std::lround(100 * std::log(size / least) / std::log(most / least)));
		line->setEnabled(cfg().grid || cfg().filmstrip);
		label->setEnabled(line->isEnabled());
	};
	show();
	for (QCheckBox *box : looks)
		connect(box, &QCheckBox::toggled, slider, [show](bool on) {
			if (on)
				show();
		});
	connect(slider, &QSlider::valueChanged, this, [this, bounds](int value) {
		auto [least, most] = bounds();
		int size = (int)std::lround(least * std::pow(most / least, value / 100.0));
		(cfg().grid ? cfg().padWidth : cfg().stripHeight) = size;
		applyLook();
	});
	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(line);
	menu->addAction(action);
}

void Mediaboard::applyLook()
{
	ui->list->SetHideExtensions(cfg().hideExtensions);
	ui->list->SetSizes(cfg().stripHeight, cfg().padWidth);
	ui->list->SetLine(cfg().stripFull, cfg().stripNames);
	ui->list->SetStripMode(cfg().filmstrip);
	if (ui->list->GetGridMode() != cfg().grid)
		ui->list->SetGridMode(cfg().grid);
}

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

/* The fader of the tab in the Audio Mixer. */
void Mediaboard::addBoardVolume(QMenu *menu)
{
	if (!strip())
		return;
	QString name = tabs.size() > 1 ? tabName() : boardName;
	name = name.size() > 24 ? name.left(23) + QString(QChar(0x2026)) : name;
	addLevelWidget(menu, QTStr("BoardVolume").arg(name), 1.0, obs_source_get_volume(strip()),
		       [this](double v) { obs_source_set_volume(strip(), (float)v); });
}

/* ---------- Monitoring ---------- */

bool Mediaboard::monitorsObs(obs_source_t *src)
{
	return src && BoardOutput::monitored(src);
}

bool Mediaboard::monitoring()
{
	return cfg().listen;
}

void Mediaboard::runOutputs(Strip &st, obs_source_t *src, const QList<DeviceOutput::Device> &wanted, qint64 now)
{
	auto &list = st.outputs;
	list.erase(std::remove_if(list.begin(), list.end(),
				  [&](const auto &l) {
					  return std::none_of(wanted.begin(), wanted.end(),
							      [&](const auto &d) { return d.id == l->id; });
				  }),
		   list.end());
	for (const DeviceOutput::Device &d : wanted) {
		if (std::any_of(list.begin(), list.end(), [&](const auto &l) { return l->id == d.id; }))
			continue;
		auto l = std::make_unique<Listener>();
		l->id = d.id;
		l->name = d.name;
		list.push_back(std::move(l));
	}
	for (auto &l : list) {
		if (!l->output.running()) {
			/* Unplugged, or not there yet: look again every few seconds. */
			if (now < l->retryAt)
				continue;
			l->retryAt = now + 5000;
			l->output.start(l->id, l->name);
		}
		l->output.setSources({src});
	}
}

/* Puts in place what the tabs ask for. */
void Mediaboard::routeListen(qint64 now)
{
	for (auto &entry : strips) {
		Strip &st = *entry.second;
		obs_source_t *src = st.source;
		TabSettings &t = tabSettings[entry.first];
		if (obs_obj_invalid(src))
			continue;
		/* The button of the Audio Mixer turns the monitoring on and off; the
		 * outputs that were chosen stay. With outputs of the computer, that
		 * button is always off in OBS: each click on it changes the state. */
		if (monitorsObs(src) != st.knownMonitored)
			t.listen = t.outputs.isEmpty() ? monitorsObs(src) : !t.listen;
		if (listenSends(src) != st.knownSent)
			t.listenSend = listenSends(src);

		bool obs = t.listen && t.outputs.isEmpty();
		if (obs != monitorsObs(src))
			BoardOutput::setMonitored(src, obs);
		if (t.listenSend != listenSends(src))
			setListenSends(src, t);
		st.knownMonitored = monitorsObs(src);
		st.knownSent = listenSends(src);
		runOutputs(st, src, t.listen ? t.outputs : QList<DeviceOutput::Device>(), now);
	}
}

void Mediaboard::routeNow()
{
	routeListen(QDateTime::currentMSecsSinceEpoch());
	updateToolbarIcons();
	updateTabMarks();
}

/* Either the monitoring device of OBS, or outputs of the computer: both have
 * their own delay, and would be heard twice. The choice is kept while the
 * monitoring is off, and choosing doesn't turn it on. */
void Mediaboard::setMonitoring(bool on)
{
	TabSettings &tab = cfg();
	if (on && tab.outputs.isEmpty())
		tab.listenObs = true;
	tab.listen = on;
	routeNow();
}

void Mediaboard::chooseObsOutput(bool chosen)
{
	TabSettings &tab = cfg();
	bool on = tab.listen;
	tab.listenObs = chosen;
	if (chosen)
		tab.outputs.clear();
	setMonitoring(on && chosen);
}

void Mediaboard::chooseOutput(const DeviceOutput::Device &device, bool chosen)
{
	TabSettings &tab = cfg();
	bool on = tab.listen;
	auto same = [&](const DeviceOutput::Device &d) {
		return d.id == device.id || d.name == device.name;
	};
	tab.outputs.removeIf(same);
	if (chosen) {
		tab.outputs << device;
		std::sort(tab.outputs.begin(), tab.outputs.end(),
			  [](const auto &a, const auto &b) { return a.id < b.id; });
		tab.listenObs = false;
	}
	setMonitoring(on && !tab.outputs.isEmpty());
}

/* Not sent out: taken off all the tracks. */
void Mediaboard::setListenSends(obs_source_t *src, TabSettings &t)
{
	uint32_t mixers = obs_source_get_audio_mixers(src);
	if (!t.listenSend) {
		if (mixers)
			t.listenMixers = mixers;
		obs_source_set_audio_mixers(src, 0);
		return;
	}
	if (!mixers)
		obs_source_set_audio_mixers(src, t.listenMixers ? t.listenMixers : 0x3F);
	if (BoardOutput::monitorOnly(src))
		BoardOutput::setMonitored(src, true);
}

bool Mediaboard::listenSends(obs_source_t *src)
{
	return !src || (obs_source_get_audio_mixers(src) != 0 && !BoardOutput::monitorOnly(src));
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
		addTabHeading(menu);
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
			const QList<DeviceOutput::Device> outputs = cfg().outputs;
			bool obs = outputs.isEmpty() && cfg().listenObs;
			set(boxes->on, monitoring(), true);
			set(boxes->obs, obs, outputs.isEmpty());
			for (auto &o : boxes->outputs) {
				bool chosen = std::any_of(outputs.begin(), outputs.end(), [&](const auto &d) {
					return d.id == o.first.id || d.name == o.first.name;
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
		for (const DeviceOutput::Device &d : cfg().outputs)
			if (!known.contains(d.id) && !known.contains(d.name))
				rows << std::make_pair(d, QTStr("ListenMissing").arg(d.name));
		for (const auto &row : rows) {
			DeviceOutput::Device d = row.first;
			boxes->outputs.emplace_back(d, box(row.second, false, [this, d, refresh](bool on) {
							    chooseOutput(d, on);
							    refresh();
						    }));
		}
		refresh();
		menu->addSeparator();
		QCheckBox *send = box(QTStr("ListenSend"), cfg().listenSend, [this](bool on) {
			cfg().listenSend = on;
			routeNow();
		});
		send->setToolTip(QTStr("ListenSend.Tip"));
	});
}

/* ---------- Groups linked to a folder ---------- */

/* Adds the files of the folder that the group doesn't have. With onlyNew,
 * files that were already seen are left out, so a media removed from the
 * board doesn't come back by itself. Nothing is ever removed. */
void Mediaboard::refreshFolder(QListWidgetItem *header, bool onlyNew)
{
	const QString folder = header->data(FolderRole).toString(), group = header->text();
	if (folder.isEmpty())
		return;
	auto files = std::make_shared<QList<FolderFile>>();
	FileJobs::post(
		this,
		[folder, files]() {
			QDir dir(folder);
			for (const QFileInfo &fi :
			     dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase))
				if (isSupportedFile(fi.fileName()))
					files->append({fi.fileName(), fi.absoluteFilePath(), fi.size()});
		},
		[this, folder, group, files, onlyNew]() {
			/* The list can have changed meanwhile. */
			QListWidgetItem *now = findGroup(group);
			if (now && now->data(FolderRole).toString() == folder && !files->isEmpty())
				addFromFolder(now, *files, onlyNew);
		});
}

void Mediaboard::addFromFolder(QListWidgetItem *header, const QList<FolderFile> &found, bool onlyNew)
{
	QStringList known = header->data(FolderKnownRole).toStringList();
	QSet<QString> present;
	for (const QString &u : groupUuids(header))
		if (MediaObj *o = MediaObj::findByUUID(u))
			present.insert(QFileInfo(o->getPath()).absoluteFilePath());

	QStringList files;
	for (const FolderFile &file : found) {
		const QString &path = file.path;
		if (onlyNew && known.contains(file.name))
			continue;
		if (onlyNew) {
			/* Still being copied: wait until its size settles. */
			auto size = folderSizes.find(path);
			if (file.size == 0 || size == folderSizes.end() || *size != file.size) {
				folderSizes[path] = file.size;
				folderTimer.start();
				continue;
			}
			folderSizes.erase(size);
		}
		if (!known.contains(file.name))
			known << file.name;
		if (!present.contains(path))
			files << path;
	}
	header->setData(FolderKnownRole, known);
	if (files.isEmpty())
		return;

	QListWidgetItem *current = ui->list->currentItem();
	QList<QListWidgetItem *> selected = ui->list->selectedItems();
	{
		QSignalBlocker block(ui->list);
		bool loading = loadingMedia;
		loadingMedia = addingFolder = true; /* added at the end, then moved to the group */
		for (const QString &path : files) {
			MediaObj *obj = add(QFileInfo(path).fileName(), path);
			if (QListWidgetItem *it = findItem(obj))
				it->setData(MediaRenameDelegate::MemberRole, header->text());
		}
		loadingMedia = loading;
		addingFolder = false;
		ui->list->clearSelection();
		ui->list->setCurrentItem(current, QItemSelectionModel::NoUpdate);
		for (QListWidgetItem *it : selected)
			it->setSelected(true);
	}
	normalizeGroups();
	applyGroupVisibility();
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
		if (isGroupItem(it) && it->data(FolderAutoRole).toBool() && !path.isEmpty())
			wanted << path;
	}
	auto there = std::make_shared<QStringList>();
	FileJobs::post(
		this,
		[wanted, there]() {
			for (const QString &path : wanted)
				if (QDir(path).exists())
					*there << path;
		},
		[this, there]() { watchOnly(*there); });
}

void Mediaboard::watchOnly(const QStringList &wanted)
{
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
	normalizeGroups();
	ui->list->scrollToItem(header);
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

/* What the list looks like now: lines, a filmstrip, or pads. */
static QIcon displayIcon(int look, const QColor &color)
{
	QPixmap pixmap(64, 64);
	pixmap.fill(Qt::transparent);
	QPainter p(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.scale(4.0, 4.0);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	if (look == 0) {
		for (double y : {3.0, 7.2, 11.4})
			p.drawRoundedRect(QRectF(2, y, 12, 1.8), 0.9, 0.9);
	} else if (look == 1) {
		QPainterPath film;
		film.setFillRule(Qt::OddEvenFill);
		film.addRoundedRect(QRectF(1.5, 3, 13, 10), 1.2, 1.2);
		for (double x : {3.0, 6.9, 10.8}) {
			film.addRect(QRectF(x, 4.2, 2.2, 1.3));
			film.addRect(QRectF(x, 10.5, 2.2, 1.3));
		}
		p.drawPath(film);
	} else {
		for (double x : {2.2, 8.6})
			for (double y : {2.2, 8.6})
				p.drawRoundedRect(QRectF(x, y, 5.2, 5.2), 1, 1);
	}
	p.end();
	return QIcon(pixmap);
}

enum class Transport { Play, Pause, Stop };

static QIcon transportIcon(Transport what, const QColor &color)
{
	/* The same icons as in OBS. */
	QString name = what == Transport::Play ? "play" : what == Transport::Pause ? "pause" : "stop";
	QString file = QString("theme:%1/media/media_%2.svg").arg(color.lightness() > 127 ? "Dark" : "Light", name);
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
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	if (what == Transport::Play) {
		p.drawPolygon(QPolygonF({{3.0, 1.5}, {14.0, 8.0}, {3.0, 14.5}}));
	} else if (what == Transport::Pause) {
		p.drawRoundedRect(QRectF(2, 1, 5, 14), 1, 1);
		p.drawRoundedRect(QRectF(9, 1, 5, 14), 1, 1);
	} else {
		p.drawRoundedRect(QRectF(2, 2, 12, 12), 1.5, 1.5);
	}
	p.end();
	return QIcon(pixmap);
}

void Mediaboard::updateTransport()
{
	if (!stopAction || !countIcon)
		return;
	QListWidgetItem *item = ui->list->currentItem();
	const bool running = item && item->data(MediaRenameDelegate::ProgressRole).isValid();
	const bool paused = running && item->data(MediaRenameDelegate::PausedRole).toBool();
	bool canPlay = item && !running;
	if (running)
		canPlay = isGroupItem(item) ||
			  !isStillSource(sourceForUuid(item->data(Qt::UserRole).toString())); /* no pause */
	else if (item && isGroupItem(item))
		canPlay = !item->data(MediaRenameDelegate::StillRole).toBool();

	const bool pause = running && !paused && canPlay;
	const QColor color = ui->list->palette().color(QPalette::Text);
	const bool stopsAll = counter->underMouse();
	const int state = (int)(color.rgb() & 0xFFFFFF) << 2 | (stopsAll ? 2 : 0) | (pause ? 1 : 0);
	if (state != transportState) {
		transportState = state;
		playPauseAction->setIcon(transportIcon(pause ? Transport::Pause : Transport::Play, color));
		stopAction->setIcon(transportIcon(Transport::Stop, color));
		countIcon->setPixmap(transportIcon(stopsAll ? Transport::Stop : Transport::Play, color).pixmap(12, 12));
	}
	if (playPauseAction->isEnabled() != canPlay)
		playPauseAction->setEnabled(canPlay);
	/* Stop can always be pressed, even when nothing plays: it is how one
	 * makes sure that the media is stopped. */
	if (!stopAction->isEnabled())
		stopAction->setEnabled(true);

	const QString name = item ? item->text() + "\n" : QString();
	const QString playTip = name + (running ? QTStr("HotkeyPause") : MainStr("ContextBar.MediaControls.PlayMedia"));
	if (playPauseAction->toolTip() != playTip)
		playPauseAction->setToolTip(playTip);
	if (stopAction->toolTip() != name + QTStr("HotkeyStop"))
		stopAction->setToolTip(name + QTStr("HotkeyStop"));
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
	std::tie(displayAction, displayMenu) = button(QTStr("Display"));
	connect(displayMenu, &QMenu::aboutToShow, this, &Mediaboard::buildDisplayMenu);

	for (QAction *a : {ui->actionAdd, ui->actionRemove, ui->actionEdit, listenAction, volumeAction, displayAction})
		rightClick(a);
	connect(menu, &QMenu::aboutToShow, this, [this, menu]() {
		menu->clear();
		if (!strip())
			return;
		menu->addAction(QTStr("BoardVolume").arg(title()).replace("&", "&&"))->setEnabled(false);
		addLevelWidget(menu, QString(), 1.0, obs_source_get_volume(strip()),
			       [this](double v) { obs_source_set_volume(strip(), (float)v); });
		addMenuBox(menu, MainStr("Mute"), boardMuted(), [this](bool on) { setBoardMuted(on); });
	});
}

void Mediaboard::setVolumes(const QStringList &uuids, int percent)
{
	for (const QString &u : uuids)
		setLevel(MediaObj::findByUUID(u), percent / 100.0);
}

/* ---------- Settings of the tabs ---------- */

int Mediaboard::tabIndex(const QString &id)
{
	int i = 0;
	while (i < tabs.size() && tabs[i].id != id)
		i++;
	return i;
}

QString Mediaboard::tabName()
{
	return tabs.value(tabIndex(currentTab)).name;
}

/* The tab of a media; the shown one for a media that just left the list. */
QString Mediaboard::tabOf(const QString &uuid)
{
	if (!uuid.isEmpty())
		for (int i = 0; i < ui->list->count(); i++)
			if (ui->list->item(i)->data(Qt::UserRole).toString() == uuid)
				return ui->list->item(i)->data(TabRole).toString();
	return currentTab;
}

QStringList Mediaboard::tabUuids()
{
	QStringList out;
	for (const QString &uuid : allMediaUuids())
		if (tabOf(uuid) == currentTab)
			out << uuid;
	return out;
}

bool Mediaboard::excludedOn(const QString &tab, const QString &scene)
{
	const TabSettings &t = tabSettings[tab];
	std::string name = scene.toStdString();
	if (name.empty())
		return false;
	return t.excludeScenes.count(name) > 0 || (!t.includeScenes.empty() && !t.includeScenes.count(name));
}

void Mediaboard::applyGains()
{
	for (obs_source_t *src : activeSources())
		applyGain(src);
}

/* Which tab the settings below are for. */
void Mediaboard::addTabHeading(QMenu *menu)
{
	if (tabs.size() > 1)
		menu->addAction(QTStr("TabSettings").arg(tabName()).replace("&", "&&"))->setEnabled(false);
}

/* forUndo: without what is not undone (monitoring, mute, sorting). */
void Mediaboard::writeTab(obs_data_t *data, const TabSettings &t, bool forUndo)
{
	obs_data_set_bool(data, "allow_overlap", t.allowOverlap);
	obs_data_set_bool(data, "stack_by_list", t.stackByList);
	obs_data_set_bool(data, "auto_crossfade", t.autoCrossfade);
	obs_data_set_int(data, "crossfade_ms", t.crossfadeMs);
	obs_data_set_int(data, "scene_switch", t.sceneSwitch);
	obs_data_set_bool(data, "link_fades", t.linkFades);
	obs_data_set_int(data, "fade_in_ms", t.fadeInMs);
	obs_data_set_int(data, "fade_out_ms", t.fadeOutMs);
	obs_data_set_bool(data, "click_select_mode", t.clickSelectMode);
	obs_data_set_bool(data, "double_click_toggle", t.doubleClickToggle);
	obs_data_set_bool(data, "double_click_pause", t.doubleClickPause);
	obs_data_set_bool(data, "hide_covers", t.hideCovers);
	obs_data_set_bool(data, "hide_extensions", t.hideExtensions);
	obs_data_set_bool(data, "grid_mode", t.grid);
	obs_data_set_bool(data, "filmstrip", t.filmstrip);
	obs_data_set_bool(data, "strip_full", t.stripFull);
	obs_data_set_bool(data, "strip_names", t.stripNames);
	for (bool include : {false, true}) {
		OBSDataArrayAutoRelease list = obs_data_array_create();
		for (const std::string &name : include ? t.includeScenes : t.excludeScenes) {
			OBSDataAutoRelease d = obs_data_create();
			obs_data_set_string(d, "name", name.c_str());
			obs_data_array_push_back(list, d);
		}
		obs_data_set_array(data, include ? "include_scenes" : "exclude_scenes", list);
	}
	if (forUndo)
		return;
	obs_data_set_int(data, "strip_height", t.stripHeight);
	obs_data_set_int(data, "pad_width", t.padWidth);
	obs_data_set_int(data, "sort", t.sort);
	obs_data_set_bool(data, "listen", t.listen);
	obs_data_set_int(data, "listen_mixers", t.listenMixers);
	obs_data_set_bool(data, "listen_send", t.listenSend);
	obs_data_set_bool(data, "monitor_obs", t.listenObs);
	OBSDataArrayAutoRelease outputs = obs_data_array_create();
	for (const DeviceOutput::Device &o : t.outputs) {
		OBSDataAutoRelease d = obs_data_create();
		obs_data_set_string(d, "id", QT_TO_UTF8(o.id));
		obs_data_set_string(d, "name", QT_TO_UTF8(o.name));
		obs_data_array_push_back(outputs, d);
	}
	obs_data_set_array(data, "monitor_devices", outputs);
}

/* What is not in the data stays as it is. */
void Mediaboard::readTab(obs_data_t *data, TabSettings &t)
{
	auto has = [data](const char *key) {
		return obs_data_has_user_value(data, key) || obs_data_has_default_value(data, key);
	};
	auto flag = [&](const char *key, bool &value) {
		if (has(key))
			value = obs_data_get_bool(data, key);
	};
	auto number = [&](const char *key, int &value) {
		if (has(key))
			value = (int)obs_data_get_int(data, key);
	};
	flag("allow_overlap", t.allowOverlap);
	flag("stack_by_list", t.stackByList);
	flag("auto_crossfade", t.autoCrossfade);
	number("crossfade_ms", t.crossfadeMs);
	number("scene_switch", t.sceneSwitch);
	t.sceneSwitch = std::clamp<int>(t.sceneSwitch, SceneKeep, SceneLeave);
	flag("link_fades", t.linkFades);
	number("fade_in_ms", t.fadeInMs);
	number("fade_out_ms", t.fadeOutMs);
	flag("click_select_mode", t.clickSelectMode);
	flag("double_click_toggle", t.doubleClickToggle);
	flag("double_click_pause", t.doubleClickPause);
	flag("hide_covers", t.hideCovers);
	flag("hide_extensions", t.hideExtensions);
	flag("grid_mode", t.grid);
	flag("filmstrip", t.filmstrip);
	flag("strip_full", t.stripFull);
	flag("strip_names", t.stripNames);
	t.stripFull |= !t.stripNames;
	number("strip_height", t.stripHeight);
	number("pad_width", t.padWidth);
	for (bool include : {false, true}) {
		const char *key = include ? "include_scenes" : "exclude_scenes";
		if (!has(key))
			continue;
		std::set<std::string> &scenes = include ? t.includeScenes : t.excludeScenes;
		scenes.clear();
		OBSDataArrayAutoRelease list = obs_data_get_array(data, key);
		for (size_t i = 0; i < obs_data_array_count(list); i++) {
			OBSDataAutoRelease d = obs_data_array_item(list, i);
			scenes.insert(obs_data_get_string(d, "name"));
		}
	}
	number("sort", t.sort);
	t.sort = std::clamp(t.sort, -1, 2);
	flag("listen", t.listen);
	flag("listen_send", t.listenSend);
	if (has("listen_mixers"))
		t.listenMixers = (uint32_t)obs_data_get_int(data, "listen_mixers");
	flag("monitor_obs", t.listenObs);
	OBSDataAutoRelease mixer = obs_data_get_obj(data, "mixer");
	if (mixer)
		t.mixer = mixer.Get();
	if (has("monitor_devices")) {
		t.outputs.clear();
		OBSDataArrayAutoRelease list = obs_data_get_array(data, "monitor_devices");
		for (size_t i = 0; i < obs_data_array_count(list); i++) {
			OBSDataAutoRelease d = obs_data_array_item(list, i);
			t.outputs << DeviceOutput::Device{QT_UTF8(obs_data_get_string(d, "id")),
							  QT_UTF8(obs_data_get_string(d, "name"))};
		}
		std::sort(t.outputs.begin(), t.outputs.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
	}
}

/* A new tab is like a new board: with the settings chosen for those. */
Mediaboard::TabSettings Mediaboard::newTabSettings()
{
	TabSettings t;
	OBSDataAutoRelease d = PluginSettings::defaults();
	readTab(d, t);
	t.listen = obs_data_get_bool(d, "monitoring");
	return t;
}

/* The settings are in the data; what follows from them. */
void Mediaboard::applyTabs()
{
	applyLook();
	applyCoverFilter();
	applyGains();
	applyStacking();
	applyOutput();
	routeNow();
}

bool Mediaboard::boardMuted()
{
	return strip() && obs_source_muted(strip());
}

void Mediaboard::setBoardMuted(bool mute)
{
	if (strip())
		obs_source_set_muted(strip(), mute);
	updateToolbarIcons();
	updateTabMarks();
}

void Mediaboard::updateToolbarIcons()
{
	updateTransport();
	bool listening = monitoring();
	QList<QListWidgetItem *> rows = ui->list->selectedItems();
	bool group = rows.size() == 1 && rows.first() == ui->list->currentItem() && isGroupItem(rows.first());
	bool muted = boardMuted();
	QString tip = title() + "\n" + QTStr("VolumeTip");
	if (volumeAction->toolTip() != tip)
		volumeAction->setToolTip(tip);
	QColor color = ui->list->palette().color(QPalette::Text);
	const int look = cfg().grid ? 2 : cfg().filmstrip ? 1 : 0;
	int state = (int)(color.rgb() & 0xFFFFFF) << 3 | (muted ? 4 : 0) | (listening ? 1 : 0) | (group ? 2 : 0) |
		    look << 27;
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
	displayAction->setIcon(displayIcon(look, color));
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
		obs_data_set_string(row, "tab", QT_TO_UTF8(it->data(TabRole).toString()));
		if (isGroupItem(it)) {
			obs_data_set_string(row, "header", QT_TO_UTF8(it->text()));
			obs_data_set_string(row, "folder", QT_TO_UTF8(it->data(FolderRole).toString()));
			obs_data_set_bool(row, "folder_auto", it->data(FolderAutoRole).toBool());
			obs_data_set_bool(row, "loop", it->data(MediaRenameDelegate::LoopRole).toBool());
			obs_data_set_int(row, "image_seconds", it->data(ImageTimeRole).toInt());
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
	saveTabs(state, true);
	obs_data_set_string(state, "board", QT_TO_UTF8(dockId));
	return QByteArray(obs_data_get_json(state));
}

void Mediaboard::undoCallback(const char *data)
{
	OBSDataAutoRelease state = obs_data_create_from_json(data);
	/* A tab that went to another board: both, first the one that loses it. */
	OBSDataArrayAutoRelease both = obs_data_get_array(state, "boards");
	for (size_t i = 0; i < obs_data_array_count(both); i++) {
		OBSDataAutoRelease one = obs_data_array_item(both, i);
		undoCallback(obs_data_get_json(one));
	}
	QString id = QT_UTF8(obs_data_get_string(state, "board"));
	for (Mediaboard *b : boards) {
		if (b->dockId == id && !b->deleted) {
			b->restoreState(data);
			if (obs_data_get_bool(state, "board_leaves") && !b->boardId.isEmpty())
				QTimer::singleShot(0, b, [b]() { b->destroyBoard(); });
			return;
		}
	}
	/* It went away with its last tab. */
	QString name = QT_UTF8(obs_data_get_string(state, "board_name"));
	if (name.isEmpty() || !id.startsWith("MediaboardDock_"))
		return;
	if (Mediaboard *b = createBoard(id.mid(15), name)) {
		b->applyDefaults();
		b->createSource();
		b->restoreState(data);
		b->restorePlace();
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

	{
		OBSDataAutoRelease saved = obs_data_create();
		obs_data_apply(saved, state);
		obs_data_set_string(saved, "current_tab", QT_TO_UTF8(currentTab));
		obs_data_set_bool(saved, "last_tab_front", lastTabFront);
		loadTabs(saved, TabSettings(cfg()));
	}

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
				header->setData(TabRole, QT_UTF8(obs_data_get_string(row, "tab")));
				header->setData(MediaRenameDelegate::LoopRole, obs_data_get_bool(row, "loop"));
				header->setData(ImageTimeRole, (int)obs_data_get_int(row, "image_seconds"));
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
			it->setData(TabRole, QT_UTF8(obs_data_get_string(row, "tab")));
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
			if (MediaObj *obj = MediaObj::findByUUID(it.key())) {
				/* Right now: another board may take this media over. */
				obj->deleteLater();
				QCoreApplication::sendPostedEvents(obj, QEvent::DeferredDelete);
			}
		}
	}
	normalizeGroups();
	QListWidgetItem *now = ui->list->currentItem();
	if (!now || now->data(TabRole).toString() != currentTab)
		selectFirst();
	applyTabs();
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
	int key = group.isEmpty() ? cfg().sort : sortKeys.value(group, -1);
	if (key < 0)
		return -1;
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
			      (group.isEmpty() ? cfg().sort : sortKeys[group]) = i;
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
	/* Only what is in the shown tab, the others keep their places. */
	auto sortShown = [&](QList<QListWidgetItem *> &items) {
		QList<QListWidgetItem *> shown;
		for (QListWidgetItem *it : items)
			if (it->data(TabRole).toString() == currentTab)
				shown << it;
		shown = sorted(shown);
		for (QListWidgetItem *&it : items)
			if (it->data(TabRole).toString() == currentTab)
				it = shown.takeFirst();
	};
	for (auto it = members.begin(); it != members.end(); ++it)
		if (group.isEmpty() || it.key() == group)
			sortShown(it.value());
	if (group.isEmpty() && key == SortKey::Name)
		sortShown(headers);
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
	lengthTab = currentTab;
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
	/* Started from a hotkey or a remote command: the tab stays. */
	if (item && item->data(TabRole).toString() != currentTab)
		return;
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
		QStringList heard;
		for (MediaObj *o : media) {
			if (!hasSound(o))
				continue;
			if (heard.isEmpty())
				first = o;
			heard << o->getUUID();
		}
		if (!heard.isEmpty())
			addLevelWidget(menu, QTStr("SoundVolume"), MostVolume, levelFor(first, sceneNow),
				       [this, heard](double v) {
					       for (const QString &u : heard)
						       setLevel(MediaObj::findByUUID(u), v);
				       });
		menu->addSeparator();
		addTransitionMenu(menu, uuids);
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
	addMoveToTabMenu(mediaMenu, items);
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

	const QString name =
		askName(this, QTStr("NewGroupFromSelection"), QTStr("NewGroup.Text"), uniqueGroupName(QTStr("Group")));
	if (name.isEmpty())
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
	if (!confirmed(this, MainStr("ConfirmRemove.Title"), MainStr("ConfirmRemove.TextMultiple").arg(rows.size())))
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
		obs_data_set_string(settings, "tab", QT_TO_UTF8(item->data(TabRole).toString()));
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
	obs_data_set_int(settings, "scene_switch", obj->getSceneSwitch());
	obs_data_set_int(settings, "scene_fade_ms", obj->getSceneFade());
	OBSDataArrayAutoRelease levels = obs_data_array_create();
	for (auto it = obj->getSceneVolumes().cbegin(); it != obj->getSceneVolumes().cend(); ++it) {
		OBSDataAutoRelease d = obs_data_create();
		obs_data_set_string(d, "name", QT_TO_UTF8(it.key()));
		obs_data_set_double(d, "volume", it.value());
		obs_data_array_push_back(levels, d);
	}
	obs_data_set_array(settings, "scene_volumes", levels);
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
								      : cfg().fadeInMs,
		      obs_data_has_user_value(settings, "fade_out_ms") ? (int)obs_data_get_int(settings, "fade_out_ms")
								       : cfg().fadeOutMs);
	obj->setDimPercent((int)obs_data_get_int(settings, "dim_percent"));
	obj->setAutoPlay(obs_data_get_bool(settings, "auto_play"));
	obs_data_set_default_int(settings, "scene_switch", -1);
	obs_data_set_default_int(settings, "scene_fade_ms", -1);
	obj->setSceneSwitch(std::clamp<int>((int)obs_data_get_int(settings, "scene_switch"), -1, SceneLeave));
	obj->setSceneFade((int)obs_data_get_int(settings, "scene_fade_ms"));
	obj->getSceneVolumes().clear();
	OBSDataArrayAutoRelease levels = obs_data_get_array(settings, "scene_volumes");
	for (size_t j = 0; j < obs_data_array_count(levels); j++) {
		OBSDataAutoRelease d = obs_data_array_item(levels, j);
		obj->getSceneVolumes()[QT_UTF8(obs_data_get_string(d, "name"))] =
			std::clamp(obs_data_get_double(d, "volume"), 0.0, MostVolume);
	}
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

	OBSDataAutoRelease sourceData = saveStrip(tabs.first().id);
	if (sourceData) {
		/* As the older versions know it: they can open it too. */
		obs_data_set_string(sourceData, "id", "ffmpeg_source");
		obs_data_set_string(sourceData, "versioned_id", "ffmpeg_source");
		obs_data_set_obj(saveData, "mediaboard_source", sourceData);
	}

	if (deleted)
		obs_data_erase(saveData, "mediaboard_source");
	obs_data_set_bool(saveData, "deleted", deleted);
	/* On the board too, for older versions: the settings of the first tab. */
	const TabSettings first = tabSettings[tabs.first().id];
	writeTab(saveData, first, false);
	obs_data_set_bool(saveData, "monitor_devices_on", first.listen && !first.outputs.isEmpty());
	OBSDataAutoRelease sorts = obs_data_create();
	if (first.sort >= 0)
		obs_data_set_int(sorts, " ", first.sort);
	for (auto it = sortKeys.cbegin(); it != sortKeys.cend(); ++it)
		obs_data_set_int(sorts, QT_TO_UTF8(QString(" " + it.key())), it.value());
	obs_data_set_obj(saveData, "sorts", sorts);
	obs_data_set_bool(saveData, "dock_visible", dock->isVisible());
	obs_data_set_bool(saveData, "dock_floating", dock->isFloating());
	obs_data_set_string(saveData, "dock_geometry", dock->saveGeometry().toBase64().constData());
	obs_data_set_int(saveData, "dock_area", window->dockWidgetArea(dock));
	saveTabs(saveData, false);
	obs_data_set_string(saveData, "current_tab", QT_TO_UTF8(currentTab));
	obs_data_set_bool(saveData, "last_tab_front", lastTabFront);

	MediaObj *obj = getCurrentMediaObj();

	if (obj)
		obs_data_set_string(saveData, "current_sound", QT_TO_UTF8(obj->getName()));

	obs_data_set_bool(saveData, "use_countdown", ui->mediaControls->countDownTimer);

	obs_data_set_string(saveData, "board_name", QT_TO_UTF8(boardName));

	OBSDataArrayAutoRelease groups = obs_data_array_create();
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		if (!isGroupItem(item))
			continue;
		OBSDataAutoRelease g = obs_data_create();
		obs_data_set_string(g, "name", QT_TO_UTF8(item->text()));
		obs_data_set_string(g, "tab", QT_TO_UTF8(item->data(TabRole).toString()));
		obs_data_set_bool(g, "collapsed", item->data(MediaRenameDelegate::CollapsedRole).toBool());
		obs_data_set_bool(g, "loop", item->data(MediaRenameDelegate::LoopRole).toBool());
		obs_data_set_int(g, "image_seconds", item->data(ImageTimeRole).toInt());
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

void Mediaboard::applyDefaults()
{
	for (const BoardTabs::Tab &tab : tabs)
		tabSettings[tab.id] = newTabSettings();
	OBSDataAutoRelease d = PluginSettings::defaults();
	lastTabFront = obs_data_get_bool(d, "last_tab_front");
	applyTabs();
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

	savedTransform = obs_data_get_obj(saveData, "scene_item_transform");

	/* Older versions had these settings for the whole board. */
	TabSettings whole;
	readTab(saveData, whole);
	OBSDataAutoRelease mixer = obs_data_get_obj(saveData, "mediaboard_source");
	bool single = false; /* one source for all the tabs */
	if (mixer && !deleted) {
		whole.listen = whole.listen || obs_data_get_int(mixer, "monitoring_type") != OBS_MONITORING_TYPE_NONE;
		whole.listenSend = whole.listenSend && (!obs_data_has_user_value(mixer, "mixers") ||
							obs_data_get_int(mixer, "mixers") != 0);
		OBSDataAutoRelease copy = obs_data_create();
		obs_data_apply(copy, mixer);
		obs_data_erase(copy, "uuid");
		obs_data_erase(copy, "name");
		whole.mixer = copy.Get();
		single = true;
	}
	whole.listen = whole.listen || obs_data_get_bool(saveData, "monitor_devices_on");
	sortKeys.clear();
	QHash<QString, int> tabSorts;
	OBSDataAutoRelease sorts = obs_data_get_obj(saveData, "sorts");
	for (obs_data_item_t *item = obs_data_first(sorts); item; obs_data_item_next(&item)) {
		QString key = QT_UTF8(obs_data_item_get_name(item)).mid(1);
		int value = std::clamp((int)obs_data_item_get_int(item), 0, 2);
		if (key.isEmpty())
			whole.sort = value;
		else
			sortKeys[key] = value;
	}
	tabSettings.clear();
	loadTabs(saveData, whole);
	if (single && tabSettings[tabs.first().id].mixer == whole.mixer)
		tabSettings[tabs.first().id].mixer = mixer.Get();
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
			sounds[i]->setData(TabRole, QT_UTF8(obs_data_get_string(settings, "tab")));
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
			header->setData(TabRole, QT_UTF8(obs_data_get_string(gd, "tab")));
			header->setData(MediaRenameDelegate::LoopRole, obs_data_get_bool(gd, "loop"));
			header->setData(ImageTimeRole, (int)obs_data_get_int(gd, "image_seconds"));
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
		normalizeGroups();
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

	QString lastSound = obs_data_get_string(saveData, "current_sound");
	MediaObj *last = lastSound.isEmpty() ? nullptr : findByName(lastSound);
	QListWidgetItem *lastItem = last ? findItem(last) : nullptr;
	if (lastItem && lastItem->data(TabRole).toString() == currentTab)
		ui->list->setCurrentItem(lastItem);
	else
		selectFirst();

	bool countdown = obs_data_get_bool(saveData, "use_countdown");
	ui->mediaControls->countDownTimer = countdown;

	folderTimer.start(); /* once the media are there */
	cues.clear();
	undoReady = false; /* what was loaded is the first state */
	applyTabs();
}

void Mediaboard::clear()
{
	ui->mediaControls->countDownTimer = false;
	ui->mediaControls->SetSource(nullptr);
	hideVolumeOverlay();
	replaces.clear();
	groupRuns.clear();
	while (!strips.empty())
		dropStrip(strips.begin()->first, false);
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
	BoardOutput::setScene(source, nullptr);
	source = nullptr;
	player = nullptr;

	prevPath = "";
	mainUuid.clear();
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		QString uuid = item->data(Qt::UserRole).toString();

		MediaObj *obj = MediaObj::findByUUID(uuid);
		delete obj;
		obj = nullptr;
	}

	ui->list->clear();
	tabSettings.clear();
	loadTabs(nullptr, TabSettings());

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

	/* The tab is off on this scene. */
	if (excludedOn(tabOf(uuid), sceneNow))
		return;

	/* One at a time, and its group is playing: the group goes on from there. */
	if (!tabSettings[tabOf(uuid)].allowOverlap) {
		QListWidgetItem *item = findItem(obj);
		auto run = groupRuns.find(item ? item->data(MediaRenameDelegate::MemberRole).toString() : QString());
		if (run != groupRuns.end() && run->uuid != uuid) {
			run->uuid = uuid;
			run->startedAt = QDateTime::currentMSecsSinceEpoch();
			run->seen = run->held = false;
		}
	}

	/* The one that leaves keeps its source until the new one is there. */
	bool forceVoice = !tabSettings[tabOf(uuid)].allowOverlap && tabOf(mainUuid) == tabOf(uuid) && isMainActive() &&
			  mainUuid != uuid && obs_source_media_get_state(player) == OBS_MEDIA_STATE_PLAYING;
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
	QString tab = tabOf(uuid);
	bool alone = !tabSettings[tab].allowOverlap;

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

	if (!started && !still && alone && !forceVoice && isMainActive() && mainUuid != uuid && tabOf(mainUuid) == tab)
		releaseMain();

	/* In a group: ready since the end of the previous one came near. */
	const bool keeps = keepsLast(uuid);
	forceVoice = forceVoice || preloaded(uuid);
	if (forceVoice && !started && mainUuid == uuid && !isMainActive())
		mainUuid.clear();

	bool onMain = false;
	if (!started && (still || forceVoice || (isMainActive() && mainUuid != uuid))) {
		/* Pictures have their own source; and the main source may be busy. */
		started = playOnVoice(obj);
		if (started)
			beginStart(started);
	} else if (!started) {
		started = player.Get();
		onMain = true;
		storePositions();
		mainUuid = uuid;
		mainStartedAt = QDateTime::currentMSecsSinceEpoch();
		updateMix(); /* maybe of another tab now */
		applyPosition(player, obj);
		setCoverFilter(player, path);
		if (prevPath == path && mainKeeps == keeps) {
			obs_source_media_restart(player);
			beginStart(player);
		} else {
			const bool same = prevPath == path;
			prevPath = path;
			mainKeeps = keeps;
			unseekable.erase(player.Get());

			OBSDataAutoRelease settings = obs_data_create();
			obs_data_set_bool(settings, "looping", obj->loopEnabled());
			obs_data_set_string(settings, "local_file", QT_TO_UTF8(path));
			obs_data_set_bool(settings, "is_local_file", true);
			obs_data_set_bool(settings, "restart_on_activate", false);
			obs_data_set_bool(settings, "clear_on_media_end", !keeps);
			obs_source_update(player, settings);
			if (same) /* the same file: it is not opened again */
				obs_source_media_restart(player);
			beginStart(player);
		}
	}

	if (started && keeps && !still)
		keepers.insert(started);
	if (started) {
		startOrder[started] = ++startCounter;
		startedAt[started] = QDateTime::currentMSecsSinceEpoch();
		if (alone) {
			std::vector<obs_source_t *> olds;
			for (obs_source_t *src : activeSources())
				if (src != started && uuidForSource(src) != uuid && tabOf(uuidForSource(src)) == tab)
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
	item->setData(TabRole, currentTab);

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
		if (!loadingMedia)
			normalizeGroups();
	}
	ui->list->setCurrentItem(item);

	connectMedia(obj);

	if (!loadingMedia || addingFolder)
		addedNow.insert(path);
	MediaStrips::instance().forget(path);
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

QRect Mediaboard::filmRect(QListWidgetItem *item)
{
	if (!item || isGroupItem(item) || !ui->list->stripsShown())
		return QRect();
	return ui->list->stripRect(ui->list->itemRect(item),
				   MediaRenameDelegate::indentFor(ui->list->indexFromItem(item), false));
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

	if (cfg().clickSelectMode) {
		/* A click only selects: the playhead is moved with the bar under
		 * the list, never by mistake. */
		bindControls();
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

/* After a seek, OBS gives the previous time, then 0 until the picture is there
 * (in pause: until it plays again): up to a few seconds for heavy videos. */
int64_t Mediaboard::timeOf(obs_source_t *src)
{
	const int64_t time = obs_source_media_get_time(src);
	auto it = seeks.find(src);
	if (it == seeks.end())
		return time;

	Seek &seek = it->second;
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	const obs_media_state state = obs_source_media_get_state(src);
	if (state == OBS_MEDIA_STATE_PAUSED) {
		seek.playsSince = 0;
		return seek.target;
	}
	if (state != OBS_MEDIA_STATE_PLAYING) {
		seeks.erase(it);
		return time;
	}
	if (!seek.playsSince)
		seek.playsSince = now;
	const qint64 played = now - seek.playsSince;

	const int64_t step = time - seek.lastTime;
	if (step < 0 || step > 1000)
		seek.movesSince = 0;
	else if (step > 0 && !seek.movesSince)
		seek.movesSince = now;
	seek.lastTime = time;

	/* Close to it: there, or still the previous time. Only a time that goes
	 * on for a while tells. */
	const bool close = time >= seek.target - 500 && time <= seek.target + played + 500;
	const bool settled = seek.movesSince && now - seek.movesSince > (close ? 1500 : 600);
	if (settled || played > 15000) {
		seeks.erase(it);
		return time;
	}
	return close ? time : seek.target;
}

/* For the display: a media that starts further than 0 is already there. */
int64_t Mediaboard::shownTime(obs_source_t *src)
{
	const int64_t time = timeOf(src);
	if (!pendingStarts.count(src) || unseekable.count(src))
		return time;
	return std::max(time, startPoint(MediaObj::findByUUID(uuidForSource(src))));
}

/* OBS only goes to key frames: the closest one, or -1 (and why) if it is too
 * far away. */
int64_t Mediaboard::reachable(const QString &path, int64_t ms)
{
	auto facts = isAudioFile(path) ? nullptr : MediaStrips::instance().facts(path);
	if (!facts)
		return ms;
	int64_t at = facts->reachable(ms);
	if (at < 0)
		QToolTip::showText(QCursor::pos(), QTStr("NoKeyFrame").arg("0:00"), ui->list->viewport(), QRect(),
				   8000);
	return at;
}

void Mediaboard::seekTo(obs_source_t *src, int64_t ms)
{
	ms = reachable(pathForSource(src), ms);
	if (ms < 0)
		return;
	obs_source_media_set_time(src, ms);
	seeks[src] = {ms};
	updateProgress();
}

/* A media that doesn't play: where it will start. */
void Mediaboard::setCue(MediaObj *obj, int64_t ms)
{
	ms = reachable(obj->getPath(), ms);
	if (ms < 0)
		return;
	if (ms > obj->getTrimStart())
		cues[obj->getUUID()] = ms;
	else
		cues.remove(obj->getUUID());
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
	bool wanted = cfgFor(src).hideCovers && isAudioFile(path);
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

/* Pictures, and videos without an audio track: no volume for them. */
bool Mediaboard::hasSound(MediaObj *obj)
{
	if (!obj || isImageFile(obj->getPath()))
		return false;
	auto facts = MediaStrips::instance().facts(obj->getPath());
	return !facts || facts->sound;
}

/* The file was read in the background. */
void Mediaboard::factsReady(const QString &path)
{
	for (int i = 0; i < ui->list->count(); i++) {
		MediaObj *obj = MediaObj::findByUUID(ui->list->item(i)->data(Qt::UserRole).toString());
		if (obj && obj->getPath() == path)
			updateItemTooltip(obj);
	}
	if (!addedNow.remove(path))
		return;
	auto facts = MediaStrips::instance().facts(path);
	if (facts && facts->exists && facts->fewKeyFrames())
		fewKeys << QFileInfo(path).fileName();
	if (addedNow.isEmpty() && !fewKeys.isEmpty())
		QTimer::singleShot(300, this, &Mediaboard::warnFewKeyFrames);
}

/* Once for all the files that were just added; never during a live. */
void Mediaboard::warnFewKeyFrames()
{
	QStringList names = fewKeys;
	fewKeys.clear();
	OBSDataAutoRelease settings = PluginSettings::load();
	if (names.isEmpty() || obs_data_get_bool(settings, "no_key_frames_warning") ||
	    obs_frontend_streaming_active() || obs_frontend_recording_active())
		return;
	names.removeDuplicates();
	const int more = (int)names.size() - 8;
	if (more > 0) {
		names = names.mid(0, 8);
		names << QString("+ %1").arg(more);
	}
	QDialog *box = new QDialog(window());
	box->setWindowTitle(QTStr("FewKeyFrames.Title"));
	box->setAttribute(Qt::WA_DeleteOnClose);
	QVBoxLayout *layout = new QVBoxLayout(box);
	layout->setContentsMargins(20, 18, 20, 16);
	layout->setSpacing(10);
	auto paragraph = [&](const QString &text) {
		QLabel *label = new QLabel(text, box);
		label->setWordWrap(true);
		label->setMinimumWidth(420);
		layout->addWidget(label);
		return label;
	};
	QLabel *title = paragraph("<b>" + QTStr("FewKeyFrames.Title").toHtmlEscaped() + "</b>");
	QFont large = title->font();
	large.setPointSizeF(large.pointSizeF() * 1.25);
	title->setFont(large);
	paragraph(QTStr("FewKeyFrames.Text"));
	QString list;
	for (const QString &name : names)
		list += QString::fromUtf8("\u2022 ") + name + "\n";
	QLabel *files = paragraph(list.trimmed());
	files->setTextFormat(Qt::PlainText);
	files->setContentsMargins(12, 2, 0, 2);
	paragraph("<b>" + QTStr("FewKeyFrames.Advice").toHtmlEscaped() + "</b>");
	QLabel *advice = paragraph(
		QString::fromUtf8("\u2022 %1\n\u2022 %2").arg(QTStr("FewKeyFrames.H264"), QTStr("FewKeyFrames.ProRes")));
	advice->setContentsMargins(12, 2, 0, 6);
	QCheckBox *never = new QCheckBox(QTStr("DontShowAgain"), box);
	layout->addWidget(never);
	QDialogButtonBox *buttons = new QDialogButtonBox(box);
	QPushButton *guide = buttons->addButton(QTStr("EncodingGuide"), QDialogButtonBox::ActionRole);
	connect(guide, &QPushButton::clicked, box, []() { PluginSettings::openEncodingGuide(); });
	QPushButton *ok = buttons->addButton(MainStr("OK"), QDialogButtonBox::AcceptRole);
	connect(ok, &QPushButton::clicked, box, &QDialog::accept);
	ok->setDefault(true);
	layout->addWidget(buttons);
	connect(box, &QDialog::finished, never, [never]() {
		if (!never->isChecked())
			return;
		OBSDataAutoRelease s = PluginSettings::load();
		obs_data_set_bool(s, "no_key_frames_warning", true);
		PluginSettings::save(s);
	});
	box->setModal(false);
	box->show();
}

QStringList Mediaboard::mediaPaths()
{
	QStringList out;
	for (const QString &uuid : allUuidsHere())
		if (MediaObj *obj = MediaObj::findByUUID(uuid))
			out << obj->getPath();
	return out;
}

QStringList Mediaboard::allUuidsHere()
{
	QStringList out;
	for (int i = 0; i < ui->list->count(); i++)
		if (!isGroupItem(ui->list->item(i)))
			out << ui->list->item(i)->data(Qt::UserRole).toString();
	return out;
}

/* For the window of OBS that lists the missing files: those of a tab, given
 * through its source in the Audio Mixer. */
obs_missing_files_t *Mediaboard::missingFiles(obs_source_t *src)
{
	obs_missing_files_t *files = obs_missing_files_create();
	for (Mediaboard *b : boards) {
		for (auto &st : b->strips) {
			if (st.second->source.Get() != src)
				continue;
			for (const QString &uuid : b->allUuidsHere()) {
				MediaObj *obj = MediaObj::findByUUID(uuid);
				if (!obj || b->tabOf(uuid) != st.first || QFileInfo::exists(obj->getPath()))
					continue;
				/* OBS keeps the pointer: these ids stay. */
				static std::set<std::string> ids;
				const char *id = ids.insert(uuid.toStdString()).first->c_str();
				obs_missing_files_add_file(files, obs_missing_file_create(QT_TO_UTF8(obj->getPath()),
											  &Mediaboard::fileFound,
											  OBS_MISSING_FILE_SOURCE, src,
											  const_cast<char *>(id)));
			}
		}
	}
	return files;
}

/* Chosen in that window; empty: "clear", the media stays as it is. */
void Mediaboard::fileFound(void *, const char *path, void *id)
{
	MediaObj *obj = MediaObj::findByUUID(QString(static_cast<const char *>(id)));
	if (!obj || !path || !*path)
		return;
	MediaStrips::instance().forget(QT_UTF8(path));
	obj->setPath(QT_UTF8(path));
	for (Mediaboard *b : boards) {
		if (!b->findItem(obj))
			continue;
		b->prevPath = "";
		b->updateItemTooltip(obj);
		b->ui->list->viewport()->update();
	}
}

/* After a scene collection was loaded. OBS asks its own sources before ours
 * are there: its window is opened again with all of them. */
void Mediaboard::checkMissingFiles()
{
	/* OBS says several times that it loaded, mostly when it starts. */
	static QTimer *later = nullptr;
	if (!later) {
		later = new QTimer(static_cast<QMainWindow *>(obs_frontend_get_main_window()));
		later->setSingleShot(true);
		later->setInterval(300);
		QObject::connect(later, &QTimer::timeout, later, &Mediaboard::lookForMissingFiles);
	}
	later->start();
}

void Mediaboard::lookForMissingFiles()
{
	QStringList paths;
	for (Mediaboard *b : boards)
		paths << b->mediaPaths();
	if (paths.isEmpty() || qApp->arguments().contains("--disable-missing-files-check"))
		return;
	auto missing = std::make_shared<bool>(false);
	auto since = QDateTime::currentMSecsSinceEpoch();
	QObject *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	FileJobs::post(
		window,
		[paths, missing]() {
			for (const QString &path : paths)
				if (!FileJobs::stopping() && !QFileInfo::exists(path))
					*missing = true;
		},
		[missing, since, window]() {
			QAction *action = window->findChild<QAction *>("actionShowMissingFiles");
			if (!*missing || !action)
				return;
			QWidget *open = nullptr;
			for (QWidget *w : QApplication::topLevelWidgets())
				if (w->isVisible() && !strcmp(w->metaObject()->className(), "OBSMissingFiles"))
					open = w;
			/* It may already be in use. */
			if (open && QDateTime::currentMSecsSinceEpoch() - since > 2500) {
				QObject::connect(open, &QObject::destroyed, action, &QAction::trigger,
						 Qt::QueuedConnection);
				return;
			}
			if (open)
				open->close();
			QMetaObject::invokeMethod(action, &QAction::trigger, Qt::QueuedConnection);
		});
}

/* The volume line of its waveform: where its volume is at this moment. */
void Mediaboard::showLevel(QListWidgetItem *item)
{
	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj || !ui->list->stripsShown())
		return;
	obs_source_t *src = sourceForUuid(obj->getUUID());
	const double level = src ? levelNow(src) : levelFor(obj, sceneNow);
	const QVariant shown = item->data(MediaRenameDelegate::LevelRole);
	if (!shown.isValid() || std::fabs(shown.toDouble() - level) > 0.0005)
		item->setData(MediaRenameDelegate::LevelRole, level);
}

QRect Mediaboard::waveRect(QListWidgetItem *item)
{
	QRect film = filmRect(item);
	MediaObj *obj = film.isValid() ? MediaObj::findByUUID(item->data(Qt::UserRole).toString()) : nullptr;
	if (!hasSound(obj))
		return QRect();
	film.setTop(film.bottom() + 1 - MediaStrips::instance().waveHeight(obj->getPath(), film.height()));
	return film;
}

/* The media whose volume line is there; not in the lowest filmstrips. */
MediaObj *Mediaboard::lineUnder(const QPoint &pos)
{
	QListWidgetItem *item = ui->list->itemUnder(pos);
	const QRect wave = waveRect(item);
	if (wave.height() < 12 || !wave.adjusted(0, -3, 0, 3).contains(pos))
		return nullptr;
	const double y = MediaRenameDelegate::lineAt(wave, item->data(MediaRenameDelegate::LevelRole).toDouble());
	return std::fabs(pos.y() - y) <= 3 ? MediaObj::findByUUID(item->data(Qt::UserRole).toString()) : nullptr;
}

void Mediaboard::updateItemTooltip(MediaObj *obj)
{
	QListWidgetItem *item = findItem(obj);
	if (!item)
		return;

	auto facts = MediaStrips::instance().facts(obj->getPath());
	item->setData(MediaRenameDelegate::MissingRole, facts && !facts->exists);
	const bool sound = hasSound(obj);
	QString tip = obj->getName();
	if (sound)
		tip += QString(" - %1 %2").arg(QTStr("SoundVolume"), PluginSettings::volumeText(obj->getVolume()));
	if (obj->isTrimmed()) {
		QString end = obj->getTrimEnd() > 0 ? MediaRenameDelegate::timerString(obj->getTrimEnd()).mid(1)
						    : QString::fromUtf8("\u2026");
		tip += QString::fromUtf8(" \u00B7 \u2702 %1 \u2192 %2")
			       .arg(MediaRenameDelegate::timerString(obj->getTrimStart()).mid(1), end);
	}
	if (facts && !facts->exists)
		tip += "\n" + QTStr("FileNotFound") + "\n" + QDir::toNativeSeparators(obj->getPath());
	else if (facts && facts->fewKeyFrames())
		tip += "\n" + QTStr("FewKeyFrames.Tip");
	if (sound && !cfg().filmstrip)
		tip += "\n" + QTStr("LongPressTip");
	item->setToolTip(tip);
	item->setData(MediaRenameDelegate::LoopRole, obj->loopEnabled());
	item->setData(MediaRenameDelegate::StillRole, isImageFile(obj->getPath()));
}

/* A volume (amplitude), in the unit chosen in the settings. */
QWidget *Mediaboard::volumeRow(QWidget *parent, QWidget *before, double most, double value,
			       std::function<void(double)> set)
{
	static constexpr double Least = -60.0;
	QWidget *w = new QWidget(parent);
	QHBoxLayout *layout = new QHBoxLayout(w);
	layout->setContentsMargins(12, 3, 12, 3);
	layout->setSpacing(6);
	QSlider *slider = new QSlider(Qt::Horizontal, w);
	slider->setRange(0, (int)std::lround(1000 * volumePlace(most)));
	slider->setPageStep(50);
	slider->setMinimumWidth(110);
	const bool db = PluginSettings::decibels();
	QDoubleSpinBox *spin = new QDoubleSpinBox(w);
	if (db) {
		spin->setRange(Least, 20 * std::log10(most));
		spin->setDecimals(1);
		spin->setSuffix(" dB");
		spin->setSpecialValueText(QString::fromUtf8("-\u221E dB"));
	} else {
		spin->setRange(0, most * 100);
		spin->setDecimals(0);
		spin->setSuffix(" %");
	}
	/* Return/Enter in the field: apply the value and close the menu,
	 * without letting the key reach the list (it would start a rename). */
	spin->installEventFilter(this);
	spin->setProperty("sbVolumeSpin", true);

	auto shown = [db](double v) {
		return db ? (v < 0.001 ? Least : 20 * std::log10(v)) : v * 100;
	};
	slider->setValue((int)std::lround(1000 * volumePlace(value)));
	spin->setValue(shown(value));
	if (before)
		layout->addWidget(before);
	layout->addWidget(slider, 1);
	layout->addWidget(spin);
	connect(slider, &QSlider::valueChanged, this, [spin, shown, set](int v) {
		const double amplitude = volumeAt(v / 1000.0);
		QSignalBlocker block(spin);
		spin->setValue(shown(amplitude));
		set(amplitude);
	});
	connect(spin, &QDoubleSpinBox::valueChanged, this, [slider, db, set](double v) {
		const double amplitude = !db ? v / 100 : v <= Least ? 0.0 : std::pow(10.0, v / 20);
		QSignalBlocker block(slider);
		slider->setValue((int)std::lround(1000 * volumePlace(amplitude)));
		set(amplitude);
	});
	return w;
}

void Mediaboard::addLevelWidget(QMenu *menu, const QString &text, double most, double value,
				std::function<void(double)> set)
{
	QLabel *label = text.isEmpty() ? nullptr : new QLabel(text, menu);
	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(volumeRow(menu, label, most, value, set));
	menu->addAction(action);
}

/* What a media does when the scene changes: its volume on each scene, and what
 * stays of it. */
void Mediaboard::addTransitionMenu(QMenu *parent, const QStringList &uuids)
{
	QMenu *menu = parent->addMenu(QTStr("Transition"));
	QList<MediaObj *> media;
	QStringList heard;
	for (const QString &u : uuids) {
		MediaObj *o = MediaObj::findByUUID(u);
		if (!o)
			continue;
		media << o;
		if (hasSound(o))
			heard << u;
	}
	menu->setEnabled(!media.isEmpty());
	if (media.isEmpty())
		return;
	MenuGuard::watch(menu);
	auto each = [](const QStringList &list, const std::function<void(MediaObj *)> &what) {
		for (const QString &u : list)
			if (MediaObj *o = MediaObj::findByUUID(u))
				what(o);
	};

	if (!heard.isEmpty()) {
		MediaObj *first = MediaObj::findByUUID(heard.first());
		QMenu *volumes = menu->addMenu(QTStr("SceneVolumes"));
		MenuGuard::watch(volumes);
		struct obs_frontend_source_list scenes = {};
		obs_frontend_get_scenes(&scenes);
		for (size_t i = 0; i < scenes.sources.num; i++) {
			const QString name = QT_UTF8(obs_source_get_name(scenes.sources.array[i]));
			const bool on = first->getSceneVolumes().contains(name);
			QCheckBox *box = new QCheckBox(QString(name).replace("&", "&&"));
			box->setChecked(on);
			box->setMinimumWidth(150);
			if (name == sceneNow) { /* on air */
				QFont bold = box->font();
				bold.setBold(true);
				box->setFont(bold);
			}
			auto apply = [this, each, heard, name](double v) {
				each(heard, [&](MediaObj *o) {
					o->getSceneVolumes()[name] = v;
					if (name == sceneNow)
						applyVolume(o);
				});
			};
			/* Half, to begin with. */
			auto value = std::make_shared<double>(on ? first->getSceneVolumes().value(name) : 0.5);
			QWidget *row = volumeRow(volumes, box, MostVolume, *value, [value, apply](double v) {
				*value = v;
				apply(v);
			});
			const QList<QWidget *> controls = {row->findChild<QSlider *>(),
							   row->findChild<QDoubleSpinBox *>()};
			for (QWidget *c : controls)
				c->setEnabled(on);
			connect(box, &QCheckBox::toggled, this,
				[this, controls, each, heard, name, value, apply](bool ticked) {
					for (QWidget *c : controls)
						c->setEnabled(ticked);
					if (ticked) {
						apply(*value);
						return;
					}
					each(heard, [&](MediaObj *o) {
						o->getSceneVolumes().remove(name);
						if (name == sceneNow)
							applyVolume(o);
					});
					applyOutput();
				});
			QWidgetAction *action = new QWidgetAction(volumes);
			action->setDefaultWidget(row);
			volumes->addAction(action);
		}
		obs_frontend_source_list_free(&scenes);
		menu->addSeparator();
	}

	/* How long */
	QWidget *line = new QWidget(menu);
	QHBoxLayout *layout = new QHBoxLayout(line);
	layout->setContentsMargins(12, 3, 12, 3);
	layout->addWidget(new QLabel(QTStr("TransitionTime"), line));
	layout->addStretch(1);
	QSpinBox *spin = new QSpinBox(line);
	spin->setRange(-100, 20000);
	spin->setSingleStep(100);
	spin->setSuffix(" ms");
	spin->setSpecialValueText(QTStr("LikeObs"));
	spin->setValue(media.first()->getSceneFade() < 0 ? -100 : media.first()->getSceneFade());
	spin->installEventFilter(this);
	spin->setProperty("sbVolumeSpin", true); /* Return applies and closes */
	layout->addWidget(spin);
	connect(spin, &QSpinBox::valueChanged, this,
		[each, uuids](int v) { each(uuids, [v](MediaObj *o) { o->setSceneFade(v < 0 ? -1 : v); }); });
	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(line);
	menu->addAction(action);

	menu->addSeparator();
	menu->addAction(QTStr("SceneSwitch"))->setEnabled(false);
	const QStringList modes = sceneSwitchTexts();
	addMenuChoice(menu, QStringList{QTStr("LikeTab").arg(modes.value(cfg().sceneSwitch))} + modes,
		      media.first()->getSceneSwitch() + 1,
		      [each, uuids](int i) { each(uuids, [i](MediaObj *o) { o->setSceneSwitch(i - 1); }); });
}

QStringList Mediaboard::sceneSwitchTexts()
{
	return {QTStr("SceneSwitch.Keep"), QTStr("SceneSwitch.Sound"), QTStr("SceneSwitch.Picture"),
		QTStr("SceneSwitch.Leave")};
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
	QString text = QTStr("SoundVolume");
	if (obj->getSceneVolumes().contains(sceneNow)) /* it has its own there */
		text += " (" + (sceneNow.size() > 20 ? sceneNow.left(19) + QChar(0x2026) : sceneNow) + ")";
	addLevelWidget(menu, text, MostVolume, levelFor(obj, sceneNow),
		       [this, uuid = obj->getUUID()](double v) { setLevel(MediaObj::findByUUID(uuid), v); });
}

/* The row under the mouse shows its length: read now if it isn't known. */
void Mediaboard::showLength(QListWidgetItem *item)
{
	if (item && isGroupItem(item)) {
		qlonglong total = groupLength(item, 0);
		if (item->data(MediaRenameDelegate::LengthRole).toLongLong() != total)
			item->setData(MediaRenameDelegate::LengthRole, total);
		return;
	}
	MediaObj *obj = item ? MediaObj::findByUUID(item->data(Qt::UserRole).toString()) : nullptr;
	if (obj && item->data(MediaRenameDelegate::MissingRole).toBool())
		updateItemTooltip(obj); /* maybe it is back */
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

	/* Group header: the arrow, then its buttons. */
	if (isGroupItem(item)) {
		if (MediaRenameDelegate::arrowRect(visible).contains(pos)) {
			*row = ui->list->row(item);
			*part = MediaRenameDelegate::PartArrow;
			return true;
		}
		if (item->data(MediaRenameDelegate::StillRole).toBool())
			return false; /* empty */
		grid = false;         /* the same buttons as a row of the list */
	} else {
		visible = ui->list->lineRect(visible); /* under the filmstrip */
	}

	bool active = item->data(MediaRenameDelegate::ProgressRole).isValid();
	bool still = item->data(MediaRenameDelegate::StillRole).toBool();
	auto c = MediaRenameDelegate::layoutControls(visible, grid, grid ? ui->list->padFont() : ui->list->font(),
						     still, item->data(MediaRenameDelegate::LengthRole).toLongLong());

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
	} else if (!still && c.stop.contains(pos)) { /* always, to be sure */
		p = MediaRenameDelegate::PartStop;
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

	if (isGroupItem(item)) {
		if (part == MediaRenameDelegate::PartPlay)
			playGroup(item);
		else if (part == MediaRenameDelegate::PartStop)
			stopGroup(item->text());
		else if (part == MediaRenameDelegate::PartLoop)
			item->setData(MediaRenameDelegate::LoopRole,
				      !item->data(MediaRenameDelegate::LoopRole).toBool());
		else
			pauseGroup(item->text());
		updateProgress();
		ui->list->viewport()->update();
		return;
	}

	MediaObj *obj = MediaObj::findByUUID(item->data(Qt::UserRole).toString());
	if (!obj)
		return;

	if (part == MediaRenameDelegate::PartPlay) {
		ui->list->setCurrentItem(item);
		play(obj);
	} else if (part == MediaRenameDelegate::PartStop) {
		cues.remove(obj->getUUID());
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
	if (!hasSound(obj))
		return;

	hideVolumeOverlay();

	QWidget *viewport = ui->list->viewport();
	QRect rect = ui->list->itemRect(item);
	rect.setLeft(std::max(0, rect.left() + MediaRenameDelegate::indentFor(ui->list->indexFromItem(item),
									      ui->list->GetGridMode())));
	rect.setRight(std::min(viewport->width() - 1, rect.right()));
	rect = rect.adjusted(3, 0, -3, 0);
	rect.setTop(rect.bottom() - VolumeOverlay::Height + 1);

	overlayUuid = obj->getUUID();
	volumeOverlay = new VolumeOverlay(viewport);
	volumeOverlay->value = levelFor(obj, sceneNow);
	volumeOverlay->setGeometry(rect);

	QString uuid = overlayUuid;
	volumeOverlay->onChange = [this, uuid](double value) {
		setLevel(MediaObj::findByUUID(uuid), value);
	};
	volumeOverlay->onInteract = [this]() {
		overlayHideTimer.start();
	};

	volumeOverlay->show();
	volumeOverlay->raise();
	volumeOverlay->beginDrag(QCursor::pos().x());
	volumeOverlay->showTip();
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
	header->setData(TabRole, currentTab);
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
			i, item->data(TabRole).toString() != currentTab ||
				   (!isGroupItem(item) &&
				    collapsed.contains(item->data(MediaRenameDelegate::MemberRole).toString())));
	}
	ui->list->layoutGrid();
	ui->list->viewport()->update();
}

/* Each group header is followed by its media; media without group stay
 * where they are (above, between or below the groups). */
/* ---------- Tabs ---------- */

void Mediaboard::saveTabs(obs_data_t *data, bool forUndo)
{
	OBSDataArrayAutoRelease list = obs_data_array_create();
	for (const BoardTabs::Tab &tab : tabs) {
		OBSDataAutoRelease t = obs_data_create();
		obs_data_set_string(t, "id", QT_TO_UTF8(tab.id));
		obs_data_set_string(t, "name", QT_TO_UTF8(tab.name));
		if (tab.color.isValid())
			obs_data_set_string(t, "color", QT_TO_UTF8(tab.color.name()));
		writeTab(t, tabSettings[tab.id], forUndo);
		if (!forUndo) {
			OBSDataAutoRelease mixer = saveStrip(tab.id);
			if (mixer)
				obs_data_set_obj(t, "mixer", mixer);
		}
		obs_data_array_push_back(list, t);
	}
	obs_data_set_array(data, "tabs", list);
}

/* There is always one tab at least. */
void Mediaboard::loadTabs(obs_data_t *data, const TabSettings &whole)
{
	tabs.clear();
	OBSDataArrayAutoRelease list = data ? obs_data_get_array(data, "tabs") : nullptr;
	QSet<QString> ids;
	for (size_t i = 0; i < obs_data_array_count(list); i++) {
		OBSDataAutoRelease t = obs_data_array_item(list, i);
		QString id = QT_UTF8(obs_data_get_string(t, "id"));
		if (id.isEmpty() || ids.contains(id))
			continue;
		ids.insert(id);
		TabSettings settings = tabSettings.value(id, whole);
		readTab(t, settings);
		tabSettings[id] = settings;
		QString color = QT_UTF8(obs_data_get_string(t, "color"));
		tabs.append({id, QT_UTF8(obs_data_get_string(t, "name")), color.isEmpty() ? QColor() : QColor(color)});
	}
	if (tabs.isEmpty()) {
		tabs.append({"1", QTStr("Tab").arg(1), QColor()});
		tabSettings["1"] = whole;
	}
	currentTab = data ? QT_UTF8(obs_data_get_string(data, "current_tab")) : QString();
	if (!ids.contains(currentTab))
		currentTab = tabs.first().id;
	lastTabFront = data && obs_data_get_bool(data, "last_tab_front");
	updateTabs();
}

void Mediaboard::updateTabs()
{
	tabBar->setTabs(tabs, currentTab);
	tabView->fit();
	updateTitle();
	syncStrips();
	updateTabMarks();
}

/* What plays (not what is paused), what is heard, what is muted */
void Mediaboard::updateTabMarks()
{
	QSet<QString> playing, sounding, monitored, muted;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *item = ui->list->item(i);
		if (!item->data(MediaRenameDelegate::ProgressRole).isValid() ||
		    item->data(MediaRenameDelegate::PausedRole).toBool())
			continue;
		playing.insert(item->data(TabRole).toString());
	}
	for (auto &st : strips) {
		if (st.second->heard())
			sounding.insert(st.first);
		if (tabSettings[st.first].listen)
			monitored.insert(st.first);
		if (st.second->source && obs_source_muted(st.second->source))
			muted.insert(st.first);
	}
	tabBar->setMarks(playing, sounding, monitored, muted);
}

QString Mediaboard::title()
{
	return tabs.size() > 1 ? boardName + " - " + tabName() : boardName;
}

/* The menu of the docks keeps the name of the board. */
void Mediaboard::updateTitle()
{
	QDockWidget *dock = qobject_cast<QDockWidget *>(parentWidget());
	if (!dock || boardName.isEmpty())
		return;
	dock->setWindowTitle(title());
	dock->toggleViewAction()->setText(QString(boardName).replace("&", "&&"));
}

QString Mediaboard::appendTab()
{
	BPtr<char> uuid = os_generate_uuid();
	QString id = QString(uuid.Get()).left(8);
	tabs.append({id, nextTabName(), QColor()});
	tabSettings[id] = newTabSettings();
	return id;
}

QString Mediaboard::nextTabName()
{
	auto used = [this](const QString &name) {
		return std::any_of(tabs.begin(), tabs.end(), [&](const auto &t) { return t.name == name; });
	};
	int n = (int)tabs.size() + 1;
	while (used(QTStr("Tab").arg(n)))
		n++;
	return QTStr("Tab").arg(n);
}

void Mediaboard::addTab()
{
	showTab(appendTab());
}

void Mediaboard::selectFirst()
{
	for (int i = 0; i < ui->list->count(); i++) {
		if (!ui->list->isRowHidden(i)) {
			ui->list->setCurrentRow(i, QItemSelectionModel::ClearAndSelect);
			return;
		}
	}
	ui->list->setProperty("clearing", true); /* see SceneTree::selectionChanged */
	ui->list->setCurrentItem(nullptr);
	ui->list->clearSelection();
	ui->list->setProperty("clearing", false);
}

void Mediaboard::showTab(const QString &id)
{
	hideVolumeOverlay();
	bool changed = id != currentTab;
	currentTab = id;
	updateTabs();
	QTimer::singleShot(0, tabView, [this]() { tabView->showCurrent(); });
	applyLook();
	applyGroupVisibility();
	if (changed) {
		selectFirst();
		ui->list->scrollToTop();
	}
	applyTabs();
	updateProgress();
}

/* The media lose their group, unless it moves with them. */
void Mediaboard::moveToTab(const QList<QListWidgetItem *> &items, const QString &id)
{
	for (QListWidgetItem *it : items) {
		if (it->data(TabRole).toString() == id)
			continue;
		it->setData(TabRole, id);
		if (!isGroupItem(it) && !items.contains(groupOf(it)))
			it->setData(MediaRenameDelegate::MemberRole, QString());
	}
	normalizeGroups();
	updateTabs();
	selectFirst();
	applyTabs();
}

void Mediaboard::removeTab(int index)
{
	if (tabs.size() < 2 || index < 0 || index >= tabs.size())
		return;
	QString id = tabs[index].id, next = tabs[index > 0 ? index - 1 : 1].id;
	QList<QListWidgetItem *> media, headers;
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *it = ui->list->item(i);
		if (it->data(TabRole).toString() == id)
			(isGroupItem(it) ? headers : media) << it;
	}
	if (!media.isEmpty()) {
		QMessageBox box(QMessageBox::Question, QTStr("DeleteTab"),
				QTStr("DeleteTab.Text").arg(tabs[index].name).arg(media.size()), QMessageBox::Cancel,
				this);
		QPushButton *keep = box.addButton(QTStr("DeleteTab.Move").arg(tabs[index > 0 ? index - 1 : 1].name),
						  QMessageBox::ActionRole);
		QPushButton *erase = box.addButton(QTStr("DeleteTab.Media"), QMessageBox::DestructiveRole);
		box.setDefaultButton(keep);
		translateButtons(box);
		box.exec();
		if (box.clickedButton() == erase) {
			for (QListWidgetItem *it : media) {
				QString uuid = it->data(Qt::UserRole).toString();
				if (obs_source_t *src = sourceForUuid(uuid))
					hardStop(src);
				MediaObj *o = MediaObj::findByUUID(uuid);
				delete ui->list->takeItem(ui->list->row(it));
				if (o)
					o->deleteLater();
			}
			for (QListWidgetItem *it : headers)
				delete ui->list->takeItem(ui->list->row(it));
			headers.clear();
		} else if (box.clickedButton() != keep) {
			return;
		}
	}
	for (int i = 0; i < ui->list->count(); i++)
		if (ui->list->item(i)->data(TabRole).toString() == id)
			ui->list->item(i)->setData(TabRole, next);
	tabs.removeAt(index);
	normalizeGroups();
	showTab(currentTab == id ? next : currentTab);
	updateActions();
}

/* With its media, their groups and all their settings, hotkeys and MIDI
 * included. A media that plays is stopped: each board has its own output. */
void Mediaboard::moveTabToBoard(const QString &id, Mediaboard *target, bool inPlace)
{
	int index = 0;
	while (index < tabs.size() && tabs[index].id != id)
		index++;
	if (index >= tabs.size() || !target || target == this || target->deleted)
		return;

	storePositions();
	target->storePositions();
	QByteArray before = boardState(false), targetBefore = target->boardState(false);
	OBSDataAutoRelease state = obs_data_create_from_json(before.constData());
	OBSDataAutoRelease targetState = obs_data_create_from_json(targetBefore.constData());

	/* The tab */
	BPtr<char> uuid = os_generate_uuid();
	QString newId = QString(uuid.Get()).left(8);
	OBSDataArrayAutoRelease from = obs_data_get_array(state, "tabs");
	OBSDataArrayAutoRelease to = obs_data_get_array(targetState, "tabs");
	{
		OBSDataAutoRelease tab = obs_data_array_item(from, index);
		OBSDataAutoRelease copy = obs_data_create();
		obs_data_apply(copy, tab);
		obs_data_set_string(copy, "id", QT_TO_UTF8(newId));
		if (inPlace) /* of the empty tab of a new board */
			while (obs_data_array_count(to))
				obs_data_array_erase(to, 0);
		obs_data_array_push_back(to, copy);
		obs_data_array_erase(from, index);
	}

	/* What is in it; names are used once per board. */
	OBSDataArrayAutoRelease rows = obs_data_get_array(state, "rows");
	OBSDataArrayAutoRelease targetRows = obs_data_get_array(targetState, "rows");
	OBSDataArrayAutoRelease stay = obs_data_array_create();
	QSet<QString> mediaNames, groupNames;
	for (size_t i = 0; i < obs_data_array_count(targetRows); i++) {
		OBSDataAutoRelease row = obs_data_array_item(targetRows, i);
		bool header = obs_data_has_user_value(row, "header");
		(header ? groupNames : mediaNames).insert(QT_UTF8(obs_data_get_string(row, header ? "header" : "name")));
	}
	auto unique = [](QSet<QString> &names, const QString &name) {
		QString out = name;
		for (int n = 2; names.contains(out); n++)
			out = name + " " + QString::number(n);
		names.insert(out);
		return out;
	};
	QHash<QString, QString> groups;
	for (size_t i = 0; i < obs_data_array_count(rows); i++) {
		OBSDataAutoRelease row = obs_data_array_item(rows, i);
		if (QT_UTF8(obs_data_get_string(row, "tab")) != id) {
			obs_data_array_push_back(stay, row);
			continue;
		}
		obs_data_set_string(row, "tab", QT_TO_UTF8(newId));
		if (obs_data_has_user_value(row, "header")) {
			QString name = QT_UTF8(obs_data_get_string(row, "header"));
			groups.insert(name, unique(groupNames, name));
			obs_data_set_string(row, "header", QT_TO_UTF8(groups.value(name)));
		} else {
			QString name = QT_UTF8(obs_data_get_string(row, "name"));
			obs_data_set_string(row, "name", QT_TO_UTF8(unique(mediaNames, name)));
			/* The header comes before its media. */
			QString group = QT_UTF8(obs_data_get_string(row, "group"));
			obs_data_set_string(row, "group", QT_TO_UTF8(groups.value(group)));
		}
		obs_data_array_push_back(targetRows, row);
	}
	obs_data_set_array(state, "rows", stay);

	if (currentTab == id && tabs.size() > 1)
		currentTab = tabs[index > 0 ? index - 1 : 1].id;
	target->tabSettings[newId] = tabSettings[id];
	{
		OBSDataAutoRelease mixer = saveStrip(id);
		if (mixer) {
			obs_data_erase(mixer, "uuid");
			obs_data_erase(mixer, "name");
			target->tabSettings[newId].mixer = mixer.Get();
		}
	}
	/* The media keep their ids: first out of here, then into the other. */
	restoreState(obs_data_get_json(state));
	target->restoreState(obs_data_get_json(targetState));
	target->showTab(newId);
	showTab(currentTab);

	/* Nothing is left in a board that was made for this tab: it goes away. */
	const bool emptied = tabs.size() == 1 && from && !obs_data_array_count(from) && !boardId.isEmpty();
	/* leaves: nothing stays in the first one, which goes away too. */
	auto pair = [](const QByteArray &first, const QString &firstName, bool leaves, const QByteArray &second,
		       const QString &secondName) {
		OBSDataAutoRelease both = obs_data_create();
		OBSDataArrayAutoRelease list = obs_data_array_create();
		OBSDataAutoRelease one = obs_data_create_from_json(first.constData());
		obs_data_set_string(one, "board_name", QT_TO_UTF8(firstName));
		obs_data_set_bool(one, "board_leaves", leaves);
		obs_data_array_push_back(list, one);
		OBSDataAutoRelease two = obs_data_create_from_json(second.constData());
		obs_data_set_string(two, "board_name", QT_TO_UTF8(secondName));
		obs_data_array_push_back(list, two);
		obs_data_set_array(both, "boards", list);
		return QByteArray(obs_data_get_json(both));
	};
	QByteArray undo = pair(targetBefore, target->boardName, inPlace, before, boardName);
	QByteArray redo = pair(undoState, boardName, emptied, target->undoState, target->boardName);
	obs_frontend_add_undo_redo_action(QT_TO_UTF8(QTStr("UndoChange").arg(boardName)), undoCallback, undoCallback,
					  undo.constData(), redo.constData(), false);
	if (emptied)
		QTimer::singleShot(0, this, [this]() { destroyBoard(); });
}

/* The board that a dragged tab comes from, if it can be dropped here. */
Mediaboard *Mediaboard::boardOfDraggedTab(QDropEvent *event)
{
	if (!event->mimeData()->hasFormat(BoardTabs::mimeType()))
		return nullptr;
	for (Mediaboard *b : boards)
		if (!b->deleted && event->source() == b->tabBar)
			return b;
	return nullptr;
}

void Mediaboard::showTabMenu(int index, const QPoint &pos)
{
	QMenu menu(this);
	menu.addAction(MainStr("Rename"), this, [this, index]() { tabBar->rename(index); });

	QMenu *colors = menu.addMenu(QTStr("TabColor"));
	QString id = tabs[index].id;
	auto setColor = [this, id](const QColor &color) {
		for (BoardTabs::Tab &tab : tabs)
			if (tab.id == id)
				tab.color = color;
		updateTabs();
	};
	/* A line of colors, one click each. */
	QWidget *row = new QWidget(colors);
	QGridLayout *grid = new QGridLayout(row);
	grid->setContentsMargins(10, 6, 10, 6);
	grid->setSpacing(6);
	const char *names[] = {"#c0392b", "#d35400", "#c9a227", "#2e8b57", "#1f8a9e",
			       "#2f6fd0", "#7d4bc0", "#c2478f", "#7a5a44", "#6b7280"};
	for (int i = 0; i < 10; i++) {
		QColor color(names[i]);
		ColorSquare *button = new ColorSquare(color, tabs[index].color == color, row);
		connect(button, &QAbstractButton::clicked, &menu, [setColor, color, &menu]() {
			setColor(color);
			menu.close();
		});
		grid->addWidget(button, i / 5, i % 5);
	}
	QWidgetAction *action = new QWidgetAction(colors);
	action->setDefaultWidget(row);
	colors->addAction(action);
	colors->addAction(QTStr("OtherColor") + "...", this, [this, setColor, index]() {
		QColor color = QColorDialog::getColor(tabs.value(index).color, this, QTStr("TabColor"));
		if (color.isValid())
			setColor(color);
	});
	colors->addAction(QTStr("NoColor"), this, [setColor]() {
		      setColor(QColor());
	      })->setEnabled(tabs[index].color.isValid());

	menu.addSeparator();
	menu.addAction(QTStr("NewTab"), this, &Mediaboard::addTab);
	if (tabBar->canLeave()) {
		QMenu *others = menu.addMenu(QTStr("MoveToBoard"));
		if (tabs.size() > 1) {
			others->addAction(
				QTStr("NewBoard.Title"), this, [this, id]() { splitTab(id, this, Side::None); },
				Qt::QueuedConnection);
			others->addSeparator();
		}
		for (Mediaboard *b : boards) {
			if (b == this || b->deleted)
				continue;
			QPointer<Mediaboard> target = b;
			others->addAction(QString(b->boardName).replace("&", "&&"), this,
					  [this, id, target]() { moveTabToBoard(id, target); });
		}
	}
	menu.addAction(QTStr("DeleteTab") + (tabBar->count() > 1 ? "..." : ""), this, [this, index]() {
		    removeTab(index);
	    })->setEnabled(tabs.size() > 1);
	MenuGuard::watch(&menu);
	menu.exec(pos);
}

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
	/* The tabs follow each other; a media is in the tab of its group. */
	QHash<QString, int> places;
	for (int i = 0; i < tabs.size(); i++)
		places.insert(tabs[i].id, i);
	QString groupTab;
	for (QListWidgetItem *it : order) {
		if (!places.contains(it->data(TabRole).toString()))
			it->setData(TabRole, tabs.first().id);
		if (isGroupItem(it))
			groupTab = it->data(TabRole).toString();
		else if (!it->data(MediaRenameDelegate::MemberRole).toString().isEmpty())
			it->setData(TabRole, groupTab);
	}
	std::stable_sort(order.begin(), order.end(), [&](QListWidgetItem *a, QListWidgetItem *b) {
		return places.value(a->data(TabRole).toString()) < places.value(b->data(TabRole).toString());
	});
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
	const QString name = askName(this, QTStr("NewGroup"), QTStr("NewGroup.Text"), uniqueGroupName(QTStr("Group")));
	if (name.isEmpty())
		return;
	QListWidgetItem *header = addGroup(uniqueGroupName(name));
	normalizeGroups();
	ui->list->scrollToItem(header);
}

void Mediaboard::renameGroupInteractive(QListWidgetItem *header)
{
	if (!isGroupItem(header))
		return;
	const QString name = askName(this, QTStr("RenameGroup"), QTStr("NewGroup.Text"), header->text());
	if (name.isEmpty() || name == header->text())
		return;
	QString old = header->text();
	header->setText(uniqueGroupName(name));
	if (groupRuns.contains(old))
		groupRuns.insert(header->text(), groupRuns.take(old));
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

void Mediaboard::addMoveToTabMenu(QMenu *menu, const QList<QListWidgetItem *> &items)
{
	if (items.isEmpty())
		return;
	QMenu *sub = menu->addMenu(QTStr("MoveToTab"));
	for (const BoardTabs::Tab &tab : tabs) {
		QString id = tab.id;
		QAction *a = sub->addAction(QString(tab.name).replace("&", "&&"), this,
					    [this, items, id]() { moveToTab(items, id); });
		a->setEnabled(id != currentTab);
	}
	sub->addSeparator();
	sub->addAction(QTStr("NewTab"), this, [this, items]() {
		QString id = appendTab();
		moveToTab(items, id);
		showTab(id);
	});
}

void Mediaboard::addMoveToGroupMenu(QMenu *menu, const QList<QListWidgetItem *> &items)
{
	std::vector<QListWidgetItem *> headers;
	for (int i = 0; i < ui->list->count(); i++) {
		if (isGroupItem(ui->list->item(i)) && ui->list->item(i)->data(TabRole).toString() == currentTab)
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

	if (!cfg().allowOverlap) {
		QWidget *w = new QWidget(menu);
		QHBoxLayout *layout = new QHBoxLayout(w);
		layout->setContentsMargins(12, 3, 12, 3);
		QCheckBox *check = new QCheckBox(QTStr("AutoCrossfade"), w);
		check->setToolTip(QTStr("AutoCrossfade.Tip"));
		check->setChecked(cfg().autoCrossfade);
		layout->addWidget(check);
		QWidgetAction *checkAction = new QWidgetAction(menu);
		checkAction->setDefaultWidget(w);
		menu->addAction(checkAction);

		QWidget *d = new QWidget(menu);
		QGridLayout *grid = new QGridLayout(d);
		grid->setContentsMargins(12, 3, 12, 3);
		grid->setHorizontalSpacing(6);
		grid->setColumnStretch(1, 1);
		addMsRow(d, grid, 0, QTStr("CrossfadeDuration"), cfg().crossfadeMs, this,
			 [this](int v) { cfg().crossfadeMs = v; });
		QWidgetAction *duration = new QWidgetAction(menu);
		duration->setDefaultWidget(d);
		menu->addAction(duration);
		duration->setVisible(cfg().autoCrossfade);

		connect(check, &QCheckBox::toggled, menu, [this, own, duration](bool on) {
			cfg().autoCrossfade = on;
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
		for (const QString &u : tabUuids()) {
			MediaObj *o = MediaObj::findByUUID(u);
			if (o && ((o->getFadeIn() == 0 && o->getFadeOut() == 0) ||
				  (o->getFadeIn() == cfg().fadeInMs && o->getFadeOut() == cfg().fadeOutMs)))
				uuids << u;
		}
	}
	QAction *heading = menu->addAction(title);
	heading->setEnabled(false);
	*own << heading;
	if (boardDefault) {
		*own << addFadeWidget(menu, uuids, cfg().fadeInMs, cfg().fadeOutMs,
				      [this](bool in, int v) { (in ? cfg().fadeInMs : cfg().fadeOutMs) = v; });
		int withFade = 0;
		for (const QString &u : tabUuids())
			if (MediaObj *o = MediaObj::findByUUID(u))
				withFade += (o->getFadeIn() > 0 || o->getFadeOut() > 0);
		*own << menu->addSeparator();
		QAction *info = menu->addAction(QTStr("FadesCount").arg(withFade));
		info->setEnabled(false);
		*own << info;
		*own << menu->addAction(QTStr("ResetAllFades"), this, [this]() {
			if (!confirmed(this, QTStr("ResetAllFades"), QTStr("ConfirmResetFades")))
				return;
			for (const QString &u : tabUuids())
				if (MediaObj *o = MediaObj::findByUUID(u))
					o->setFades(0, 0);
			cfg().fadeInMs = cfg().fadeOutMs = 0;
		});
	} else {
		MediaObj *first = uuids.isEmpty() ? nullptr : MediaObj::findByUUID(uuids.first());
		*own << addFadeWidget(menu, uuids, first ? first->getFadeIn() : 0, first ? first->getFadeOut() : 0);
	}

	bool showOwn = cfg().allowOverlap || !cfg().autoCrossfade;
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
	addMsRow(
		w, grid, 0, QTStr("FadeIn"), in, this, [apply](int v) { apply(true, v); }, &spinIn);
	addMsRow(
		w, grid, 1, QTStr("FadeOut"), out, this, [apply](int v) { apply(false, v); }, &spinOut);

	/* Linked: moving one moves the other. */
	QCheckBox *link = new QCheckBox(QTStr("LinkFades"), w);
	link->setToolTip(QTStr("LinkFades.Tip"));
	link->setChecked(cfg().linkFades);
	connect(link, &QCheckBox::toggled, this, [this](bool on) { cfg().linkFades = on; });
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
			if (ui->list->previewShown())
				return true;
			if (ui->list->GetGridMode()) {
				/* The whole name, under the pad: not on its buttons. */
				QListWidgetItem *item = ui->list->itemUnder(static_cast<QHelpEvent *>(event)->pos());
				if (item && !isGroupItem(item)) {
					QRect pad = ui->list->itemRect(item);
					QWidget *view = ui->list->viewport();
					QToolTip::showText(view->mapToGlobal(pad.bottomLeft() - QPoint(0, 12)),
							   item->text(), view, pad);
				}
				return true;
			}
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

			/* The volume line of a waveform; a double click: 0 dB. */
			int onRow = -1, button = 0;
			const bool onButton = hitRowControl(e->position().toPoint(), &onRow, &button);
			if (MediaObj *line = e->button() == Qt::LeftButton && !onButton
						     ? lineUnder(e->position().toPoint())
						     : nullptr) {
				longPressTimer.stop();
				lineUuid = line->getUUID();
				lineY = (int)e->globalPosition().y();
				if (event->type() == QEvent::MouseButtonDblClick)
					setLevel(line, 1.0);
				linePlace = volumePlace(levelFor(line, sceneNow));
				showVolumeTip(levelFor(line, sceneNow), ui->list->viewport());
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
				QListWidgetItem *under = ui->list->itemUnder(pressPos);
				/* On a filmstrip, the volume has its line. */
				if (under && !filmRect(under).contains(pressPos))
					longPressTimer.start();
			}
			break;
		}
		case QEvent::MouseMove: {
			QMouseEvent *e = static_cast<QMouseEvent *>(event);
			if (!lineUuid.isEmpty()) {
				MediaObj *line = MediaObj::findByUUID(lineUuid);
				const double moved = lineY - e->globalPosition().y();
				/* As fine in a low filmstrip as in a high one. */
				const double most = std::max(100, line ? waveRect(findItem(line)).height() : 0);
				const double level = volumeAt(linePlace + moved / most);
				setLevel(line, level);
				showVolumeTip(level, ui->list->viewport());
				return true;
			}
			int onRow = -1, button = 0;
			const bool onLine = !e->buttons() && lineUnder(e->position().toPoint()) &&
					    !hitRowControl(e->position().toPoint(), &onRow, &button);
			if (onLine != lineCursor) {
				lineCursor = onLine;
				if (onLine)
					ui->list->viewport()->setCursor(Qt::SizeVerCursor);
				else
					ui->list->viewport()->unsetCursor();
			}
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
			if (!lineUuid.isEmpty()) {
				lineUuid.clear();
				QToolTip::hideText();
				return true;
			}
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
			QAbstractSpinBox *spin = static_cast<QAbstractSpinBox *>(obj);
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

	if (obj == counter) {
		if (event->type() == QEvent::Enter || event->type() == QEvent::Leave)
			QTimer::singleShot(0, this, &Mediaboard::updateTransport);
		else if (event->type() == QEvent::MouseButtonRelease &&
			 static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton && counter->underMouse())
			QTimer::singleShot(0, this, &Mediaboard::stopAll);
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

	if (!confirmed(this, MainStr("ConfirmRemove.Title"), MainStr("ConfirmRemove.Text").arg(name)))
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
		copy->getSceneVolumes() = obj->getSceneVolumes();
		copy->setSceneSwitch(obj->getSceneSwitch());
		copy->setSceneFade(obj->getSceneFade());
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
	menu->addAction(QTStr("Trim") + "...", this, [this, obj]() {
		    openTrimDialog(obj);
	    })->setEnabled(!isImageFile(obj->getPath()));
	menu->addAction(ui->actionDuplicate);
	addMoveToGroupMenu(menu, {item});
	addMoveToTabMenu(menu, {item});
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
		popup.addSeparator();
		addMenuBox(&popup, QTStr("Loop"), item->data(MediaRenameDelegate::LoopRole).toBool(),
			   [item](bool on) { item->setData(MediaRenameDelegate::LoopRole, on); });
		addImageTime(&popup, item);
		popup.addSeparator();
		addSortMenu(&popup, item);
		addFolderMenu(&popup, item);
		addMoveToTabMenu(&popup, {item});
		popup.addSeparator();
		QStringList members = groupUuids(item);
		MediaObj *first = members.isEmpty() ? nullptr : MediaObj::findByUUID(members.first());
		addTransitionMenu(&popup, members);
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
	if (hasSound(obj))
		addVolumeWidget(&popup, obj);
	popup.addSeparator();
	addTransitionMenu(&popup, {obj->getUUID()});
	addFadesMenu(&popup, {obj->getUUID()}, obj->getName());
	addHotkeyMenu(&popup, obj);
	addPositionMenu(&popup, item);
	addMediaSceneMenus(popup.addMenu(QTStr("Scenes")), {obj->getUUID()});
	popup.addSeparator();
	fillMediaMenu(popup.addMenu(QTStr("Media")), item);
	MenuGuard::watch(&popup);
	popup.exec(QCursor::pos());
}

/* A media of a source: what the Sources list can give to a board. */
struct SourceMedia {
	QString name, path;
	bool loop = false;
	float volume = 1.0f;
	QByteArray position;
};

static void addSourceMedia(QList<SourceMedia> &out, obs_sceneitem_t *item, bool inGroup)
{
	obs_source_t *src = obs_sceneitem_get_source(item);
	const QString id = QT_UTF8(obs_source_get_unversioned_id(src));
	OBSDataAutoRelease settings = obs_source_get_settings(src);
	QStringList paths;
	auto files = [&](const char *key) {
		OBSDataArrayAutoRelease list = obs_data_get_array(settings, key);
		for (size_t i = 0; i < obs_data_array_count(list); i++) {
			OBSDataAutoRelease d = obs_data_array_item(list, i);
			paths << QT_UTF8(obs_data_get_string(d, "value"));
		}
	};
	if (id == "ffmpeg_source" && obs_data_get_bool(settings, "is_local_file"))
		paths << QT_UTF8(obs_data_get_string(settings, "local_file"));
	else if (id == "image_source")
		paths << QT_UTF8(obs_data_get_string(settings, "file"));
	else if (id == "vlc_source")
		files("playlist");
	else if (id == "slideshow")
		files("files");

	for (const QString &path : paths) {
		if (!isSupportedFile(path) || !QFileInfo(path).isFile())
			continue;
		SourceMedia m;
		m.path = path;
		m.name = paths.size() == 1 ? QT_UTF8(obs_source_get_name(src)) : QFileInfo(path).fileName();
		m.loop = id == "ffmpeg_source" && obs_data_get_bool(settings, "looping");
		m.volume = std::clamp(obs_source_get_volume(src), 0.0f, 1.0f);
		if (!inGroup) { /* it shows at the same place */
			OBSDataAutoRelease place = obs_data_create();
			saveItemTransform(item, place);
			m.position = obs_data_get_json(place);
		}
		out << m;
	}
}

/* The sources selected in the Sources list of OBS that play or show files. */
static QList<SourceMedia> selectedSources()
{
	QList<SourceMedia> out;
	OBSSourceAutoRelease current = obs_frontend_preview_program_mode_active()
					       ? obs_frontend_get_current_preview_scene()
					       : obs_frontend_get_current_scene();
	obs_scene_t *scene = current ? obs_scene_from_source(current) : nullptr;
	if (!scene)
		return out;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			auto *list = static_cast<QList<SourceMedia> *>(param);
			if (!obs_sceneitem_is_group(item)) {
				if (obs_sceneitem_selected(item))
					addSourceMedia(*list, item, false);
				return true;
			}
			struct Group {
				QList<SourceMedia> *list;
				bool whole;
			} group{list, obs_sceneitem_selected(item)};
			obs_sceneitem_group_enum_items(
				item,
				[](obs_scene_t *, obs_sceneitem_t *child, void *p) {
					Group *g = static_cast<Group *>(p);
					if (g->whole || obs_sceneitem_selected(child))
						addSourceMedia(*g->list, child, true);
					return true;
				},
				&group);
			return true;
		},
		&out);
	std::reverse(out.begin(), out.end()); /* the top of the list first */
	return out;
}

static bool fromSourcesList(QDropEvent *event)
{
	return event->source() && event->source()->inherits("SourceTree");
}

void Mediaboard::dragEnterEvent(QDragEnterEvent *event)
{
	if (fromSourcesList(event) && !selectedSources().isEmpty()) {
		event->acceptProposedAction();
		return;
	}
	if (boardOfDraggedTab(event)) {
		event->acceptProposedAction();
		return;
	}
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
	showSide(Side::None);
	ui->list->showInsertion(nullptr);
	event->accept();
}

/* Near an edge of the list: a board of its own on this side. Elsewhere: with the
 * tabs of this board. */
Mediaboard::Side Mediaboard::sideAt(QDropEvent *event, Mediaboard *from)
{
	const Side join = from == this ? Side::None : Side::Center;
	QPointF pos = event->position();
	QRectF area(0, ui->list->y(), width(), height() - ui->list->y());
	if (!area.contains(pos) || (from == this && tabs.size() < 2))
		return join;
	double x = (pos.x() - area.left()) / area.width(), y = (pos.y() - area.top()) / area.height();
	std::pair<double, Side> sides[] = {{x, Side::Left}, {1 - x, Side::Right}, {y, Side::Top}, {1 - y, Side::Bottom}};
	auto nearest = *std::min_element(std::begin(sides), std::end(sides),
					 [](const auto &a, const auto &b) { return a.first < b.first; });
	return nearest.first < 0.3 ? nearest.second : join;
}

/* Like OBS does for its docks: where it would go. */
void Mediaboard::showSide(Side side)
{
	tabBar->setReceiving(side == Side::Center);
	if (side == Side::None || side == Side::Center) {
		if (sideMark)
			sideMark->hide();
		return;
	}
	if (!sideMark) {
		sideMark = new QWidget(this);
		sideMark->setAttribute(Qt::WA_TransparentForMouseEvents);
		sideMark->setStyleSheet("background: rgba(128, 160, 220, 90); border: 2px solid rgb(128, 160, 220);");
		sideMark->setAttribute(Qt::WA_StyledBackground);
	}
	QRect r = rect();
	if (side == Side::Left)
		r.setRight(r.center().x());
	else if (side == Side::Right)
		r.setLeft(r.center().x());
	else if (side == Side::Top)
		r.setBottom(r.center().y());
	else
		r.setTop(r.center().y());
	sideMark->setGeometry(r);
	sideMark->show();
	sideMark->raise();
}

/* Side::None: a window of its own. */
void Mediaboard::splitTab(const QString &id, Mediaboard *from, Side side)
{
	QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	Mediaboard *board = from;
	/* A board with this tab alone is only put there. */
	if (from->tabs.size() > 1) {
		QString name;
		for (int n = (int)all().size() + 1;; n++) {
			name = QTStr("Mediaboard") + " " + QString::number(n);
			if (std::none_of(boards.begin(), boards.end(),
					 [&](Mediaboard *b) { return b->boardName == name; }))
				break;
		}
		BPtr<char> uuid = os_generate_uuid();
		board = createBoard(QString(uuid.Get()).left(8), name);
		if (!board) {
			QMessageBox::warning(window, QTStr("NewBoard.Title"), QTStr("NewBoard.Failed"));
			return;
		}
		board->applyDefaults();
		board->createSource();
		from->moveTabToBoard(id, board, true);
	}

	placeBeside(board, side);
}

/* Docked on this side of this board; floating near it when it floats too. */
void Mediaboard::placeBeside(Mediaboard *board, Side side)
{
	QMainWindow *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	QDockWidget *here = qobject_cast<QDockWidget *>(parentWidget());
	QDockWidget *there = qobject_cast<QDockWidget *>(board->parentWidget());
	if (!here || !there || here == there)
		return;
	const QSize size = here->size();
	const bool wide = side == Side::Left || side == Side::Right;
	const bool first = side == Side::Left || side == Side::Top;
	if (side == Side::None || here->isFloating()) {
		there->setFloating(true);
		there->resize(size);
		QPoint place = here->mapToGlobal(QPoint(0, 0));
		if (side == Side::None)
			place += QPoint(40, 40);
		else if (wide)
			place.rx() += first ? -size.width() - 4 : size.width() + 4;
		else
			place.ry() += first ? -size.height() - 30 : size.height() + 30;
		there->move(place);
	} else {
		const Qt::Orientation way = wide ? Qt::Horizontal : Qt::Vertical;
		there->setFloating(false);
		window->splitDockWidget(here, there, way);
		if (first)
			window->splitDockWidget(there, here, way);
		const int half = (wide ? size.width() : size.height()) / 2;
		there->show();
		window->resizeDocks({here, there}, {half, half}, way);
	}
	there->show();
	there->raise();
}

/* Where something that comes from elsewhere is dropped. */
QListWidgetItem *Mediaboard::dropPlace(QDropEvent *event)
{
	QWidget *view = ui->list->viewport();
	QPoint pos = view->mapFrom(this, event->position().toPoint());
	return view->rect().contains(pos) ? ui->list->insertionAt(pos) : ui->list->currentItem();
}

/* The new media go after the current one: see add(). */
void Mediaboard::selectPlace(QListWidgetItem *place)
{
	ui->list->setProperty("clearing", true); /* see SceneTree::selectionChanged */
	ui->list->clearSelection();
	ui->list->setCurrentItem(place, QItemSelectionModel::NoUpdate);
	ui->list->setProperty("clearing", false);
}

void Mediaboard::dragMoveEvent(QDragMoveEvent *event)
{
	if (Mediaboard *from = boardOfDraggedTab(event)) {
		Side side = sideAt(event, from);
		showSide(side);
		if (side == Side::None)
			event->ignore();
		else
			event->acceptProposedAction();
		return;
	}
	ui->list->showInsertion(dropPlace(event));
	event->acceptProposedAction();
}

void Mediaboard::dropEvent(QDropEvent *event)
{
	showSide(Side::None);
	ui->list->showInsertion(nullptr);
	if (Mediaboard *from = boardOfDraggedTab(event)) {
		Side side = sideAt(event, from);
		if (side == Side::None)
			return;
		QString id = QString::fromUtf8(event->mimeData()->data(BoardTabs::mimeType()));
		event->acceptProposedAction();
		/* Once the drag is over. */
		QPointer<Mediaboard> self = this;
		QMetaObject::invokeMethod(
			from,
			[from, id, self, side]() {
				if (!self)
					return;
				if (side == Side::Center)
					from->moveTabToBoard(id, self);
				else
					self->splitTab(id, from, side);
			},
			Qt::QueuedConnection);
		return;
	}
	if (fromSourcesList(event)) {
		/* Copied: the source stays in its scene. (With "move", its list
		 * would take the row away.) */
		QList<SourceMedia> media = selectedSources();
		event->setDropAction(Qt::IgnoreAction);
		event->accept();
		QPointer<Mediaboard> self = this;
		selectPlace(dropPlace(event));
		QMetaObject::invokeMethod(
			this,
			[self, media]() {
				if (!self)
					return;
				for (const SourceMedia &m : media) {
					MediaObj *obj = self->add(m.name, m.path);
					obj->setVolume(m.volume);
					obj->setPosition(m.position);
					self->setMediaLoop(obj, m.loop);
					self->updateItemTooltip(obj);
				}
			},
			Qt::QueuedConnection);
		return;
	}
	selectPlace(dropPlace(event));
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

void MediaRenameDelegate::updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option,
					       const QModelIndex &index) const
{
	QStyleOptionViewItem line(option);
	SceneTree *tree = qobject_cast<SceneTree *>(parent());
	if (tree && !index.data(GroupRole).toBool())
		line.rect = tree->lineRect(option.rect);
	QStyledItemDelegate::updateEditorGeometry(editor, line, index);
}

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
/* The buttons never move: they keep the same place whether the media plays or
 * not. */
MediaRenameDelegate::Controls MediaRenameDelegate::layoutControls(const QRect &visible, bool grid, const QFont &font,
								  bool still, qlonglong length)
{
	Controls c;
	QRect r = visible.adjusted(1, 1, -1, -1);
	QFontMetrics fm(font);

	if (grid) {
		/* A line at the bottom of the tile: stop in the middle, between
		 * loop and play, and the time on the right. */
		const int h = 18, top = r.bottom() - 6 - h;
		const char *widest = length >= 6000000 ? "-000:00" : length >= 600000 ? "-00:00" : "-0:00";
		int tw = still ? 0 : fm.horizontalAdvance(widest) + 2;
		if (!still && r.width() < 3 * (h + 1) + tw + 12) {
			/* A narrow pad: the time above the buttons. */
			int size = std::min(h, (r.width() - 6) / 3);
			c.timer = QRect(r.left(), top - fm.height(), r.width() - 5, fm.height());
			c.stop = QRect(r.center().x() - size / 2, top + (h - size) / 2, size, size);
			c.icon = c.stop.translated(size + 1, 0);
			c.loop = c.stop.translated(-size - 1, 0);
			return c;
		}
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

double MediaRenameDelegate::lineAt(const QRect &wave, double level)
{
	return wave.bottom() - (wave.height() - 2) * volumePlace(level);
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
		c.setAlpha(195);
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
	/* Qt still draws the current one of a grid. */
	if (tree && tree->isRowHidden(index.row()))
		return;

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
		/* Its buttons, like those of a media in the list. */
		QVariant running = index.data(ProgressRole);
		bool active = running.isValid(), loopOn = index.data(LoopRole).toBool();
		bool usable = !index.data(StillRole).toBool();
		qlonglong total = index.data(LengthRole).toLongLong();
		Controls c = layoutControls(visible, false, option.font, false, total);
		if (usable && (active || mouseIn))
			tr.setRight(c.timer.left() - 4);
		else if (usable && loopOn)
			tr.setRight(c.loop.left() - 4);
		text = fm.elidedText(text, Qt::ElideRight, std::max(0, tr.width()));
		painter->drawText(tr, Qt::AlignLeft | Qt::AlignVCenter, text);
		if (usable) {
			bool paused = index.data(PausedRole).toBool();
			QColor quiet = fg, hoverBg = fg;
			quiet.setAlpha(195);
			hoverBg.setAlpha(50);
			if (active) {
				QColor accent = fg;
				accent.setAlpha(paused ? 153 : 255);
				painter->fillRect(QRect(r.left(), r.bottom() - 1, (int)(r.width() * running.toDouble()),
							2),
						  accent);
			}
			auto over = [&](const QRect &rect) {
				return mouseIn && rect.contains(mouse);
			};
			if (active || mouseIn) {
				drawGlyph(painter, c.icon, active && !paused ? Glyph::Pause : Glyph::Play,
					  active || over(c.icon) ? fg : quiet, over(c.icon), hoverBg);
				drawGlyph(painter, c.stop, Glyph::Stop, active || over(c.stop) ? fg : quiet,
					  over(c.stop), hoverBg);
				QString time = active      ? timerString(index.data(RemainingRole).toLongLong())
					       : total > 0 ? timerString(total).mid(1)
							   : QString();
				painter->setFont(option.font);
				painter->setPen(active ? fg : quiet);
				painter->drawText(c.timer, Qt::AlignRight | Qt::AlignVCenter, time);
			}
			if (active || mouseIn || loopOn)
				drawGlyph(painter, c.loop, Glyph::Loop, fg, over(c.loop), hoverBg, loopOn);
		}
		painter->restore();
		return;
	}

	int indent = indentFor(index, grid);

	/* The filmstrip, then the line of the list under it. */
	QRect film;
	if (tree && tree->stripsShown()) {
		film = tree->stripRect(visible, indent);
		if (!tree->lineOver()) {
			/* One background and one frame of the theme, for the
			 * filmstrip and its line together. */
			QStyleOptionViewItem panel(option);
			panel.rect = visible.adjusted(indent, 1, 0, 0);
			panel.text.clear();
			panel.icon = QIcon();
			const QWidget *widget = option.widget;
			QStyle *style = widget ? widget->style() : QApplication::style();
			style->drawControl(QStyle::CE_ItemViewItem, &panel, painter, widget);
		}
		visible = tree->lineRect(visible);
		QString path;
		qint64 start = 0, end = 0;
		int unused = 0;
		if (tree->mediaOf && tree->mediaOf(index, &path, &start, &end, &unused)) {
			const QVariant level = index.data(LevelRole);
			const double gain = level.isValid() ? level.toDouble() : 1.0;
			painter->drawPixmap(film.topLeft(),
					    MediaStrips::instance().render(path, film.size(),
									   painter->device()->devicePixelRatioF(),
									   start, end, gain));
			/* The volume: the peaks follow it. */
			QRect wave = film;
			wave.setTop(film.bottom() + 1 - MediaStrips::instance().waveHeight(path, film.height()));
			if (wave.height() >= 6) {
				const double y = lineAt(wave, gain);
				painter->fillRect(QRectF(wave.left(), y - 1, wave.width(), 3), QColor(0, 0, 0, 170));
				painter->fillRect(QRectF(wave.left(), y, wave.width(), 1), QColor(0xD8, 0xD8, 0xDC));
			}
		}
		const bool picked = option.state & QStyle::State_Selected;
		/* Under the mouse: the filmstrip lights up too, not only the line. */
		if (!picked && (option.state & QStyle::State_MouseOver))
			painter->fillRect(film, QColor(255, 255, 255, 38));
		painter->save();
		painter->setBrush(Qt::NoBrush);
		if (picked && tree->lineOver()) { /* no line to show it */
			painter->setPen(QPen(option.palette.color(QPalette::Text), 1));
			painter->drawRect(film.adjusted(0, 0, -1, -1));
			painter->drawRect(film.adjusted(1, 1, -2, -2));
		} else if (!picked) {
			painter->setPen(QPen(QColor(128, 128, 128, 90), 1));
			painter->drawRect(film.adjusted(0, 0, -1, -1));
		}
		painter->restore();
	}

	/* On the filmstrip: a plain dark label behind what is written and the
	 * buttons, so that they can be read on any picture (4:1 at least, on white). */
	const bool over = tree && tree->lineOver() && film.isValid();
	auto drawLabel = [&](QRect at) {
		at.setTop(visible.top() + 2);
		at.setBottom(visible.bottom() - 2);
		at = at.intersected(film.adjusted(2, 1, -2, -1));
		painter->save();
		painter->setRenderHint(QPainter::Antialiasing);
		painter->setPen(Qt::NoPen);
		painter->setBrush(QColor(18, 19, 23, 160));
		painter->drawRoundedRect(QRectF(at), 3, 3);
		painter->restore();
	};
	std::function<void()> drawName; /* after the elapsed time */
	auto finish = qScopeGuard([&]() {
		if (drawName)
			drawName();
	});

	const bool missing = index.data(MissingRole).toBool();
	auto drawMissing = [&](const QRectF &at) {
		painter->save();
		painter->setRenderHint(QPainter::Antialiasing);
		painter->setPen(Qt::NoPen);
		painter->setBrush(QColor(0xE8, 0x9A, 0x2C));
		painter->drawPolygon(QPolygonF({{at.center().x(), at.top()}, at.bottomRight(), at.bottomLeft()}));
		painter->setBrush(Qt::black);
		painter->drawRect(QRectF(at.center().x() - 0.7, at.top() + 4.5, 1.4, 3.6));
		painter->drawRect(QRectF(at.center().x() - 0.7, at.top() + 9, 1.4, 1.4));
		painter->restore();
	};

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

	const QFont font = grid ? tree->padFont() : option.font;
	Controls controls = layoutControls(visible, grid, font, still, length);

	/* Loop button on an idle media: when the loop is on, or on hover. */
	bool showLoop = !still && (active || loopOn || mouseIn);
	bool selected = option.state & QStyle::State_Selected;
	QColor fg = over ? QColor(Qt::white)
			 : option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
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
		painter->setFont(font);
		painter->setPen(fg);
		QFontMetrics fm(font);
		int side = pad.width() < 90 ? 3 : 6;
		QRect area = pad.toRect().adjusted(side, 5, -side, 0);
		/* As many lines as there is room for, above the buttons. */
		int room = std::max(1, ((int)pad.height() - 27) / fm.height());
		if (!timerText.isEmpty() && controls.timer.bottom() < controls.stop.top() && room > 1)
			room--; /* the time is there */
		area.setHeight(fm.height() * room);
		QTextLayout text(tree->shownName(index.data(Qt::DisplayRole).toString()), font);
		QTextOption wrap(Qt::AlignHCenter);
		wrap.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
		text.setTextOption(wrap);
		QStringList lines;
		text.beginLayout();
		for (QTextLine line = text.createLine(); line.isValid() && lines.size() < room;
		     line = text.createLine()) {
			line.setLineWidth(area.width());
			lines << text.text().mid(line.textStart(), line.textLength()).trimmed();
			if (lines.size() == room) /* the rest, shortened */
				lines.last() =
					fm.elidedText(text.text().mid(line.textStart()), Qt::ElideRight, area.width());
		}
		text.endLayout();
		painter->drawText(area, Qt::AlignCenter, lines.join("\n"));
		painter->restore();
		if (missing)
			drawMissing(QRectF(pad.left() + 4, pad.top() + 4, 13, 12));
	} else {
		/* Shorten long names ("...") to the visible width, keeping room
		 * for the buttons and the time when they are shown. */
		QStyleOptionViewItem opt(option);
		initStyleOption(&opt, index);
		if (tree)
			opt.text = tree->shownName(opt.text);
		opt.rect = visible.adjusted(indent + (missing ? 18 : 0), 0, 0, 0);
		QFontMetrics fm(opt.font);
		int left = visible.right() - 8;
		if (active || mouseIn)
			left = still ? controls.icon.left() : controls.timer.left();
		else if (showLoop)
			left = controls.loop.left();
		int reserved = visible.right() - left + 10 + indent;
		opt.text = tree && !tree->namesShown()
				   ? QString()
				   : fm.elidedText(opt.text, Qt::ElideRight, std::max(0, visible.width() - reserved));
		if (over) {
			const QFont plain = option.font;
			const int start = visible.left() + indent + 8;
			const int room = visible.right() - reserved + indent - start - (missing ? 18 : 0);
			const QString name = tree->namesShown()
						     ? QFontMetrics(plain).elidedText(
							       tree->shownName(index.data(Qt::DisplayRole).toString()),
							       Qt::ElideRight, std::max(0, room))
						     : QString();
			drawName = [=, &drawMissing, &drawLabel]() {
				const int mark = missing ? 18 : 0, wide = QFontMetrics(plain).horizontalAdvance(name);
				if (!mark && !wide)
					return;
				drawLabel(QRect(start - 5, visible.top(), mark + wide + 10, 1));
				if (missing)
					drawMissing(QRectF(start, visible.center().y() - 5, 13, 12));
				painter->save();
				painter->setFont(plain);
				painter->setPen(fg);
				painter->drawText(QRect(start + mark, visible.top(), wide + 2, visible.height()),
						  Qt::AlignLeft | Qt::AlignVCenter, name);
				painter->restore();
			};
		} else {
			const QWidget *widget = option.widget;
			QStyle *style = widget ? widget->style() : QApplication::style();
			if (film.isValid()) { /* its background is already there */
				const QRect at = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget);
				painter->save();
				painter->setFont(opt.font);
				painter->setPen(fg);
				painter->drawText(at.adjusted(4, 0, 4, 0),
						  Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, opt.text);
				painter->restore();
			} else {
				style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, widget);
			}
		}
		if (missing && !over)
			drawMissing(QRectF(visible.left() + indent + 6, visible.center().y() - 5, 13, 12));
	}

	QColor dimmed = fg; /* like a loop that is off */
	dimmed.setAlpha(over ? 200 : 195);
	auto drawTime = [&](const QColor &color) {
		painter->save();
		painter->setFont(font);
		painter->setPen(color);
		painter->drawText(controls.timer, Qt::AlignRight | Qt::AlignVCenter, timerText);
		painter->restore();
	};

	/* The label of the buttons, from this one, or from the time if it is
	 * written. */
	auto buttonsFrom = [&](const QRect &first) {
		const int left = timerText.isEmpty() ? first.left() - 4
						     : controls.timer.right() + 1 -
							       QFontMetrics(font).horizontalAdvance(timerText) - 6;
		return QRect(QPoint(left, 0), controls.loop.bottomRight() + QPoint(4, 0));
	};

	QVariant cue = index.data(CueRole);
	if (!active) {
		if (cue.isValid()) { /* where it will start */
			QRect r = grid             ? visible.adjusted(3, 3, -3, -3)
				  : film.isValid() ? film
						   : visible.adjusted(1 + indent, 1, -1, -1);
			QColor color = fg;
			int width = (int)(r.width() * cue.toDouble());
			color.setAlpha(35);
			painter->fillRect(QRect(r.left(), r.top(), width, r.height()), color);
			color.setAlpha(200);
			painter->fillRect(QRect(std::min(r.left() + width, r.right() - 1), r.top(), 2, r.height()),
					  color);
		}
		if (over && (mouseIn || showLoop))
			drawLabel(buttonsFrom(mouseIn ? (still ? controls.icon : controls.stop) : controls.loop));
		if (showLoop)
			drawGlyph(painter, controls.loop, Glyph::Loop, fg, mouseIn && controls.loop.contains(mouse),
				  hoverBg, loopOn);
		if (mouseIn) {
			bool over = controls.icon.contains(mouse);
			drawGlyph(painter, controls.icon, Glyph::Play, over ? fg : dimmed, over, hoverBg);
			const bool onStop = controls.stop.contains(mouse);
			if (!still)
				drawGlyph(painter, controls.stop, Glyph::Stop, onStop ? fg : dimmed, onStop, hoverBg);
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
	QRect r = grid             ? visible.adjusted(3, 3, -3, -3)
		  : film.isValid() ? film
				   : visible.adjusted(1 + indent, 1, -1, -1);

	/* Fill the item according to the elapsed time. */
	QColor fill = accent;
	fill.setAlpha(paused ? 35 : 55);
	QRect filled = r;
	filled.setWidth((int)(r.width() * progress));
	painter->fillRect(filled, fill);

	/* Thin progress bar at the bottom. */
	QRect bar(r.left(), r.bottom() - 2, (int)(r.width() * progress), 3);
	painter->fillRect(bar, accent);
	if (film.isValid() && !still) {
		painter->fillRect(QRect(std::min(filled.left() + filled.width(), film.right() - 1), film.top(), 2,
					film.height()),
				  accent);
	}

	if (over)
		drawLabel(buttonsFrom(still ? controls.icon : controls.stop));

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
	BoardOutput::missingFiles = &Mediaboard::missingFiles;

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
	registerStopAllHotkey();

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
	FileJobs::shutdown();
	MediaStrips::instance().shutdown();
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

/* ---------- A group plays its media one after the other ---------- */

static constexpr int DefaultImageTime = 5; /* seconds */

static int imageTime(QListWidgetItem *header)
{
	int seconds = header->data(ImageTimeRole).toInt();
	return (seconds > 0 ? seconds : DefaultImageTime) * 1000;
}

QListWidgetItem *Mediaboard::findGroup(const QString &name)
{
	for (int i = 0; i < ui->list->count(); i++)
		if (isGroupItem(ui->list->item(i)) && ui->list->item(i)->text() == name)
			return ui->list->item(i);
	return nullptr;
}

void Mediaboard::playGroup(QListWidgetItem *header)
{
	stopGroup(header->text());
	groupRuns.insert(header->text(), GroupRun());
	playInGroup(header, 0);
}

/* The next one that can play here, -1 at the end of the group. */
int Mediaboard::nextInGroup(QListWidgetItem *header, int from)
{
	const QStringList uuids = groupUuids(header);
	const bool loop = header->data(MediaRenameDelegate::LoopRole).toBool();
	for (int k = 0; k < uuids.size(); k++) {
		int i = from + k;
		if (i >= uuids.size() && !loop)
			break;
		i %= (int)uuids.size();
		MediaObj *obj = MediaObj::findByUUID(uuids[i]);
		if (obj && QFileInfo::exists(obj->getPath()) && !outputExcluded &&
		    !excludedOn(tabOf(uuids[i]), sceneNow) && (allowedHere(obj) || obj->getDimPercent() > 0))
			return i;
	}
	return -1;
}

/* From this one: the first that can play here. False: the group is over. */
bool Mediaboard::playInGroup(QListWidgetItem *header, int from)
{
	const QString name = header->text();
	const QStringList uuids = groupUuids(header);
	const QString previous = groupRuns.value(name).uuid;
	OBSSource old = sourceForUuid(previous);

	int i = nextInGroup(header, from);
	MediaObj *obj = i >= 0 ? MediaObj::findByUUID(uuids[i]) : nullptr;
	if (!obj) {
		groupRuns.remove(name);
		if (old && (isStillSource(old) || keepers.count(old)))
			requestStop(old, false);
		return false;
	}

	GroupRun &run = groupRuns[name];
	run.uuid = uuids[i];
	run.index = i;
	run.startedAt = QDateTime::currentMSecsSinceEpoch();
	run.seen = run.held = false;
	const int left = run.parted;
	play(obj);
	/* What left with a change of scene doesn't come back with the next one. */
	if (left)
		if (obs_source_t *src = sourceForUuid(uuids[i]))
			part(src, left == SceneSound, left == ScenePicture, 0);

	/* The previous one stays until the new one can be seen. */
	obs_source_t *now = sourceForUuid(uuids[i]);
	if (old && now && old != now && isOwnSource(old)) {
		std::vector<obs_source_t *> &olds = replaces[now];
		if (std::find(olds.begin(), olds.end(), old.Get()) == olds.end())
			olds.push_back(old);
	}
	return true;
}

/* Its last picture must stay: another media of its group follows. */
bool Mediaboard::keepsLast(const QString &uuid)
{
	return std::any_of(groupRuns.begin(), groupRuns.end(),
			   [&](const GroupRun &run) { return run.uuid == uuid || run.nextUuid == uuid; });
}

bool Mediaboard::preloaded(const QString &uuid)
{
	return std::any_of(groupRuns.begin(), groupRuns.end(),
			   [&](const GroupRun &run) { return run.next && run.nextUuid == uuid; });
}

/* Opens the next media ahead, and holds it on its first picture. */
void Mediaboard::preloadNext(GroupRun &run, QListWidgetItem *header, int from)
{
	int i = nextInGroup(header, from);
	QString uuid = i >= 0 ? groupUuids(header).value(i) : QString();
	MediaObj *obj = uuid.isEmpty() || uuid == run.uuid ? nullptr : MediaObj::findByUUID(uuid);
	if (!obj || isImageFile(obj->getPath())) {
		run.next = nullptr;
		run.nextUuid.clear();
		return;
	}
	if (run.next && run.nextUuid == uuid) {
		if (obs_source_media_get_state(run.next) == OBS_MEDIA_STATE_PLAYING)
			obs_source_media_play_pause(run.next, true);
		return;
	}
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_bool(settings, "is_local_file", true);
	obs_data_set_string(settings, "local_file", QT_TO_UTF8(obj->getPath()));
	obs_data_set_bool(settings, "looping", false);
	obs_data_set_bool(settings, "restart_on_activate", false);
	obs_data_set_bool(settings, "clear_on_media_end", false);
	QString name = QString("%1 (%2)").arg(QTStr("Mediaboard"), obj->getName());
	OBSSourceAutoRelease source = obs_source_create_private("ffmpeg_source", QT_TO_UTF8(name), settings);
	run.next = source.Get();
	run.nextUuid = uuid;
}

/* What just started can be seen, or heard. */
bool Mediaboard::hasPicture(obs_source_t *src)
{
	/* A file that can't be read must not hold the others. */
	auto begin = startedAt.find(src);
	qint64 since = begin == startedAt.end() ? 0 : QDateTime::currentMSecsSinceEpoch() - begin->second;
	if (begin == startedAt.end() || since > 3000)
		return true;
	if (pendingStarts.count(src))
		return false;
	if (isStillSource(src))
		return obs_source_get_width(src) > 0 && since >= 80;
	obs_media_state state = obs_source_media_get_state(src);
	if (state == OBS_MEDIA_STATE_PAUSED) /* not the one that was held ready */
		return since >= 500;
	if (state != OBS_MEDIA_STATE_PLAYING)
		return false;
	/* A little later than what OBS says: it is drawn at its next frame. */
	return isAudioFile(pathForSource(src)) || (obs_source_get_width(src) > 0 && timeOf(src) >= 40 && since >= 80);
}

void Mediaboard::stopGroup(const QString &name)
{
	auto run = groupRuns.find(name);
	if (run == groupRuns.end())
		return;
	QString uuid = run->uuid;
	groupRuns.erase(run);
	if (obs_source_t *src = sourceForUuid(uuid))
		requestStop(src);
}

void Mediaboard::pauseGroup(const QString &name)
{
	auto run = groupRuns.find(name);
	if (run == groupRuns.end())
		return;
	obs_source_t *src = sourceForUuid(run->uuid);
	if (!src)
		return;
	if (!isStillSource(src)) {
		togglePause(MediaObj::findByUUID(run->uuid));
		return;
	}
	/* A picture: its time stops. */
	qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (run->held)
		run->startedAt = now - run->shownFor;
	else
		run->shownFor = now - run->startedAt;
	run->held = !run->held;
}

void Mediaboard::endRunAt(const QString &uuid)
{
	for (auto it = groupRuns.begin(); it != groupRuns.end();)
		it = it->uuid == uuid ? groupRuns.erase(it) : std::next(it);
}

void Mediaboard::tickGroups(qint64 now)
{
	for (const QString &name : groupRuns.keys()) {
		QListWidgetItem *header = findGroup(name);
		if (!header) {
			groupRuns.remove(name);
			continue;
		}
		GroupRun &run = groupRuns[name];
		const QStringList uuids = groupUuids(header);
		int at = (int)uuids.indexOf(run.uuid);
		/* Taken out of the group: what followed it has its place now. */
		const int next = at >= 0 ? at + 1 : run.index;
		if (at >= 0)
			run.index = at;

		obs_source_t *src = sourceForUuid(run.uuid);
		if (src && isStillSource(src)) {
			qint64 left = imageTime(header) - (now - run.startedAt);
			if (!run.held && left <= 0)
				playInGroup(header, next);
			else if (!run.held && left < 2000)
				preloadNext(run, header, next);
			continue;
		}

		obs_media_state state = src ? obs_source_media_get_state(src) : OBS_MEDIA_STATE_NONE;
		if (state == OBS_MEDIA_STATE_PLAYING) {
			run.seen = true;
			run.failed = 0;
			MediaObj *playing = MediaObj::findByUUID(run.uuid);
			int64_t stop = obs_source_media_get_duration(src);
			if (playing && playing->getTrimEnd() > 0)
				stop = stop > 0 ? std::min(stop, playing->getTrimEnd()) : playing->getTrimEnd();
			int64_t ahead = 2000 + (cfgFor(src).crossfades() ? cfgFor(src).crossfadeMs : 0);
			if (playing && !playing->loopEnabled() && stop > 0 && stop - timeOf(src) < ahead)
				preloadNext(run, header, next);
			/* Automatic crossfade: the next one starts before the end. */
			const TabSettings &tab = cfgFor(src);
			MediaObj *obj = MediaObj::findByUUID(run.uuid);
			bool last = next >= uuids.size() && !header->data(MediaRenameDelegate::LoopRole).toBool();
			if (!tab.crossfades() || !obj || obj->loopEnabled() || last || pendingStarts.count(src))
				continue;
			int64_t end = obs_source_media_get_duration(src);
			if (obj->getTrimEnd() > 0)
				end = end > 0 ? std::min(end, obj->getTrimEnd()) : obj->getTrimEnd();
			if (uuids.size() > 1 && end - obj->getTrimStart() > 2 * tab.crossfadeMs &&
			    end - timeOf(src) <= tab.crossfadeMs)
				playInGroup(header, next);
			continue;
		}
		if (state == OBS_MEDIA_STATE_PAUSED || (src && pendingStarts.count(src) && now - run.startedAt < 5000))
			continue;
		/* Over; or it never started. */
		if (!run.seen) {
			if (now - run.startedAt < 3000)
				continue;
			if (++run.failed >= uuids.size()) {
				groupRuns.remove(name);
				continue;
			}
		}
		playInGroup(header, next);
	}
}

/* From this media to the end, in ms; those not measured yet are missing. */
qlonglong Mediaboard::groupLength(QListWidgetItem *header, int from)
{
	qlonglong total = 0;
	const QStringList uuids = groupUuids(header);
	for (int i = from; i < uuids.size(); i++) {
		MediaObj *obj = MediaObj::findByUUID(uuids[i]);
		if (!obj)
			continue;
		QString path = obj->getPath();
		if (isImageFile(path)) {
			total += imageTime(header);
			continue;
		}
		auto known = lengthCache.constFind(path);
		if (known == lengthCache.constEnd()) {
			if (QFileInfo::exists(path))
				requestLength(path);
			continue;
		}
		int64_t end = known->length;
		if (end > 0 && obj->getTrimEnd() > 0)
			end = std::min(end, obj->getTrimEnd());
		total += std::max<int64_t>(0, end - obj->getTrimStart());
	}
	return total;
}

/* The state of the groups, on their rows. */
void Mediaboard::updateGroupRows()
{
	auto put = [](QListWidgetItem *item, int role, const QVariant &value) {
		if (item->data(role) != value)
			item->setData(role, value);
	};
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	for (int i = 0; i < ui->list->count(); i++) {
		QListWidgetItem *header = ui->list->item(i);
		if (!isGroupItem(header))
			continue;
		const QStringList uuids = groupUuids(header);
		put(header, MediaRenameDelegate::StillRole, uuids.isEmpty()); /* no buttons */
		auto run = groupRuns.constFind(header->text());
		if (run == groupRuns.constEnd()) {
			for (int role : {MediaRenameDelegate::ProgressRole, MediaRenameDelegate::RemainingRole,
					 MediaRenameDelegate::PausedRole})
				put(header, role, QVariant());
			continue;
		}
		qlonglong left = 0;
		bool paused = run->held;
		MediaObj *obj = MediaObj::findByUUID(run->uuid);
		QListWidgetItem *item = obj ? findItem(obj) : nullptr;
		if (obj && isImageFile(obj->getPath())) {
			left = imageTime(header) - (run->held ? run->shownFor : now - run->startedAt);
		} else if (item) {
			left = item->data(MediaRenameDelegate::RemainingRole).toLongLong();
			paused = item->data(MediaRenameDelegate::PausedRole).toBool();
		}
		left = std::max<qlonglong>(0, left);
		/* A media in loop: nobody knows when the next ones come. */
		if (!obj || !obj->loopEnabled())
			left += groupLength(header, run->index + 1);
		qlonglong total = std::max<qlonglong>(1, groupLength(header, 0));
		put(header, MediaRenameDelegate::ProgressRole,
		    std::clamp(1.0 - (double)left / (double)total, 0.0, 1.0));
		put(header, MediaRenameDelegate::RemainingRole, left);
		put(header, MediaRenameDelegate::PausedRole, paused);
	}
}

void Mediaboard::addImageTime(QMenu *menu, QListWidgetItem *header)
{
	QWidget *line = new QWidget(menu);
	QHBoxLayout *layout = new QHBoxLayout(line);
	layout->setContentsMargins(12, 3, 12, 3);
	layout->addWidget(new QLabel(QTStr("ImageTime"), line));
	layout->addStretch(1);
	QSpinBox *spin = new QSpinBox(line);
	spin->setRange(1, 3600);
	spin->setSuffix(" s");
	spin->setValue(imageTime(header) / 1000);
	layout->addWidget(spin);
	connect(spin, &QSpinBox::valueChanged, this, [header](int v) { header->setData(ImageTimeRole, v); });
	QWidgetAction *action = new QWidgetAction(menu);
	action->setDefaultWidget(line);
	menu->addAction(action);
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
	if (!confirmed(this, QTStr("DeleteGroupAndMedia"),
		       QTStr("ConfirmDeleteGroupAndMedia").arg(header->text()).arg(members.size())))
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
		if (std::any_of(uuids.begin(), uuids.end(),
				[this](const QString &u) { return hasSound(MediaObj::findByUUID(u)); }))
			addPercentWidget(
				sub, QTStr("DimOutside"), 100, [first]() { return first ? first->getDimPercent() : 0; },
				[this, uuids](int v) {
					for (const QString &u : uuids)
						if (MediaObj *o = MediaObj::findByUUID(u))
							o->setDimPercent(v);
					applyOutput();
				});
		if (include) {
			addMenuBox(sub, QTStr("AutoPlayOnInclude"), first && first->getAutoPlay(), [uuids](bool on) {
				for (const QString &u : uuids)
					if (MediaObj *o = MediaObj::findByUUID(u))
						o->setAutoPlay(on);
			});
		}
	}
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
			small = clockText(shownTime(src));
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
		int room = toolbarRoom({timeAction, spacerAction, playingLabelAction, countAction}) - 14 -
			   (playingLabelAction->isVisible() ? 30 : 0) - (countAction->isVisible() ? 44 : 0);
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
