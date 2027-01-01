#pragma once

#include <functional>

#include <obs.hpp>

#include <QTimer>
#include <QWidget>

class Ui_MediaControls;

class MediaControls : public QWidget {
	Q_OBJECT

	friend class Mediaboard;

private:
	std::vector<OBSSignal> sigs;
	OBSWeakSource weakSource = nullptr;
	QTimer mediaTimer;
	QTimer seekTimer;
	int seek;
	int lastSeek;
	bool prevPaused = false;
	bool countDownTimer = false;
	bool isSlideshow = false;

	QString FormatSeconds(int totalSeconds);
	void StartMediaTimer();
	void StopMediaTimer();
	void RefreshControls();
	int64_t GetSliderTime(int val);
	int64_t TimeOf(obs_source_t *source);
	void SeekTo(obs_source_t *source, int64_t ms);

	static void OBSMediaStopped(void *data, calldata_t *calldata);
	static void OBSMediaPlay(void *data, calldata_t *calldata);
	static void OBSMediaPause(void *data, calldata_t *calldata);
	static void OBSMediaStarted(void *data, calldata_t *calldata);
	static void OBSMediaNext(void *data, calldata_t *calldata);
	static void OBSMediaPrevious(void *data, calldata_t *calldata);

	std::unique_ptr<Ui_MediaControls> ui;

private slots:
	void on_playPauseButton_clicked();
	void on_stopButton_clicked();
	void on_nextButton_clicked();
	void on_previousButton_clicked();
	void on_durationLabel_clicked();

	void AbsoluteSliderClicked();
	void AbsoluteSliderReleased();
	void AbsoluteSliderHovered(int val);
	void AbsoluteSliderMoved(int val);
	void SetSliderPosition();
	void SetPlayingState();
	void SetPausedState();
	void SetRestartState();
	void RestartMedia();
	void StopMedia();
	void PlaylistNext();
	void PlaylistPrevious();

	void SeekTimerCallback();

	void MoveSliderFoward(int seconds = 5);
	void MoveSliderBackwards(int seconds = 5);

	void UpdateSlideCounter();
	void UpdateLabels(int val);

public slots:
	void PlayMedia();
	void PauseMedia();

public:
	MediaControls(QWidget *parent = nullptr);
	~MediaControls();

	OBSSource GetSource();
	void SetSource(OBSSource newSource);
	bool MediaPaused();

	/* The play/stop buttons live on the sound rows: the bar only shows
	 * the elapsed / total time of the selected sound, when enabled. */
	void SetBarVisible(bool visible);
	void SetSliderVisible(bool visible);
	bool barVisible = true;

	/* The selected media is not playing: the slider shows where it will
	 * start, and can be moved. */
	void SetIdle(int64_t duration, int64_t position, bool canSeek);
	bool SliderShown();

	/* By the board: the key frames, and the time in pause. */
	std::function<void(obs_source_t *, int64_t)> seekTo;
	std::function<int64_t(obs_source_t *)> timeOf;

private:
	int64_t idleDuration = 0;

signals:
	/* Play pressed while no sound is attached (selected sound not playing). */
	void playRequested();
	void idleSeek(qint64 ms);
};
