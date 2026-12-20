#pragma once

#include <QWidget>

#include <obs.hpp>

#include <QPointer>
#include <QStyledItemDelegate>
#include <QTimer>

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class MediaControls;
class MediaObj;
class QLabel;
class QListWidgetItem;
class QMenu;
class SceneTree;
class Ui_Mediaboard;

class VolumeOverlay;

class Mediaboard : public QWidget {
	Q_OBJECT

private:
	QString prevPath;
	std::unique_ptr<Ui_Mediaboard> ui;

	MediaObj *getCurrentMediaObj();
	QListWidgetItem *findItem(MediaObj *obj);

	OBSSourceAutoRelease source;

	bool actionsEnabled = false;

	QAction *renameMedia = nullptr;

	/* Extra "voices": additional hidden sources used to play several sounds
	 * at the same time. The main source (output channel 63) keeps the media
	 * controls; voices use output channels 62 and below. */
	struct Voice {
		OBSSourceAutoRelease source;
		QString uuid;
		QString path;
		bool still = false; /* picture (image_source) */
	};

	/* Playback engine: fades (gain multiplier per playing source), trim
	 * start/end, and the "one sound at a time" mode. */
	struct Fade {
		double from = 1.0;
		double to = 1.0;
		qint64 start = 0;
		int duration = 0;
		bool stopAfter = false;
	};
	std::map<obs_source_t *, double> gainFactor;
	std::map<obs_source_t *, Fade> fades;
	std::map<obs_source_t *, qint64> pendingStarts;
	std::map<obs_source_t *, qint64> seekIssued;
	std::map<obs_source_t *, int> retries;
	std::set<obs_source_t *> unseekable;
	std::map<obs_source_t *, int> seekCount;
	bool loadingMedia = false;
	struct Handoff {
		int64_t time;
		double gain;
		qint64 at;
		bool seeked = false;
	};
	std::map<obs_source_t *, Handoff> handoffs;
	QListWidgetItem *movedItem = nullptr;
	QLabel *timeLabel = nullptr;
	void normalizeGroups();
	void handleDrop();
	bool seekBarShown = false;
	bool contextGear = false;
	QString sceneNow;
	void handOffMain();
	bool isProblemMedia(MediaObj *obj, obs_source_t *src);
	void updateSeekBar();
	QStringList groupUuids(QListWidgetItem *header);
	QStringList allMediaUuids();
	void removeGroupWithMedia(QListWidgetItem *header);
	void addMediaSceneMenus(QMenu *menu, const QStringList &uuids);
	void addPercentWidget(QMenu *menu, const QString &label, int max, std::function<int()> get,
			      std::function<void(int)> set);
	void addFadeWidget(QMenu *menu, const QStringList &uuids, int in, int out,
			   std::function<void(bool, int)> onChange = nullptr);
	QTimer engineTimer;
	int fadeInMs = 0;
	int fadeOutMs = 0;
	QString uuidForSource(obs_source_t *src);
	bool isOwnSource(obs_source_t *src);
	void forgetSource(obs_source_t *src);
	void beginStart(obs_source_t *src);
	void requestStop(obs_source_t *src, bool immediateIfFading = true);
	void hardStop(obs_source_t *src);
	void startFade(obs_source_t *src, double to, int ms, bool stopAfter);
	void applyGain(obs_source_t *src);
	void engineTick();
	void fadeStopOthers(const QString &keepUuid);
	std::vector<obs_source_t *> activeSources();
	void setCoverFilter(obs_source_t *src, const QString &path);
	void openTrimDialog(MediaObj *obj);
	void togglePause(MediaObj *obj);
	int fadeInFor(obs_source_t *src);
	int fadeOutFor(obs_source_t *src);
	bool isStillSource(obs_source_t *src);
	QString pathForSource(obs_source_t *src);
	void setFadeOpacity(obs_source_t *src, double factor);
	void setMediaLoop(MediaObj *obj, bool loop);
	QString currentSceneName();
	bool allowedHere(MediaObj *obj);
	std::set<std::string> includeScenes;
	void addSceneChecklist(QMenu *menu, std::function<bool(const std::string &)> isChecked,
			       std::function<void(const std::string &, bool)> setChecked);
	void addMediaFadeWidget(QMenu *menu, MediaObj *obj);
	void exportBoard();
	void importBoard();
	bool loadImported(obs_data_t *data, const QString &file);

