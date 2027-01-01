#include "MediaStrips.hpp"

#include "../FileJobs.hpp"

#include <obs-module.h>
#include <util/platform.h>
#include <util/threading.h>
#include <util/util.hpp>

#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#endif

#include "moc_MediaStrips.cpp"

/* The FFmpeg that OBS already uses is found while running: the plugin is not
 * tied to one of its versions. Only the beginning of its structures is used,
 * which is the same from FFmpeg 6 to 8. */
namespace {

constexpr int FirstFormat = 60, LastFormat = 63; /* major versions of libavformat */
constexpr int PictureHeight = 108, MaxPictures = 48;
constexpr int64_t NoTime = INT64_MIN;

struct AvRational {
	int num, den;
};
struct AvParameters {
	int type, id;
};
struct AvStream {
	const void *avClass;
	int index, id;
	AvParameters *codecpar;
	void *priv;
	AvRational timeBase;
	int64_t start, duration, frames;
	int disposition;
	int discard;
};
struct AvFormat {
	const void *avClass, *iformat, *oformat;
	void *priv, *pb;
	int flags;
	unsigned int streamCount;
	AvStream **streams;
};
struct AvPacket {
	void *buf;
	int64_t pts, dts;
	uint8_t *data;
	int size, stream, flags;
};
struct AvFrame {
	uint8_t *data[8];
	int linesize[8];
	uint8_t **extended;
	int width, height, samples, format;
};

void *symbol(const char *library, int version, const char *name)
{
#ifdef _WIN32
	HMODULE module = GetModuleHandleA((std::string(library) + "-" + std::to_string(version) + ".dll").c_str());
	return module ? reinterpret_cast<void *>(GetProcAddress(module, name)) : nullptr;
#else
	UNUSED_PARAMETER(library);
	UNUSED_PARAMETER(version);
	return dlsym(RTLD_DEFAULT, name);
#endif
}

struct Ffmpeg {
	int (*openInput)(AvFormat **, const char *, const void *, void *) = nullptr;
	int (*findStreamInfo)(AvFormat *, void *) = nullptr;
	int (*findBestStream)(AvFormat *, int, int, int, const void **, int) = nullptr;
	int (*readFrame)(AvFormat *, AvPacket *) = nullptr;
	int (*seekFrame)(AvFormat *, int, int64_t, int) = nullptr;
	void (*closeInput)(AvFormat **) = nullptr;
	const void *(*findDecoder)(int) = nullptr;
	void *(*allocContext)(const void *) = nullptr;
	int (*useParameters)(void *, const AvParameters *) = nullptr;
	int (*openCodec)(void *, const void *, void *) = nullptr;
	int (*sendPacket)(void *, const AvPacket *) = nullptr;
	int (*receiveFrame)(void *, AvFrame *) = nullptr;
	void (*flush)(void *) = nullptr;
	void (*freeContext)(void **) = nullptr;
	AvPacket *(*allocPacket)() = nullptr;
	void (*freePacket)(AvPacket **) = nullptr;
	void (*unrefPacket)(AvPacket *) = nullptr;
	AvFrame *(*allocFrame)() = nullptr;
	void (*freeFrame)(AvFrame **) = nullptr;
	int (*pixelFormat)(const char *) = nullptr;
	int (*sampleBytes)(int) = nullptr;
	int (*samplePlanar)(int) = nullptr;
	const char *(*sampleName)(int) = nullptr;
	void *(*getScaler)(int, int, int, int, int, int, int, void *, void *, const double *) = nullptr;
	int (*scale)(void *, const uint8_t *const *, const int *, int, int, uint8_t *const *, const int *) = nullptr;
	void (*freeScaler)(void *) = nullptr;
	bool ok = false;

	Ffmpeg()
	{
		for (int format = FirstFormat; format <= LastFormat && !ok; format++)
			ok = load(format);
		if (!ok)
			blog(LOG_WARNING, "[Mediaboard] no filmstrips: FFmpeg was not found, or it is another version");
	}

