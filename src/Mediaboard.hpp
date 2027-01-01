#pragma once

#include "audio/DeviceOutput.hpp"
#include "components/BoardTabs.hpp"
#include "components/SceneTree.hpp"

#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QTimer>
#include <QList>
#include <QWidget>

#include <obs.hpp>

#include <QPointer>
#include <QStyledItemDelegate>
#include <QTimer>

#include <atomic>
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
class QCheckBox;
class QSlider;
class QToolButton;
class Ui_Mediaboard;

class VolumeOverlay;

class Mediaboard : public QWidget {
	Q_OBJECT

private:
	QString prevPath;
	std::unique_ptr<Ui_Mediaboard> ui;

	MediaObj *getCurrentMediaObj();
	QListWidgetItem *findItem(MediaObj *obj);

	/* What the board shows (see BoardOutput), and the media it plays;
	 * the other media playing at the same time are in voices. */
	OBSSourceAutoRelease source;
	OBSSourceAutoRelease player;

	bool actionsEnabled = false;
	bool deleted = false; /* see deleteBoard */

	QAction *renameMedia = nullptr;

	/* Extra "voices": additional hidden sources used to play several sounds
	 * at the same time. */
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

	void releaseMain();
	void startNow(MediaObj *obj, bool forceVoice);

	/* New media -> the ones it replaces: they fade out when it really starts. */
	std::map<obs_source_t *, std::vector<obs_source_t *>> replaces;

	std::set<obs_source_t *> opaqueUnder;

	std::map<obs_source_t *, quint64> startOrder;
	quint64 startCounter = 0;
	void applyStacking();
	QList<QListWidgetItem *> movedItems;
	QLabel *timeLabel = nullptr;
	void normalizeGroups();
	void handleDrop();
	QMenu *addMenu = nullptr; /* + button */
	void fillAddMenu(QMenu *menu);
	QString sceneNow;
	void updateSeekBar();
	QStringList groupUuids(QListWidgetItem *header);
	/* A group that plays: its media one after the other, by name. */
	struct GroupRun {
		QString uuid; /* the one that plays now */
		int index = 0;
		qint64 startedAt = 0;
		bool seen = false; /* it really started */
		int failed = 0;
		bool held = false; /* a picture in pause */
		qint64 shownFor = 0;
		int parted = 0; /* what stays of its media since a change of scene */
		/* The one after it, opened ahead */
		OBSSource next;
		QString nextUuid;
	};
	QHash<QString, GroupRun> groupRuns;
	std::set<obs_source_t *> keepers; /* their last picture stays, see keepsLast */
	bool mainKeeps = false;
	std::map<obs_source_t *, qint64> startedAt;
	int nextInGroup(QListWidgetItem *header, int from);
	bool keepsLast(const QString &uuid);
	bool preloaded(const QString &uuid);
	void preloadNext(GroupRun &run, QListWidgetItem *header, int from);
	bool hasPicture(obs_source_t *src);
	QListWidgetItem *findGroup(const QString &name);
	void playGroup(QListWidgetItem *header);
	bool playInGroup(QListWidgetItem *header, int from);
	void stopGroup(const QString &name);
	void pauseGroup(const QString &name);
	void endRunAt(const QString &uuid);
	void tickGroups(qint64 now);
	qlonglong groupLength(QListWidgetItem *header, int from);
	void updateGroupRows();
	void addImageTime(QMenu *menu, QListWidgetItem *header);
	QStringList allMediaUuids();
	void removeGroupWithMedia(QListWidgetItem *header);
	void addMediaSceneMenus(QMenu *menu, const QStringList &uuids);
	QSlider *addPercentWidget(QMenu *menu, const QString &label, int max, std::function<int()> get,
				  std::function<void(int)> set);
	QAction *addFadeWidget(QMenu *menu, const QStringList &uuids, int in, int out,
			       std::function<void(bool, int)> onChange = nullptr);
	/* What it shows depends on the play mode. */
	/* Tabs: each media and group is in one, only those of the current one are
	 * shown. */
	BoardTabs *tabBar = nullptr;
	BoardTabsView *tabView = nullptr;
	QWidget *tabRow = nullptr;
	QToolButton *tabList = nullptr;
	QList<BoardTabs::Tab> tabs;
	QString currentTab;
	bool lastTabFront = false; /* in the picture: the first tab is in front, or the last one */