	/* Groups ("sound banks"): header rows in the list; the sounds below a
	 * header belong to it. A header can be collapsed. */
	bool isGroupItem(QListWidgetItem *item);
	QListWidgetItem *addGroup(const QString &name, bool collapsed = false);
	QString uniqueGroupName(const QString &base);
	void applyGroupVisibility();
	void toggleGroup(QListWidgetItem *header);
	QListWidgetItem *groupOf(QListWidgetItem *item);
	void moveToGroup(QListWidgetItem *item, QListWidgetItem *header);
	void newGroupInteractive();
	void renameGroupInteractive(QListWidgetItem *header);
	void removeGroup(QListWidgetItem *header);
	void addMoveToGroupMenu(QMenu *menu, QListWidgetItem *item);

	/* Hidden scene holding the mediaboard sources: it is what goes to the
	 * output channel, so the cover art can be moved/resized. While "show
	 * hidden scene" is on, a public copy is used (visible in Scenes). */
	OBSSceneAutoRelease scene;
	OBSSceneAutoRelease shownScene;
	OBSSignal shownRemovedSignal;
	OBSDataAutoRelease savedTransform;
	obs_scene_t *activeScene();
	void ensureMainItem();
	void addVoiceItem(obs_source_t *voice);
	void removeSourceItems(obs_source_t *src);
	void setSceneShown(bool show);
	void hideSceneNow();
	QString uniqueSourceName(const QString &base);

	/* Long press on a sound: volume bar over the row. */
	QTimer longPressTimer;
	QTimer overlayHideTimer;
	QPoint pressPos;
	QString overlayUuid;
	bool volumeDragging = false;
	VolumeOverlay *volumeOverlay = nullptr;
	void showVolumeOverlay();
	void hideVolumeOverlay();

	MediaObj *findByName(const QString &name);
	QString getDefaultString(QString name = "");
	void renameBoard();
	void deleteBoard();
	std::vector<Voice> voices;
	QString mainUuid;
	bool allowOverlap = false;
	std::set<std::string> excludeScenes;
	bool outputExcluded = false;

	QTimer progressTimer;
	QMenu *gearMenu = nullptr;
	QLabel *playingLabel = nullptr;
	QAction *playingLabelAction = nullptr;
	QAction *spacerAction = nullptr;
	QAction *stopAllAction = nullptr;

	void buildGearMenu();
	bool isMainActive();
	obs_source_t *playOnVoice(MediaObj *obj);
	void syncVoiceWithMain(obs_source_t *voice);
	void removeVoice(size_t idx);
	void clearVoices();
	void applyOutput();
	void openFilters();
	void bindControls();

	bool hoverStopAll = false;
	bool clickSelectMode = false;
	bool doubleClickToggle = true;
	bool hideCovers = false;
	qint64 lastDoubleClickAt = 0;
	QTimer pendingSeekTimer;
	QString pendingSeekUuid;
	double pendingSeekFraction = 0.0;
	void doSeek(const QString &uuid, double fraction);
	void applyCoverFilter();
	obs_source_t *sourceForUuid(const QString &uuid);

	/* Pause / stop buttons drawn on a playing row. */
	int hoverRow = -1;
	int hoverPart = 0;
	bool swallowRelease = false;
	bool hitRowControl(const QPoint &pos, int *row, int *part);
	void rowControlClicked(int row, int part);
	qint64 selectionChangedAt = 0;
	QWidget *stopAllButton = nullptr;