	bool load(int format)
	{
		/* They go by pairs; another plugin can bring its own. */
		const int util = format - 2, scaler = format - 53;
		auto version = [](const char *library, int major, const char *name) {
			auto function = reinterpret_cast<unsigned int (*)()>(symbol(library, major, name));
			return function && (int)(function() >> 16) == major;
		};
		if (!version("avformat", format, "avformat_version") ||
		    !version("avcodec", format, "avcodec_version") || !version("avutil", util, "avutil_version"))
			return false;
		bool all = true;
		auto get = [&all](auto &function, const char *library, int major, const char *name) {
			function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
				symbol(library, major, name));
			all = all && function;
		};
		get(openInput, "avformat", format, "avformat_open_input");
		get(findStreamInfo, "avformat", format, "avformat_find_stream_info");
		get(findBestStream, "avformat", format, "av_find_best_stream");
		get(readFrame, "avformat", format, "av_read_frame");
		get(seekFrame, "avformat", format, "av_seek_frame");
		get(closeInput, "avformat", format, "avformat_close_input");
		get(findDecoder, "avcodec", format, "avcodec_find_decoder");
		get(allocContext, "avcodec", format, "avcodec_alloc_context3");
		get(useParameters, "avcodec", format, "avcodec_parameters_to_context");
		get(openCodec, "avcodec", format, "avcodec_open2");
		get(sendPacket, "avcodec", format, "avcodec_send_packet");
		get(receiveFrame, "avcodec", format, "avcodec_receive_frame");
		get(flush, "avcodec", format, "avcodec_flush_buffers");
		get(freeContext, "avcodec", format, "avcodec_free_context");
		get(allocPacket, "avcodec", format, "av_packet_alloc");
		get(freePacket, "avcodec", format, "av_packet_free");
		get(unrefPacket, "avcodec", format, "av_packet_unref");
		get(allocFrame, "avutil", util, "av_frame_alloc");
		get(freeFrame, "avutil", util, "av_frame_free");
		get(pixelFormat, "avutil", util, "av_get_pix_fmt");
		get(sampleBytes, "avutil", util, "av_get_bytes_per_sample");
		get(samplePlanar, "avutil", util, "av_sample_fmt_is_planar");
		get(sampleName, "avutil", util, "av_get_sample_fmt_name");
		get(getScaler, "swscale", scaler, "sws_getContext");
		get(scale, "swscale", scaler, "sws_scale");
		get(freeScaler, "swscale", scaler, "sws_freeContext");
		return all;
	}
};

const Ffmpeg &ffmpeg()
{
	static const Ffmpeg av;
	return av;
}

/* Where a video can start: OBS only goes to its key frames. Read in the index
 * of MP4 and MOV files, as parts (0..1) of the video; empty: not known, or
 * every picture is one. */
QList<double> keyFrames(const QString &path)
{
	QList<double> out;
	QFile file(path);
	QString suffix = QFileInfo(path).suffix().toLower();
	if ((suffix == "mp4" || suffix == "mov" || suffix == "m4v") && file.open(QIODevice::ReadOnly)) {
		auto number = [](const QByteArray &b, qsizetype at) -> quint64 {
			return at + 4 <= b.size() ? qFromBigEndian<quint32>(b.constData() + at) : 0;
		};
		struct Box {
			QByteArray type;
			qint64 begin, end;
		};
		auto boxes = [&](qint64 from, qint64 to) {
			QList<Box> list;
			while (from + 8 <= to && list.size() < 1000 && file.seek(from)) {
				QByteArray head = file.read(16);
				if (head.size() < 8)
					break;
				qint64 size = (qint64)number(head, 0), skip = 8;
				if (size == 1 && head.size() == 16) {
					size = qFromBigEndian<qint64>(head.constData() + 8);
					skip = 16;
				} else if (size == 0) {
					size = to - from;
				}
				if (size < skip || size > to - from)
					break;
				list << Box{head.mid(4, 4), from + skip, from + size};
				from += size;
			}
			return list;
		};
		auto find = [&](const Box &in, const char *type) {
			for (const Box &b : boxes(in.begin, in.end))
				if (b.type == type)
					return b;
			return Box{QByteArray(), 0, 0};
		};
		auto content = [&](const Box &b) {
			return file.seek(b.begin) ? file.read(std::min<qint64>(b.end - b.begin, 4000000))
						  : QByteArray();
		};
		Box movie = find(Box{QByteArray(), 0, file.size()}, "moov");
		for (const Box &track : boxes(movie.begin, movie.end)) {
			if (track.type != "trak")
				continue;
			Box media = find(track, "mdia");
			if (content(find(media, "hdlr")).mid(8, 4) != "vide")
				continue;
			Box table = find(find(media, "minf"), "stbl");
			QByteArray sync = content(find(table, "stss"));
			Box sizes = find(table, "stsz");
			quint64 total = file.seek(sizes.begin) ? number(file.read(12), 8) : 0;
			quint64 count = number(sync, 4);
			for (quint64 i = 0; total > 0 && i < count && 12 + i * 4 <= (quint64)sync.size(); i++)
				out << (double)(number(sync, 8 + (qsizetype)i * 4) - 1) / (double)total;
			break;
		}
	}
	return out;
}