	/* A tab is a small board in the board: these settings are its own. */
	struct TabSettings {
		bool allowOverlap = true;
		bool stackByList = true;    /* what is in front: list order, or last started */
		bool autoCrossfade = false; /* one media at a time only */
		int crossfadeMs = 1000;
		int sceneSwitch = 0; /* SceneKeep... */
		bool linkFades = false;
		int fadeInMs = 0, fadeOutMs = 0;
		bool clickSelectMode = false;
		bool doubleClickToggle = true;
		bool doubleClickPause = false; /* pause / resume instead of stop */
		bool hideCovers = false;
		bool hideExtensions = false;
		bool grid = false;
		bool filmstrip = false; /* in the list */
		bool stripFull = true, stripNames = true;
		int stripHeight = SceneTree::DefaultStrip, padWidth = SceneTree::MinTileWidth;
		std::set<std::string> excludeScenes, includeScenes;
		int sort = -1; /* SortKey, -1: none */
		bool listen = false;
		bool listenObs = true;     /* the device of OBS is chosen (kept while off) */
		bool listenSend = true;    /* to the stream and recording too */
		uint32_t listenMixers = 0; /* tracks to give back when sent out again */
		QList<DeviceOutput::Device> outputs;
		OBSData mixer; /* its strip, while it is not there */
		bool crossfades() const { return !allowOverlap && autoCrossfade && crossfadeMs > 0; }
	};
	QHash<QString, TabSettings> tabSettings;
	static void setListenSends(obs_source_t *src, TabSettings &t);
	TabSettings &cfg() { return tabSettings[currentTab]; }
	TabSettings &cfgFor(obs_source_t *src) { return tabSettings[tabOf(uuidForSource(src))]; }
	TabSettings newTabSettings();
	static void writeTab(obs_data_t *data, const TabSettings &t, bool forUndo);
	static void readTab(obs_data_t *data, TabSettings &t);
	int tabIndex(const QString &id);
	QString tabName();
	QString tabOf(const QString &uuid);
	QStringList tabUuids();
	bool excludedOn(const QString &tab, const QString &scene);
	void applyTabs();
	void applyGains();
	void addTabHeading(QMenu *menu);
	void addSizeSlider(QMenu *menu, const std::vector<QCheckBox *> &looks);
	void applyLook();
	QString appendTab();
	QString title();
	void updateTitle();

	void saveTabs(obs_data_t *data, bool forUndo);
	void loadTabs(obs_data_t *data, const TabSettings &whole);
	void updateTabs();
	QString nextTabName();
	void addTab();
	void showTab(const QString &id);
	void removeTab(int index);
	void moveTabToBoard(const QString &id, Mediaboard *target, bool inPlace = false);
	/* A tab dropped on a side of this board: its own board, there. */
	enum class Side { None, Center, Left, Right, Top, Bottom };
	Side sideAt(QDropEvent *event, Mediaboard *from);
	void showSide(Side side);
	void splitTab(const QString &id, Mediaboard *from, Side side);
	void placeBeside(Mediaboard *board, Side side);
	struct Place {
		QString beside; /* dock id of another board; empty: floating */
		Side side = Side::None;
		QByteArray geometry;
	};
	static QHash<QString, Place> places;
	void rememberPlace();
	void restorePlace();
	QWidget *sideMark = nullptr;
	Mediaboard *boardOfDraggedTab(QDropEvent *event);
	QListWidgetItem *dropPlace(QDropEvent *event);
	void selectPlace(QListWidgetItem *place);
	void showTabMenu(int index, const QPoint &pos);
	void moveToTab(const QList<QListWidgetItem *> &items, const QString &id);
	void addMoveToTabMenu(QMenu *menu, const QList<QListWidgetItem *> &items);
	void selectFirst();

	QMenu *addFadesMenu(QMenu *menu, const QStringList &uuids, const QString &title, bool boardDefault = false);

	/* Several rows selected: their settings are changed together. */
	QList<QListWidgetItem *> selectedRows();
	QStringList selectedUuids();
	void addSelectionMenu(QMenu *menu);
	void selectRow(QListWidgetItem *item);
	void newGroupFromSelection();
	void removeSelection();
	QTimer engineTimer;
	QString uuidForSource(obs_source_t *src);
	bool isOwnSource(obs_source_t *src);
	void forgetSource(obs_source_t *src);
	void beginStart(obs_source_t *src);
	void requestStop(obs_source_t *src, bool immediateIfFading = true);
	void hardStop(obs_source_t *src);
	void startFade(obs_source_t *src, double to, int ms, bool stopAfter);
	void applyGain(obs_source_t *src);
	void engineTick();
	void wake();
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
	void addSceneChecklist(QMenu *menu, std::function<bool(const std::string &)> isChecked,
			       std::function<void(const std::string &, bool)> setChecked);
	bool exportBoard(const QStringList &tabs = QStringList());
	/* Deleted or replaced boards are kept for a while. */
	void backupBoard();
	void fillMediaMenu(QMenu *menu, QListWidgetItem *item);
	void importFile(const QString &file, bool asNew);
	void importMedia(obs_data_t *board, bool keepCurrent);

