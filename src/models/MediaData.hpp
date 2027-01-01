#pragma once

#include <obs.hpp>

#include <QMap>
#include <QObject>
#include <QStringList>
#include <vector>

class MediaObj : public QObject {
	Q_OBJECT

private:
	static std::vector<MediaObj *> mediaItems;

	QString uuid;

	QString name = "";
	QString path = "";
	bool loop = false;
	float volume = 1.0f;

	obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id pauseHotkey = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id stopHotkey = OBS_INVALID_HOTKEY_ID;

	/* Trim, in milliseconds (end 0 = until the end of the file). */
	int64_t trimStart = 0;
	int64_t trimEnd = 0;

	/* Fades, in milliseconds. */
	int fadeIn = 0;
	int fadeOut = 0;
	int dimPercent = 0;
	bool autoPlay = false;

	/* Its own place in the hidden scene (JSON, empty: the one of the board). */
	QByteArray position;

	/* Its own volume on some scenes (amplitude), what it does when another
	 * scene comes (-1: like its tab), and how long that takes (-1: like the
	 * transition of OBS). */
	QMap<QString, double> sceneVolumes;
	int sceneSwitch = -1;
	int sceneFadeMs = -1;

	/* Scenes where this media may play (empty include list = all). */
	QStringList excludeScenes;
	QStringList includeScenes;

private slots:
	void pressed();
	void released();

public:
	MediaObj(const QString &name, const QString &path, const QString &uuid = QString());
	~MediaObj();

	static MediaObj *findByUUID(const QString &uuid);
	static MediaObj *findByName(const QString &name);

	QString getUUID();

	void setName(const QString &newName);
	QString getName();

	void setPath(const QString &newPath);
	QString getPath();

	obs_hotkey_id getHotkey();
	obs_hotkey_id getPauseHotkey() { return pauseHotkey; }
	obs_hotkey_id getStopHotkey() { return stopHotkey; }

	void setTrim(int64_t start, int64_t end)
	{
		trimStart = start < 0 ? 0 : start;
		trimEnd = end < 0 ? 0 : end;
	}
	int64_t getTrimStart() { return trimStart; }
	int64_t getTrimEnd() { return trimEnd; }
	bool isTrimmed() { return trimStart > 0 || trimEnd > 0; }

	void setFades(int in, int out)
	{
		fadeIn = in < 0 ? 0 : in;
		fadeOut = out < 0 ? 0 : out;
	}
	int getFadeIn() { return fadeIn; }
	int getFadeOut() { return fadeOut; }
	int getDimPercent() { return dimPercent; }
	void setDimPercent(int v) { dimPercent = v; }
	QByteArray getPosition() { return position; }
	void setPosition(const QByteArray &p) { position = p; }
	bool getAutoPlay() { return autoPlay; }
	void setAutoPlay(bool v) { autoPlay = v; }

	QMap<QString, double> &getSceneVolumes() { return sceneVolumes; }
	int getSceneSwitch() { return sceneSwitch; }
	void setSceneSwitch(int v) { sceneSwitch = v; }
	int getSceneFade() { return sceneFadeMs; }
	void setSceneFade(int ms) { sceneFadeMs = ms; }

	QStringList &getExcludeScenes() { return excludeScenes; }
	QStringList &getIncludeScenes() { return includeScenes; }
	bool allowedOnScene(const QString &scene)
	{
		if (excludeScenes.contains(scene))
			return false;
		return includeScenes.isEmpty() || includeScenes.contains(scene) || sceneVolumes.contains(scene);
	}

	void setLoopEnabled(bool enable);
	bool loopEnabled();

	void setVolume(float volume);
	float getVolume();

signals:
	void hotkeyPressed(MediaObj *obj);
	void hotkeyReleased(MediaObj *obj);
	void pauseHotkeyPressed(MediaObj *obj);
	void stopHotkeyPressed(MediaObj *obj);

	void renamed(MediaObj *obj);
};