/* One media being read. */
class Reader {
	const Ffmpeg &av;
	const std::atomic<bool> &stopping;
	AvFormat *format = nullptr;
	AvPacket *packet = nullptr;
	AvFrame *frame = nullptr;
	void *codec = nullptr, *scaler = nullptr;
	int scaledFrom[3] = {0, 0, 0};
	int video = -1, audio = -1;

	double seconds(int stream, int64_t time) const
	{
		const AvStream *s = format->streams[stream];
		int64_t start = s->start == NoTime ? 0 : s->start;
		return s->timeBase.den ? (double)(time - start) * s->timeBase.num / s->timeBase.den : 0;
	}

	bool openStream(int stream)
	{
		if (codec)
			av.freeContext(&codec);
		const AvParameters *p = format->streams[stream]->codecpar;
		const void *decoder = av.findDecoder(p->id);
		codec = decoder ? av.allocContext(decoder) : nullptr;
		if (!codec || av.useParameters(codec, p) < 0 || av.openCodec(codec, decoder, nullptr) < 0)
			return false;
		/* The others are not even read, where the file allows it. */
		for (unsigned int i = 0; i < format->streamCount; i++)
			format->streams[i]->discard = (int)i == stream ? 0 : 48;
		return true;
	}

	void addPicture(MediaStrip &out, int index)
	{
		if (frame->width <= 0 || frame->height <= 0)
			return;
		if (out.sheet.isNull()) {
			int width = std::clamp(PictureHeight * frame->width / frame->height, 16, PictureHeight * 4);
			out.sheet = QImage(width * out.count, PictureHeight, QImage::Format_RGB888);
			out.sheet.fill(Qt::black);
		}
		QSize size = out.pictureSize();
		int from[3] = {frame->width, frame->height, frame->format};
		if (!scaler || !std::equal(from, from + 3, scaledFrom)) {
			if (scaler)
				av.freeScaler(scaler);
			std::copy(from, from + 3, scaledFrom);
			scaler = av.getScaler(from[0], from[1], from[2], size.width(), size.height(),
					      av.pixelFormat("rgb24"), 2 /* bilinear */, nullptr, nullptr, nullptr);
		}
		if (!scaler)
			return;
		QImage picture(size, QImage::Format_RGB888);
		uint8_t *data[4] = {picture.bits(), nullptr, nullptr, nullptr};
		int linesize[4] = {(int)picture.bytesPerLine(), 0, 0, 0};
		av.scale(scaler, frame->data, frame->linesize, 0, from[1], data, linesize);
		QPainter painter(&out.sheet);
		painter.drawImage(index * size.width(), 0, picture);
	}

	static void copyPicture(MediaStrip &out, int from, int to)
	{
		QSize size = out.pictureSize();
		if (size.isEmpty())
			return;
		QImage picture = out.sheet.copy(from * size.width(), 0, size.width(), size.height());
		QPainter painter(&out.sheet);
		painter.drawImage(to * size.width(), 0, picture);
	}

