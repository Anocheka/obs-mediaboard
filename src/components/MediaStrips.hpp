#pragma once

#include <QCache>
#include <QColor>
#include <QHash>
#include <QImage>
#include <QList>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

/* What the filmstrip of a media is made of: pictures at regular intervals, side
 * by side in one image, and the level of its sound. */
struct MediaStrip {
	QImage sheet;
	int count = 0;     /* pictures in the sheet */
	QByteArray peaks;  /* 0..255, over the whole media */
	qint64 length = 0; /* ms, 0: a picture */

	bool isEmpty() const { return count == 0 && peaks.isEmpty(); }
	QSize pictureSize() const { return count ? QSize(sheet.width() / count, sheet.height()) : QSize(); }
	static QColor behind(); /* what has transparent parts */
	/* The picture shown at this time. */
	QRect pictureAt(double ms) const;
};

/* What there is to know about a file before it plays. */
struct MediaFacts {
	bool exists = false;
	bool sound = true;       /* has an audio track */
	qint64 length = 0;       /* ms, 0: not known */
	QList<double> keyFrames; /* 0..1; empty: every picture, or not known */

	/* So few that the playhead can't be moved in it. */
	bool fewKeyFrames() const;
	/* The closest place OBS can go to, or -1. */
	qint64 reachable(qint64 ms) const;
};

/* Reads the media in the background, one at a time, and keeps the result on the
 * disk. */
class MediaStrips : public QObject {
	Q_OBJECT

public:
	static MediaStrips &instance();
	void shutdown();

	/* nullptr: not read yet; it is asked for. */
	std::shared_ptr<const MediaStrip> get(const QString &path);
	/* The filmstrip of a part of the media (ms; end 0: until the end). */
	QPixmap render(const QString &path, const QSize &size, qreal ratio, qint64 start, qint64 end,
		       double gain = 1.0);
	/* The height of the waveform at the bottom of a filmstrip this high. */
	static int waveHeight(const MediaStrip &strip, int height);
	int waveHeight(const QString &path, int height);

	/* nullptr: not read yet; it is asked for, like when it gets old. */
	std::shared_ptr<const MediaFacts> facts(const QString &path);
	void forget(const QString &path);

signals:
	void ready(const QString &path);
	void factsReady(const QString &path);

private:
	MediaStrips() = default;
	void run();
	void publish(const QString &path, std::shared_ptr<MediaStrip> strip, bool final);

	struct Kept {
		std::shared_ptr<const MediaStrip> strip;
	};
	QCache<QString, Kept> strips{160 * 1024}; /* KB */
	QCache<QString, QPixmap> drawn{64 * 1024};
	QSet<QString> asked;

	struct Facts {
		std::shared_ptr<const MediaFacts> facts;
		qint64 at = 0;
		bool asked = false;
	};
	QHash<QString, Facts> known;

	std::thread thread;
	std::mutex mutex;
	std::condition_variable wake;
	QList<QString> queue; /* the last one asked comes first */
	std::atomic<bool> stopping{false};
};
