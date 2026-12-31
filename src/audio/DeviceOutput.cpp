#include "DeviceOutput.hpp"
#include "miniaudio-config.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

struct DeviceOutput::Core {
	enum State { Opening, Running, Failed };

	ma_device device;
	bool open = false; /* worker thread only */
	std::atomic<int> state{Opening};
	std::atomic<bool> canceled{false};
	uint32_t rate = 48000;
	size_t channels = 2;
	std::mutex tapsMutex;
	std::vector<std::unique_ptr<Tap>> taps;

	void openDevice(const QString &id, const QString &name);
	void closeDevice();
	void mix(float *out, uint32_t frames);
};

/* What one source sent and the device has not played yet. */
struct DeviceOutput::Tap {
	size_t channels = 2;
	obs_source_t *key = nullptr;
	OBSWeakSourceAutoRelease weak;
	ma_pcm_rb buffer;
	bool filling = true; /* device thread only */
	bool valid = false;

	~Tap()
	{
		OBSSourceAutoRelease source = obs_weak_source_get_source(weak);
		if (source)
			obs_source_remove_audio_capture_callback(source, DeviceOutput::captured, this);
		if (valid)
			ma_pcm_rb_uninit(&buffer);
	}
};

namespace {
struct Context {
	ma_context context;
	bool ok;
	Context() { ok = ma_context_init(nullptr, 0, nullptr, &context) == MA_SUCCESS; }
	~Context()
	{
		if (ok)
			ma_context_uninit(&context);
	}
};

/* One for the lists in the menus, one for the worker thread. */
ma_context *listContext()
{
	static Context c;
	return c.ok ? &c.context : nullptr;
}

ma_context *deviceContext()
{
	static Context c;
	return c.ok ? &c.context : nullptr;
}

class Worker {
public:
	void run(std::function<void()> job)
	{
		std::unique_lock<std::mutex> lock(mutex);
		if (quit) { /* OBS is closing */
			lock.unlock();
			job();
			return;
		}
		jobs.push_back(std::move(job));
		if (!thread.joinable())
			thread = std::thread([this]() { loop(); });
		wake.notify_one();
	}

	void finish()
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			quit = true;
			wake.notify_one();
		}
		if (thread.joinable())
			thread.join();
	}

private:
	void loop()
	{
		std::unique_lock<std::mutex> lock(mutex);
		while (true) {
			wake.wait(lock, [this]() { return quit || !jobs.empty(); });
			if (jobs.empty())
				return;
			std::function<void()> job = std::move(jobs.front());
			jobs.pop_front();
			lock.unlock();
			job();
			job = nullptr;
			lock.lock();
		}
	}

	std::mutex mutex;
	std::condition_variable wake;
	std::deque<std::function<void()>> jobs;
	std::thread thread;
	bool quit = false;
};

Worker worker;

QString idString(const ma_device_id &id)
{
	QByteArray raw(reinterpret_cast<const char *>(&id), sizeof(id));
	int end = (int)raw.size();
	while (end > 0 && raw[end - 1] == 0)
		end--;
	return QString::fromLatin1(raw.left(end).toHex());
}
} // namespace

DeviceOutput::~DeviceOutput()
{
	stop();
}

void DeviceOutput::shutdown()
{
	worker.finish();
}

QList<DeviceOutput::Device> DeviceOutput::devices()
{
	QList<Device> out;
	ma_context *context = listContext();
	ma_device_info *infos = nullptr;
	ma_uint32 count = 0;
	if (!context || ma_context_get_devices(context, &infos, &count, nullptr, nullptr) != MA_SUCCESS)
		return out;
	for (ma_uint32 i = 0; i < count; i++)
		out << Device{idString(infos[i].id), QString::fromUtf8(infos[i].name)};
	return out;
}

void DeviceOutput::start(const QString &id, const QString &name)
{
	stop();
	core = std::make_shared<Core>();
	struct obs_audio_info info = {};
	if (!obs_get_audio_info(&info)) {
		core->state = Core::Failed;
		return;
	}
	core->rate = info.samples_per_sec;
	core->channels = get_audio_channels(info.speakers);
	worker.run([c = core, id, name]() {
		if (!c->canceled)
			c->openDevice(id, name);
	});
}

void DeviceOutput::Core::openDevice(const QString &id, const QString &name)
{
	state = Failed;
	ma_context *context = deviceContext();
	ma_device_info *infos = nullptr;
	ma_uint32 count = 0;
	if (!context || ma_context_get_devices(context, &infos, &count, nullptr, nullptr) != MA_SUCCESS)
		return;
	const ma_device_info *found = nullptr;
	for (ma_uint32 i = 0; i < count && !found; i++)
		if (idString(infos[i].id) == id)
			found = &infos[i];
	for (ma_uint32 i = 0; i < count && !found; i++)
		if (QString::fromUtf8(infos[i].name) == name)
			found = &infos[i];
	if (!found)
		return;

	ma_device_id deviceId = found->id;
	ma_device_config config = ma_device_config_init(ma_device_type_playback);
	config.playback.pDeviceID = &deviceId;
	config.playback.format = ma_format_f32;
	config.playback.channels = 2;
	config.sampleRate = rate;
	config.pUserData = this;
	config.dataCallback = [](ma_device *dev, void *out, const void *, ma_uint32 frames) {
		static_cast<Core *>(dev->pUserData)->mix(static_cast<float *>(out), frames);
	};
	config.notificationCallback = [](const ma_device_notification *n) {
		if (n->type == ma_device_notification_type_stopped)
			static_cast<Core *>(n->pDevice->pUserData)->state = Failed;
	};

	if (ma_device_init(context, &config, &device) != MA_SUCCESS)
		return;
	open = true;
	state = Running;
	if (ma_device_start(&device) != MA_SUCCESS) {
		state = Failed;
		return;
	}
	blog(LOG_INFO, "[Mediaboard] monitoring on '%s'", found->name);
}