	/* The next picture, from the packets read from here. */
	bool nextPicture(int64_t *first, int64_t skip)
	{
		bool any = false;
		while (!stopping) {
			int error = av.readFrame(format, packet);
			if (error >= 0 && packet->stream != video) {
				av.unrefPacket(packet);
				continue;
			}
			if (error >= 0 && !any) {
				any = true;
				*first = packet->pts != NoTime ? packet->pts : packet->dts;
				if (*first == skip) { /* the picture we have already */
					av.unrefPacket(packet);
					return true;
				}
			}
			av.sendPacket(codec, error >= 0 ? packet : nullptr);
			if (error >= 0)
				av.unrefPacket(packet);
			if (av.receiveFrame(codec, frame) >= 0)
				return true;
			if (error < 0)
				return false;
		}
		return false;
	}

	float level() const
	{
		int bytes = av.sampleBytes(frame->format);
		const char *name = av.sampleName(frame->format);
		if (bytes <= 0 || !name || !frame->data[0] || frame->samples <= 0)
			return 0;
		int perSample =
			av.samplePlanar(frame->format) ? 1 : std::max(1, frame->linesize[0] / (frame->samples * bytes));
		int count = frame->samples * perSample;
		float top = 0;
		auto look = [&](auto *data, float full, float middle) {
			for (int i = 0; i < count; i++)
				top = std::max(top, std::abs(((float)data[i] - middle) / full));
		};
		const uint8_t *data = frame->data[0];
		if (!strncmp(name, "flt", 3))
			look(reinterpret_cast<const float *>(data), 1, 0);
		else if (!strncmp(name, "dbl", 3))
			look(reinterpret_cast<const double *>(data), 1, 0);
		else if (!strncmp(name, "s16", 3))
			look(reinterpret_cast<const int16_t *>(data), 32768, 0);
		else if (!strncmp(name, "s32", 3))
			look(reinterpret_cast<const int32_t *>(data), 2147483648.0f, 0);
		else if (!strncmp(name, "u8", 2))
			look(data, 128, 128);
		return std::min(top, 1.0f);
	}

public:
	Reader(const Ffmpeg &av_, const std::atomic<bool> &stopping_) : av(av_), stopping(stopping_) {}
	~Reader()
	{
		if (scaler)
			av.freeScaler(scaler);
		if (codec)
			av.freeContext(&codec);
		if (frame)
			av.freeFrame(&frame);
		if (packet)
			av.freePacket(&packet);
		if (format)
			av.closeInput(&format);
	}

	bool open(const QString &path)
	{
		if (av.openInput(&format, path.toUtf8().constData(), nullptr, nullptr) < 0)
			return false;
		if (av.findStreamInfo(format, nullptr) < 0)
			return false;
		packet = av.allocPacket();
		frame = av.allocFrame();
		video = av.findBestStream(format, 0, -1, -1, nullptr, 0);
		audio = av.findBestStream(format, 1, -1, -1, nullptr, 0);
		if (video >= 0 && (format->streams[video]->disposition & 0x400))
			video = -1; /* the cover of a song */
		return packet && frame && (video >= 0 || audio >= 0);
	}

	/* ms, 0 if the file doesn't tell */
	qint64 length() const
	{
		double longest = 0;
		for (int i : {video, audio}) {
			if (i < 0)
				continue;
			const AvStream *s = format->streams[i];
			if (s->duration > 0 && s->timeBase.den)
				longest = std::max(longest, (double)s->duration * s->timeBase.num / s->timeBase.den);
		}
		return (qint64)(longest * 1000);
	}

	/* Without its length: until the end of the file. */
	qint64 measure()
	{
		double last = 0;
		for (unsigned int i = 0; i < format->streamCount; i++)
			format->streams[i]->discard = 0;
		while (!stopping && av.readFrame(format, packet) >= 0) {
			if ((packet->stream == video || packet->stream == audio) && packet->pts != NoTime)
				last = std::max(last, seconds(packet->stream, packet->pts));
			av.unrefPacket(packet);
		}
		av.seekFrame(format, -1, 0, 1);
		return (qint64)(last * 1000);
	}

	bool hasVideo() const { return video >= 0; }
	bool hasAudio() const { return audio >= 0; }