	/* Per-sound volume, applied with a gain filter on the playing source. */
	void setSourceGain(obs_source_t *src, float volume);
	void applyVolume(MediaObj *obj);
	void updateItemTooltip(MediaObj *obj);
	void addVolumeWidget(QMenu *menu, MediaObj *obj);

	bool isSoundPlaying(MediaObj *obj);
	void stopSound(MediaObj *obj);
	void toggle(MediaObj *obj);

private slots:
	void on_list_itemClicked();
	void on_actionAdd_triggered();
	void on_actionRemove_triggered();
	void on_actionEdit_triggered();
	void updateActions();
	void on_list_customContextMenuRequested(const QPoint &pos);
	void on_actionDuplicate_triggered();

	MediaObj *add(const QString &name, const QString &path);
	void play(MediaObj *obj);

	void editMediaName();
	void mediaNameEdited(QWidget *editor);

	void itemRenamed(MediaObj *obj);

	void updateProgress();
	void stopAll();

public:
	Mediaboard(const QString &id, const QString &name, int channel, QWidget *parent = nullptr);
	~Mediaboard();

	QString boardId;   /* empty for the first (original) mediaboard */
	QString boardName;
	QString dockId;
	int outputChannel = 63;
	void setBoardName(const QString &name);

	/* obs-websocket vendor requests (Companion, Stream Deck...). */
	MediaObj *findSound(const QString &nameOrUuid);
	bool remoteCommand(const QString &command, MediaObj *obj);
	void describe(obs_data_t *out);
	void destroyBoard();

	OBSDataArray saveMedia();
	void loadMedia(OBSDataArray array);
	void loadSource(OBSData saveData);
	void clear();

	void save(OBSData saveData);
	void load(OBSData saveData);

	void createSource();
	void sceneChanged();

protected:
	virtual bool eventFilter(QObject *obj, QEvent *event) override;
	virtual void dragEnterEvent(QDragEnterEvent *event) override;
	virtual void dragLeaveEvent(QDragLeaveEvent *event) override;
	virtual void dragMoveEvent(QDragMoveEvent *event) override;
	virtual void dropEvent(QDropEvent *event) override;
};

class MediaRenameDelegate : public QStyledItemDelegate {
	Q_OBJECT

public:
	MediaRenameDelegate(QObject *parent);
	virtual void setEditorData(QWidget *editor, const QModelIndex &index) const override;
	virtual void paint(QPainter *painter, const QStyleOptionViewItem &option,
			   const QModelIndex &index) const override;

	static constexpr int ProgressRole = Qt::UserRole + 1;  // double 0..1, absent if not playing
	static constexpr int RemainingRole = Qt::UserRole + 2; // remaining ms
	static constexpr int PausedRole = Qt::UserRole + 3;    // bool
	static constexpr int GroupRole = Qt::UserRole + 4;     // bool: group header row
	static constexpr int CollapsedRole = Qt::UserRole + 5; // bool: header collapsed
	static constexpr int LoopRole = Qt::UserRole + 6;      // bool: loop enabled
	static constexpr int StillRole = Qt::UserRole + 7;     // bool: still image (no time)
	static constexpr int MemberRole = Qt::UserRole + 8;    // QString: group of a media ("" = none)

	enum Part { PartNone = 0, PartIcon = 1, PartStop = 2, PartLoop = 3, PartArrow = 4, PartPlay = 5 };
	struct Controls {
		QRect icon;
		QRect stop;
		QRect loop;
		QRect timer;
	};
	static Controls layoutControls(const QRect &visible, bool grid, const QFont &font, const QString &timerText);
	/* Left offset of a media row inside a group (list mode). */
	static int indentFor(const QModelIndex &index, bool grid);
	/* Expand/collapse arrow of a group header. */
	static QRect arrowRect(const QRect &visible);
	static QString timerString(qlonglong remainingMs);

protected:
	virtual bool eventFilter(QObject *editor, QEvent *event) override;
};