void DeviceOutput::Core::closeDevice()
{
	if (open)
		ma_device_uninit(&device); /* waits for the device thread */
	open = false;
}

void DeviceOutput::stop()
{
	if (!core)
		return;
	std::vector<std::unique_ptr<Tap>> old;
	{
		std::lock_guard<std::mutex> lock(core->tapsMutex);
		old.swap(core->taps);
	}
	old.clear(); /* silent from now on; the device closes when it can */
	core->canceled = true;
	worker.run([c = core]() { c->closeDevice(); });
	core.reset();
}

bool DeviceOutput::running() const
{
	return core && core->state != Core::Failed;
}

void DeviceOutput::setSources(const std::vector<obs_source_t *> &sources)
{
	if (!core || core->state != Core::Running)
		return;

	auto &taps = core->taps;
	std::vector<std::unique_ptr<Tap>> removed;
	{
		std::lock_guard<std::mutex> lock(core->tapsMutex);
		for (size_t i = 0; i < taps.size();) {
			bool keep = std::find(sources.begin(), sources.end(), taps[i]->key) != sources.end() &&
				    obs_weak_source_references_source(taps[i]->weak, taps[i]->key);
			if (keep) {
				i++;
				continue;
			}
			removed.push_back(std::move(taps[i]));
			taps.erase(taps.begin() + (ptrdiff_t)i);
		}
	}
	removed.clear();

	/* Only this (the UI) thread changes the list: reading needs no lock. */
	for (obs_source_t *source : sources) {
		if (std::any_of(taps.begin(), taps.end(), [&](const auto &t) { return t->key == source; }))
			continue;
		auto tap = std::make_unique<Tap>();
		tap->channels = core->channels;
		tap->key = source;
		tap->weak = obs_source_get_weak_source(source);
		if (ma_pcm_rb_init(ma_format_f32, 2, core->rate, nullptr, nullptr, &tap->buffer) != MA_SUCCESS)
			continue;
		tap->valid = true;
		Tap *raw = tap.get();
		{
			std::lock_guard<std::mutex> lock(core->tapsMutex);
			taps.push_back(std::move(tap));
		}
		obs_source_add_audio_capture_callback(source, captured, raw);
	}
}

/* OBS side: after the filters of the source, before its fader. */
void DeviceOutput::captured(void *param, obs_source_t *source, const struct audio_data *data, bool muted)
{
	Tap *tap = static_cast<Tap *>(param);
	if (!data->frames || !data->data[0])
		return;

	float volume = muted ? 0.0f : obs_source_get_volume(source);
	const float *left = reinterpret_cast<const float *>(data->data[0]);
	const float *right = tap->channels > 1 && data->data[1] ? reinterpret_cast<const float *>(data->data[1]) : left;

	ma_uint32 done = 0;
	while (done < data->frames) {
		ma_uint32 n = data->frames - done;
		void *to = nullptr;
		if (ma_pcm_rb_acquire_write(&tap->buffer, &n, &to) != MA_SUCCESS || n == 0)
			return; /* full: the device doesn't play, drop */
		float *f = static_cast<float *>(to);
		for (ma_uint32 i = 0; i < n; i++) {
			f[i * 2] = left[done + i] * volume;
			f[i * 2 + 1] = right[done + i] * volume;
		}
		ma_pcm_rb_commit_write(&tap->buffer, n);
		done += n;
	}
}

/* Device side */
void DeviceOutput::Core::mix(float *out, uint32_t frames)
{
	std::memset(out, 0, sizeof(float) * 2 * frames);

	std::lock_guard<std::mutex> lock(tapsMutex);
	for (auto &tap : taps) {
		ma_uint32 available = ma_pcm_rb_available_read(&tap->buffer);
		/* A little reserve, since OBS and the device have their own
		 * clocks; never more than a quarter of a second late. */
		ma_uint32 reserve = std::max<ma_uint32>(rate / 20, frames + rate / 100);
		if (tap->filling) {
			if (available < reserve)
				continue;
			tap->filling = false;
		}
		if (available > reserve + rate / 4) {
			ma_pcm_rb_seek_read(&tap->buffer, available - reserve);
			available = reserve;
		}
		if (available < frames)
			tap->filling = true; /* end of the media, or late */

		ma_uint32 done = 0, wanted = std::min<ma_uint32>(frames, available);
		while (done < wanted) {
			ma_uint32 n = wanted - done;
			void *from = nullptr;
			if (ma_pcm_rb_acquire_read(&tap->buffer, &n, &from) != MA_SUCCESS || n == 0)
				break;
			const float *f = static_cast<const float *>(from);
			for (ma_uint32 i = 0; i < n * 2; i++)
				out[done * 2 + i] += f[i];
			ma_pcm_rb_commit_read(&tap->buffer, n);
			done += n;
		}
	}
	for (uint32_t i = 0; i < frames * 2; i++)
		out[i] = std::clamp(out[i], -1.0f, 1.0f);
}