	int64_t streamTime(double at) const
	{
		const AvStream *s = format->streams[video];
		return (s->start == NoTime ? 0 : s->start) +
		       (int64_t)(at * s->timeBase.den / std::max(1, s->timeBase.num));
	}

	/* From the key frames, quick to reach. False: they are too few. */
	bool keyPictures(MediaStrip &out)
	{
		out.count = (int)std::clamp<qint64>(out.length / 500, 6, MaxPictures);
		if (!openStream(video)) {
			out.count = 0;
			return true;
		}
		int different = 0, have = -1;
		int64_t last = NoTime;
		for (int i = 0; i < out.count && !stopping; i++) {
			double at = (i + 0.5) * out.length / out.count / 1000.0;
			av.seekFrame(format, video, streamTime(at), 1);
			av.flush(codec);
			int64_t first = NoTime;
			bool got = nextPicture(&first, have >= 0 ? last : NoTime);
			if (got && (have < 0 || first != last)) {
				addPicture(out, i);
				last = first;
				have = i;
				different++;
			} else if (have >= 0) {
				copyPicture(out, have, i);
			}
		}
		if (out.sheet.isNull()) {
			out.count = 0;
			return true;
		}
		return different * 2 >= out.count;
	}

	/* By playing the whole video: for those with few key frames. */
	void allPictures(MediaStrip &out)
	{
		if (!openStream(video))
			return;
		av.seekFrame(format, video, streamTime(0), 1);
		QElapsedTimer timer;
		timer.start();
		int index = 0;
		double now = 0;
		bool more = true;
		while (more && index < out.count && !stopping && timer.elapsed() < 90000) {
			more = av.readFrame(format, packet) >= 0;
			if (more && packet->stream != video) {
				av.unrefPacket(packet);
				continue;
			}
			if (more && packet->pts != NoTime)
				now = seconds(video, packet->pts);
			av.sendPacket(codec, more ? packet : nullptr);
			if (more)
				av.unrefPacket(packet);
			while (index < out.count && av.receiveFrame(codec, frame) >= 0)
				while (index < out.count && (now >= (index + 0.5) * out.length / out.count / 1000.0))
					addPicture(out, index++);
		}
	}

	void levels(MediaStrip &out)
	{
		if (!openStream(audio))
			return;
		av.seekFrame(format, audio, 0, 1);
		struct Level {
			double at;
			float top;
		};
		std::vector<Level> all;
		double now = 0;
		while (!stopping && av.readFrame(format, packet) >= 0) {
			if (packet->stream == audio) {
				if (packet->pts != NoTime)
					now = seconds(audio, packet->pts);
				if (av.sendPacket(codec, packet) >= 0)
					while (av.receiveFrame(codec, frame) >= 0)
						all.push_back({now, level()});
			}
			av.unrefPacket(packet);
		}
		if (all.empty() || out.length <= 0)
			return;
		const int count = (int)std::clamp<qint64>(out.length / 20, 50, 2000);
		out.peaks.fill(0, count);
		for (size_t i = 0; i < all.size(); i++) {
			auto place = [&](double at) {
				return std::clamp((int)(at * 1000 * count / out.length), 0, count - 1);
			};
			int from = place(all[i].at);
			int to = i + 1 < all.size() ? std::min(place(all[i + 1].at), from + count / 10) : from;
			int value = (int)std::lround(all[i].top * 255);
			for (int b = from; b <= std::max(from, to - 1); b++)
				out.peaks[b] = (char)std::max(value, (int)(uint8_t)out.peaks[b]);
		}
	}
};

/* Of a picture with transparent parts (a lower third...): only what can be seen,
 * without the empty canvas around it. */