	/* Each picture or video has its own place, set in the shown scene. */
	std::map<obs_source_t *, QByteArray> placed; /* as it was put */
	void applyPosition(obs_source_t *src, MediaObj *obj);
	void storePositions();
	void addPositionMenu(QMenu *menu, QListWidgetItem *item);
	void setPositions(const QStringList &uuids, const QByteArray &position);
	QString shownSceneName();
	void addShowSceneAction(QMenu *menu);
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
	void addMoveToGroupMenu(QMenu *menu, const QList<QListWidgetItem *> &items);

	/* Hidden scene holding the mediaboard sources: it is what goes to the
	 * output channel, so the cover art can be moved/resized. While "show
	 * hidden scene" is on, a public copy is used (visible in Scenes). */
	OBSSceneAutoRelease scene;
	OBSSceneAutoRelease shownScene;
	OBSSignal shownRemovedSignal;
	OBSDataAutoRelease savedTransform;
	obs_scene_t *activeScene();
	void ensureMainItem();
	void addVoiceItem(obs_source_t *voice, MediaObj *obj);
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
	bool outputExcluded = false;

	QTimer progressTimer;
	QMenu *gearMenu = nullptr;
	QLabel *playingLabel = nullptr;
	QAction *playingLabelAction = nullptr;
	QAction *spacerAction = nullptr;
	QAction *countAction = nullptr;
	QLabel *countIcon = nullptr, *countLabel = nullptr;
	QAction *playPauseAction = nullptr, *stopAction = nullptr; /* of the selected media */
	QWidget *counter = nullptr;
	int transportState = -1;
	void updateTransport();
	void transportClicked(bool stop);

	void buildGearMenu();
	qint64 mainStartedAt = 0;
	bool isMainActive();
	obs_source_t *playOnVoice(MediaObj *obj);
	void updateMix();
	void removeVoice(size_t idx);
	void clearVoices();
	void applyOutput();
	void openFilters();
	void bindControls();

	/* Monitoring: the device of OBS and / or devices of the computer */
	struct Listener {
		DeviceOutput output;
		QString id, name;
		qint64 retryAt = 0;
	};
	/* Each tab in the Audio Mixer: what it plays, added up. Its fader, mute,
	 * filters, tracks and monitoring are those of the tab. */
	struct Strip {
		OBSSourceAutoRelease source;
		int channel = -1;
		QString name; /* as given by the board */
		std::vector<std::unique_ptr<Listener>> outputs;
		bool knownMonitored = false, knownSent = true;
		/* Same level as the meter of the Audio Mixer. */
		obs_volmeter_t *meter = nullptr;
		std::atomic<uint64_t> heardAt{0}; /* ns */
		void watchLevel();
		bool heard() const;
		~Strip();
	};
	std::map<QString, std::unique_ptr<Strip>> strips;
	obs_source_t *strip(); /* of the shown tab */
	QString stripName(const QString &tab);
	OBSDataAutoRelease saveStrip(const QString &tab);
	void dropStrip(const QString &tab, bool remove);
	void syncStrips();
	bool unused();
	void updateTabMarks();
	void runOutputs(Strip &st, obs_source_t *src, const QList<DeviceOutput::Device> &wanted, qint64 now);
	void routeListen(qint64 now);
	void routeNow();
	bool monitoring();
	static bool monitorsObs(obs_source_t *src);
	void chooseObsOutput(bool chosen);
	void chooseOutput(const DeviceOutput::Device &device, bool chosen);
	void setMonitoring(bool on);
	void addListenMenu(QMenu *menu);
	static bool listenSends(obs_source_t *src);

	/* Groups linked to a folder */
	QFileSystemWatcher folderWatcher;
	QTimer folderTimer;
	QHash<QString, qint64> folderSizes;
	void addFolderMenu(QMenu *menu, QListWidgetItem *header);
	void chooseGroupFolder(QListWidgetItem *header);
	void addFolder(const QString &path);
	void addFolderInteractive();