QImage visiblePart(QImage picture)
{
	if (picture.isNull())
		return picture;
	if (picture.hasAlphaChannel()) {
		picture = picture.convertToFormat(QImage::Format_ARGB32);
		QRect seen;
		for (int y = 0; y < picture.height(); y++) {
			const QRgb *line = reinterpret_cast<const QRgb *>(picture.constScanLine(y));
			int first = 0, last = picture.width() - 1;
			while (first <= last && qAlpha(line[first]) < 8)
				first++;
			while (last > first && qAlpha(line[last]) < 8)
				last--;
			if (first <= last)
				seen |= QRect(first, y, last - first + 1, 1);
		}
		if (!seen.isEmpty())
			picture = picture.copy(seen);
	}
	const QSize most(720, 405);
	if (picture.width() > most.width() || picture.height() > most.height())
		picture = picture.scaled(most, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	return picture.convertToFormat(picture.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied
								 : QImage::Format_RGB32);
}

QString cacheFolder()
{
	BPtr<char> path = obs_module_config_path("filmstrips");
	return QString::fromUtf8(path.Get());
}

QString cacheFile(const QString &path)
{
	QFileInfo info(path);
	QString key = info.absoluteFilePath() + "|" + QString::number(info.size()) + "|" +
		      QString::number(info.lastModified().toMSecsSinceEpoch());
	return cacheFolder() + "/" + QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Md5).toHex() + ".strip";
}

constexpr quint32 CacheMark = 0x4d425331; /* MBS1 */

bool readCache(const QString &file, MediaStrip &out)
{
	QFile f(file);
	if (!f.open(QIODevice::ReadOnly))
		return false;
	QDataStream stream(&f);
	stream.setVersion(QDataStream::Qt_6_0);
	quint32 mark = 0;
	qint32 count = 0;
	QByteArray sheet;
	stream >> mark >> count >> out.length >> out.peaks >> sheet;
	if (mark != CacheMark || stream.status() != QDataStream::Ok || count < 0 || count > MaxPictures)
		return false;
	out.count = count;
	if (count && (!out.sheet.loadFromData(sheet) || out.sheet.width() < count))
		return false;
	return !out.isEmpty();
}

void writeCache(const QString &file, const MediaStrip &strip)
{
	QDir folder(cacheFolder());
	folder.mkpath(".");
	QByteArray sheet;
	if (strip.count) {
		QBuffer buffer(&sheet);
		buffer.open(QIODevice::WriteOnly);
		if (!strip.sheet.save(&buffer, "JPG", 85)) {
			buffer.seek(0);
			strip.sheet.save(&buffer, "PNG");
		}
	}
	QFile f(file);
	if (!f.open(QIODevice::WriteOnly))
		return;
	QDataStream stream(&f);
	stream.setVersion(QDataStream::Qt_6_0);
	stream << CacheMark << (qint32)strip.count << strip.length << strip.peaks << sheet;
	f.close();

	/* 200 MB at most: the oldest go. */
	qint64 total = 0;
	for (const QFileInfo &info : folder.entryInfoList({"*.strip"}, QDir::Files, QDir::Time)) {
		total += info.size();
		if (total > 200 * 1024 * 1024)
			QFile::remove(info.absoluteFilePath());
	}
}

void lowPriority()
{
#ifdef _WIN32
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
#elif defined(__APPLE__)
	pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#endif
}

} // namespace

QColor MediaStrip::behind()
{
	return QColor(0x46, 0x46, 0x4c); /* white and black text can both be read */
}

bool MediaFacts::fewKeyFrames() const
{
	if (keyFrames.isEmpty() || length <= 3000)
		return false;
	double longest = 1 - keyFrames.last();
	for (int i = 1; i < keyFrames.size(); i++)
		longest = std::max(longest, keyFrames[i] - keyFrames[i - 1]);
	return keyFrames.size() == 1 || longest * (double)length > 12000;
}

qint64 MediaFacts::reachable(qint64 ms) const
{
	if (keyFrames.isEmpty() || length <= 0)
		return ms;
	qint64 best = -1;
	for (double k : keyFrames) {
		/* A little after it, or OBS could take the one before. */
		qint64 at = (qint64)(k * (double)length) + (k > 0 ? 15 : 0);
		if (best < 0 || std::abs(at - ms) < std::abs(best - ms))
			best = at;
	}
	return std::abs(best - ms) > (keyFrames.size() == 1 ? 1500 : 10000) ? -1 : best;
}

QRect MediaStrip::pictureAt(double ms) const
{
	QSize size = pictureSize();
	int index = length > 0 ? std::clamp((int)(ms * count / length), 0, std::max(0, count - 1)) : 0;
	return QRect(QPoint(index * size.width(), 0), size);
}

MediaStrips &MediaStrips::instance()
{
	static MediaStrips strips;
	return strips;
}

void MediaStrips::shutdown()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		stopping = true;
	}
	wake.notify_all();
	if (thread.joinable())
		thread.join();
	strips.clear();
	drawn.clear(); /* no pixmap may outlive the application */
}

std::shared_ptr<const MediaStrip> MediaStrips::get(const QString &path)
{
	if (Kept *kept = strips.object(path))
		return kept->strip;
	if (path.isEmpty() || asked.contains(path) || stopping)
		return nullptr;
	asked.insert(path);
	{
		std::lock_guard<std::mutex> lock(mutex);
		queue.prepend(path);
	}
	if (!thread.joinable())
		thread = std::thread([this]() { run(); });
	wake.notify_all();
	return nullptr;
}

void MediaStrips::forget(const QString &path)
{
	known.remove(path);
}

std::shared_ptr<const MediaFacts> MediaStrips::facts(const QString &path)
{
	if (path.isEmpty())
		return nullptr;
	Facts &now = known[path];
	const qint64 time = QDateTime::currentMSecsSinceEpoch();
	const bool old = !now.facts || time - now.at > (now.facts->exists ? 60000 : 3000);
	if (!now.asked && old && !stopping) {
		now.asked = true;
		auto found = std::make_shared<MediaFacts>();
		FileJobs::post(
			this,
			[path, found]() {
				static const std::atomic<bool> never{false};
				found->exists = QFileInfo(path).isFile();
				if (!found->exists)
					return;
				found->keyFrames = keyFrames(path);
				Reader reader(ffmpeg(), never);
				if (ffmpeg().ok && reader.open(path)) {
					found->sound = reader.hasAudio();
					found->length = reader.length();
				}
			},
			[this, path, found]() {
				known[path] = {found, QDateTime::currentMSecsSinceEpoch(), false};
				emit factsReady(path);
			});
	}
	return now.facts;
}

void MediaStrips::publish(const QString &path, std::shared_ptr<MediaStrip> strip, bool final)
{
	QMetaObject::invokeMethod(
		this,
		[this, path, strip, final]() {
			if (stopping)
				return;
			int cost = (int)(strip->sheet.sizeInBytes() / 1024) + 4;
			strips.insert(path, new Kept{strip}, cost);
			if (final)
				asked.remove(path);
			const QString start = path + "|";
			for (const QString &key : drawn.keys())
				if (key.startsWith(start))
					drawn.remove(key);
			emit ready(path);
		},
		Qt::QueuedConnection);
}

void MediaStrips::run()
{
	os_set_thread_name("mediaboard filmstrips");
	lowPriority();
	const Ffmpeg &av = ffmpeg();

	while (!stopping) {
		QString path;
		{
			std::unique_lock<std::mutex> lock(mutex);
			wake.wait(lock, [this]() { return stopping || !queue.isEmpty(); });
			if (stopping)
				return;
			path = queue.takeFirst();
		}
		auto strip = std::make_shared<MediaStrip>();
		QString file = cacheFile(path);
		if (!QFileInfo(path).isFile()) {
			publish(path, strip, true);
			continue;
		}
		if (readCache(file, *strip)) {
			publish(path, strip, true);
			continue;
		}
		*strip = MediaStrip();

		QImageReader image(path);
		image.setAutoTransform(true);
		if (image.canRead() && image.imageCount() <= 1) {
			strip->sheet = visiblePart(image.read());
			strip->count = strip->sheet.isNull() ? 0 : 1;
			publish(path, strip, true);
			continue;
		}

		Reader reader(av, stopping);
		if (av.ok && reader.open(path)) {
			strip->length = reader.length();
			if (strip->length <= 0)
				strip->length = reader.measure();
			bool enough = !reader.hasVideo() || strip->length <= 0 || reader.keyPictures(*strip);
			if (strip->count)
				publish(path, std::make_shared<MediaStrip>(*strip), false);
			if (reader.hasAudio()) {
				reader.levels(*strip);
				if (!enough)
					publish(path, std::make_shared<MediaStrip>(*strip), false);
			}
			if (!enough && strip->length < 10 * 60 * 1000)
				reader.allPictures(*strip);
			if (!stopping && !strip->isEmpty())
				writeCache(file, *strip);
		}
		publish(path, strip, true);
	}
}