	/* Sorting: one group, or without header every group and the media
	 * without group (groups stay where they are). */
	enum class SortKey { Name, Length, Type };
	void addSortMenu(QMenu *menu, QListWidgetItem *header);
	void sortMedia(const QString &group, SortKey key);
	QList<QListWidgetItem *> sortedRows(const QString &group, SortKey key);
	int currentSort(const QString &group);
	QHash<QString, int> sortKeys; /* by group; for a tab, see TabSettings */
	void sortByLength(const QString &group);
	std::vector<std::pair<QString, OBSSourceAutoRelease>> lengthProbes;
	QStringList lengthQueue;
	QTimer lengthTimer;
	qint64 lengthSince = 0;
	QString lengthGroup, lengthTab;
	bool lengthSort = false; /* sort once the lengths are read */
	void requestLength(const QString &path);

	/* Where a media starts when its playhead was moved before playing */
	QHash<QString, int64_t> cues;
	int64_t startPoint(MediaObj *obj);

	/* Buttons next to the gear */
	QAction *timeAction = nullptr;
	QString idlePath; /* its length was asked for */
	QAction *listenAction = nullptr;
	QAction *volumeAction = nullptr, *displayAction = nullptr;
	QMenu *displayMenu = nullptr;
	void buildDisplayMenu();
	int toolbarState = -1;
	void addToolbarMenus();
	void updateToolbarIcons();
	int toolbarRoom(const QList<QAction *> &except);
	void addBoardVolume(QMenu *menu);
	QCheckBox *addMenuBox(QMenu *menu, const QString &text, bool checked, std::function<void(bool)> changed,
			      const QString &tip = QString());
	std::vector<QCheckBox *> addMenuChoice(QMenu *menu, const QStringList &texts, int current,
					       std::function<void(int)> chosen);
	void fillListenMenu(QMenu *menu);
	QMenu *listenMenu = nullptr;
	QToolButton *listenButton = nullptr;
	QToolButton *removeButton = nullptr;
	QMenu *removeMenu = nullptr; /* a group is selected: with or without its media */
	bool pressedEmpty = false;
	void setVolumes(const QStringList &uuids, int percent);
	bool boardMuted();
	void setBoardMuted(bool mute);

	/* Undo / redo, through the ones of OBS: the board is compared with its
	 * previous state, so every way to change it is covered. */
	QTimer undoTimer;
	QByteArray undoState, undoKey;
	bool undoReady = false;
	QByteArray boardState(bool forCompare);
	void restoreState(const char *json);
	void tickUndo();
	static void undoCallback(const char *data);
	void saveMediaSettings(obs_data_t *settings, MediaObj *obj);
	void loadMediaSettings(MediaObj *obj, obs_data_t *settings);
	void connectMedia(MediaObj *obj);
	void linkFolder(QListWidgetItem *header, const QString &path);
	struct FolderFile {
		QString name, path;
		qint64 size;
	};
	void refreshFolder(QListWidgetItem *header, bool onlyNew);
	void addFromFolder(QListWidgetItem *header, const QList<FolderFile> &found, bool onlyNew);
	void watchOnly(const QStringList &wanted);
	bool addingFolder = false;
	QHash<QString, QString> filesUnder(const QString &folder);
	void refreshFolders();
	void watchFolders();

	/* Hotkeys of one media */
	void addHotkeyMenu(QMenu *menu, MediaObj *obj);
	struct Seek {
		int64_t target;
		int64_t lastTime = 0;
		qint64 playsSince = 0, movesSince = 0;
	};
	std::map<obs_source_t *, Seek> seeks; /* asked for, OBS is not there yet */
	int64_t timeOf(obs_source_t *src);
	int64_t shownTime(obs_source_t *src);
	int64_t reachable(const QString &path, int64_t ms);
	void seekTo(obs_source_t *src, int64_t ms);
	void setCue(MediaObj *obj, int64_t ms);

	/* What is known about the files, see MediaFacts */
	bool hasSound(MediaObj *obj);
	void factsReady(const QString &path);
	QSet<QString> addedNow; /* not read yet */
	QStringList fewKeys;
	void warnFewKeyFrames();
	QStringList allUuidsHere();
	QStringList mediaPaths();
	static void fileFound(void *src, const char *path, void *id);
	void applyCoverFilter();
	obs_source_t *sourceForUuid(const QString &uuid);

	/* Pause / stop buttons drawn on a playing row. */
	int hoverRow = -1;
	int hoverPart = 0;
	bool swallowRelease = false;
	QString hoverPath;
	void showLength(QListWidgetItem *item);
	bool hitRowControl(const QPoint &pos, int *row, int *part);
	void rowControlClicked(int row, int part);

	/* Per-sound volume, applied with a gain filter on the playing source. */
	void setSourceGain(obs_source_t *src, float volume);
	void applyVolume(MediaObj *obj);
	void updateItemTooltip(MediaObj *obj);
	void addVolumeWidget(QMenu *menu, MediaObj *obj);
	QWidget *volumeRow(QWidget *parent, QWidget *before, double most, double value,
			   std::function<void(double)> set);
	void addLevelWidget(QMenu *menu, const QString &text, double most, double value,
			    std::function<void(double)> set);
	void addTransitionMenu(QMenu *parent, const QStringList &uuids);
	static QStringList sceneSwitchTexts();

	/* The volume of each media on each scene, and what stays of it when the
	 * scene changes */
	enum SceneSwitch { SceneKeep = 0, SceneSound = 1, ScenePicture = 2, SceneLeave = 3 };
	struct Glide {
		double from;
		qint64 start;
		int ms;
	};
	struct Parted {
		bool picture = false, sound = false;
		qint64 start = 0;
		int ms = 0;
	};
	std::map<obs_source_t *, Glide> glides;
	std::map<obs_source_t *, Parted> parted;
	double levelFor(MediaObj *obj, const QString &scene);
	double levelNow(obs_source_t *src);
	void setLevel(MediaObj *obj, double amplitude);
	double partLeft(obs_source_t *src, bool picture);
	int sceneFadeMs(MediaObj *obj);
	void followScene(const QString &scene);
	void part(obs_source_t *src, bool picture, bool sound, int ms);

	/* The volume line of the waveforms */
	QString lineUuid;
	int lineY = 0;
	double linePlace = 0;
	bool lineCursor = false;
	void showLevel(QListWidgetItem *item);
	QRect filmRect(QListWidgetItem *item);
	QRect waveRect(QListWidgetItem *item);
	MediaObj *lineUnder(const QPoint &pos);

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
	static void showTrash();
	static void checkMissingFiles();
	static void lookForMissingFiles();
	static obs_missing_files_t *missingFiles(obs_source_t *src);
	Mediaboard(const QString &id, const QString &name, int channel, QWidget *parent = nullptr);
	~Mediaboard();

	QString boardId; /* empty for the first (original) mediaboard */
	QString boardName;
	QString dockId;
	int outputChannel = 63;
	bool usesChannel(int channel);
	void setBoardName(const QString &name);

	/* obs-websocket vendor requests (Companion, Stream Deck...). */
	MediaObj *findSound(const QString &nameOrUuid);
	bool remoteCommand(const QString &command, MediaObj *obj, int percent = 100);
	static std::vector<Mediaboard *> all();
	QList<MediaObj *> mediaObjects();

	/* Settings of new boards, chosen in the settings of the plugin. */
	void applyDefaults();
	void importBoard();
	bool writeBoard(const QString &file, const QString &collection = QString(),
			const QStringList &ids = QStringList());
	static void exportSeveral();
	void describe(obs_data_t *out);
	void destroyBoard();
	void setDeleted(bool on);

	OBSDataArray saveMedia();
	void loadMedia(OBSDataArray array);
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
	virtual void updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option,
					  const QModelIndex &index) const override;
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
	static constexpr int CueRole = Qt::UserRole + 15;      // double 0..1: where an idle media starts
	static constexpr int MissingRole = Qt::UserRole + 16;  // bool: its file is not there
	static constexpr int LevelRole = Qt::UserRole + 17;    // double: volume now (amplitude)
	static constexpr int LengthRole = Qt::UserRole + 14;   // ms, once the mouse was over the media

	enum Part { PartNone = 0, PartIcon = 1, PartStop = 2, PartLoop = 3, PartArrow = 4, PartPlay = 5 };
	struct Controls {
		QRect icon;
		QRect stop;
		QRect loop;
		QRect timer;
	};
	static Controls layoutControls(const QRect &visible, bool grid, const QFont &font, bool still,
				       qlonglong length);
	/* Where the volume line of a waveform is. */
	static double lineAt(const QRect &wave, double level);
	/* Left offset of a media row inside a group (list mode). */
	static int indentFor(const QModelIndex &index, bool grid);
	/* Expand/collapse arrow of a group header. */
	static QRect arrowRect(const QRect &visible);
	static QString timerString(qlonglong remainingMs);

protected:
	virtual bool eventFilter(QObject *editor, QEvent *event) override;
};