int MediaStrips::waveHeight(const MediaStrip &strip, int height)
{
	return strip.peaks.isEmpty() ? 0 : !strip.count ? height : height >= 32 ? height * 28 / 100 : 0;
}

int MediaStrips::waveHeight(const QString &path, int height)
{
	auto strip = get(path);
	return strip ? waveHeight(*strip, height) : 0;
}

QPixmap MediaStrips::render(const QString &path, const QSize &size, qreal ratio, qint64 start, qint64 end, double gain)
{
	if (size.width() < 8 || size.height() < 4)
		return QPixmap();
	QString key = QString("%1|%2x%3|%4|%5|%6|%7")
			      .arg(path)
			      .arg(size.width())
			      .arg(size.height())
			      .arg(ratio)
			      .arg(start)
			      .arg(end)
			      .arg((int)std::lround(gain * 100));
	if (QPixmap *known = drawn.object(key))
		return *known;

	auto strip = get(path);
	QPixmap out(size * ratio);
	out.setDevicePixelRatio(ratio);
	out.fill(QColor(16, 16, 18));
	if (!strip)
		return out;
	if (strip->length > 0) {
		end = end > 0 ? std::min(end, strip->length) : strip->length;
		start = std::clamp<qint64>(start, 0, std::max<qint64>(0, end - 1));
	}

	QPainter p(&out);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	const int w = size.width(), h = size.height();
	int wave = waveHeight(*strip, h);
	int high = h - wave;
	if (strip->count && high > 0) {
		QSize picture = strip->pictureSize();
		/* Pieces of picture: with some room around each. */
		const bool piece = strip->sheet.hasAlphaChannel();
		const int room = piece ? std::max(2, high / 8) : 0;
		if (piece) {
			p.fillRect(0, 0, w, high, MediaStrip::behind());
			high -= 2 * room;
		}
		double wide = std::max(4.0, (double)high * picture.width() / picture.height());
		/* A picture doesn't change: once is enough. */
		const bool fixed = piece || strip->length <= 0;
		if (fixed) {
			if (!piece)
				p.fillRect(0, 0, w, high, MediaStrip::behind());
			const double most = w - room * 4, fit = std::min(1.0, most / wide);
			p.drawImage(QRectF(room * 2, room + high * (1 - fit) / 2, wide * fit, high * fit), strip->sheet,
				    QRectF(0, 0, picture.width(), picture.height()));
		}
		for (double x = 0; !fixed && x < w; x += wide) {
			double at = start + std::min(1.0, (x + wide / 2) / w) * (double)(end - start);
			p.drawImage(QRectF(x, 0, wide, high), strip->sheet, QRectF(strip->pictureAt(at)));
		}
	}
	if (wave > 0) {
		p.fillRect(0, high, w, wave, QColor(0x25, 0x5d, 0x8c));
		const int steps = (int)(w * ratio);
		const int count = (int)strip->peaks.size();
		for (int i = 0; i < steps; i++) {
			auto place = [&](int step) {
				double at = start + (double)(end - start) * step / steps;
				return std::clamp((int)(at * count / std::max<qint64>(1, strip->length)), 0, count - 1);
			};
			int top = 0;
			for (int b = place(i), last = std::max(b, place(i + 1) - 1); b <= last; b++)
				top = std::max(top, (int)(uint8_t)strip->peaks[b]);
			double tall = std::max(0.5, (wave - 2) * std::pow(std::min(1.0, top / 255.0 * gain), 0.7));
			p.fillRect(QRectF(i / ratio, h - tall, 1 / ratio, tall), QColor(0xe4, 0xee, 0xf6));
		}
	}
	p.end();
	drawn.insert(key, new QPixmap(out), (int)((qint64)out.width() * out.height() * 4 / 1024) + 1);
	return out;
}
