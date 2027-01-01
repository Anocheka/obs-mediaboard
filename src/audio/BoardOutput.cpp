#include "BoardOutput.hpp"

#include <obs.hpp>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX /* std::min and std::max stay usable */
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

const char *const BoardOutput::Id = "mediaboard_output";

namespace {
constexpr uint64_t Margin = 25000000;    /* ns a sound waits before it is mixed: its next packet can be late */
constexpr uint64_t Silence = 1000000000; /* ns without sound before the output rests */

/* What one media sent and the board has not mixed yet. */
struct Tap {
	obs_source_t *key = nullptr;
	OBSWeakSourceAutoRelease weak;
	std::mutex mutex;
	std::vector<float> ring[MAX_AUDIO_CHANNELS];
	size_t channels, size, read = 0, filled = 0;
	uint64_t startAt = 0; /* 0: waits for a sound */

	Tap(obs_source_t *source, size_t channels_, size_t size_)
		: key(source),
		  weak(obs_source_get_weak_source(source)),
		  channels(channels_),
		  size(size_)
	{
		for (size_t c = 0; c < channels; c++)
			ring[c].resize(size);
		obs_source_add_audio_capture_callback(source, captured, this);
	}

	~Tap()
	{
		OBSSourceAutoRelease source = obs_weak_source_get_source(weak);
		if (source)
			obs_source_remove_audio_capture_callback(source, captured, this);
	}

	/* When the media is read, after its filters: before the buffering OBS
	 * adds to the whole mix, which can last a second. */
	static void captured(void *param, obs_source_t *, const struct audio_data *data, bool)
	{
		Tap *t = static_cast<Tap *>(param);
		std::lock_guard<std::mutex> lock(t->mutex);
		size_t frames = std::min<size_t>(data->frames, t->size - t->filled);
		if (!frames)
			return;
		if (!t->startAt)
			t->startAt = os_gettime_ns() + Margin;
		for (size_t c = 0; c < t->channels; c++) {
			const float *in = reinterpret_cast<const float *>(data->data[c]);
			for (size_t f = 0; f < frames; f++)
				t->ring[c][(t->read + t->filled + f) % t->size] = in ? in[f] : 0.0f;
		}
		t->filled += frames;
	}

	bool mix(struct audio_output_data *out, size_t outChannels, uint64_t now)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!startAt || now < startAt)
			return false;
		size_t frames = std::min<size_t>(filled, AUDIO_OUTPUT_FRAMES);
		for (size_t c = 0; c < std::min(channels, outChannels); c++)
			for (size_t f = 0; f < frames; f++)
				out->data[c][f] += ring[c][(read + f) % size];
		read = (read + frames) % size;
		filled -= frames;
		if (frames < AUDIO_OUTPUT_FRAMES)
			startAt = 0; /* the end, or a pause */
		return true;
	}
};

struct Output {
	obs_source_t *self;
	std::mutex mutex;
	OBSSource scene;
	std::mutex tapsMutex;
	std::vector<std::unique_ptr<Tap>> taps;
	std::atomic<bool> bypass{false};
	/* audio thread only */
	uint64_t mixedAt = 0, nextTs = 0, soundAt = 0;

	OBSSource current()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return scene;
	}
};

/* Tells how late the mix of OBS is. */
void mixTick(void *param, size_t, struct audio_data *data)
{
	static_cast<Output *>(param)->mixedAt = data->timestamp;
}

void *create(obs_data_t *, obs_source_t *source)
{
	Output *o = new Output;
	o->self = source;
	audio_output_connect(obs_get_audio(), 0, nullptr, mixTick, o);
	return o;
}

void destroy(void *data)
{
	audio_output_disconnect(obs_get_audio(), 0, mixTick, data);
	delete static_cast<Output *>(data);
}

uint32_t width(void *data)
{
	OBSSource scene = static_cast<Output *>(data)->current();
	return scene ? obs_source_get_width(scene) : 0;
}

uint32_t height(void *data)
{
	OBSSource scene = static_cast<Output *>(data)->current();
	return scene ? obs_source_get_height(scene) : 0;
}

void render(void *data, gs_effect_t *)
{
	if (OBSSource scene = static_cast<Output *>(data)->current())
		obs_source_video_render(scene);
}

enum gs_color_space colorSpace(void *data, size_t count, const enum gs_color_space *preferred)
{
	OBSSource scene = static_cast<Output *>(data)->current();
	return scene ? obs_source_get_color_space(scene, count, preferred) : GS_CS_SRGB;
}

void enumActive(void *data, obs_source_enum_proc_t callback, void *param)
{
	Output *o = static_cast<Output *>(data);
	if (OBSSource scene = o->current())
		callback(o->self, scene, param);
}

/* Audio thread, at each block of the OBS mix. */
bool mixAudio(void *data, uint64_t *ts, struct audio_output_data *out, size_t channels, size_t rate)
{
	Output *o = static_cast<Output *>(data);
	uint64_t now = os_gettime_ns();
	bool sound = false;
	{
		std::lock_guard<std::mutex> lock(o->tapsMutex);
		for (auto &tap : o->taps)
			sound |= tap->mix(out, channels, now);
	}
	if (o->bypass) {
		for (size_t c = 0; c < channels; c++)
			std::fill_n(out->data[c], AUDIO_OUTPUT_FRAMES, 0.0f);
	}

	uint64_t block = audio_frames_to_ns(rate, AUDIO_OUTPUT_FRAMES);
	if (sound) {
		o->soundAt = now;
	} else if (now - o->soundAt > Silence) {
		o->nextTs = 0;
		return false;
	}
	if (!o->nextTs || now > o->nextTs + 4 * block) {
		/* The time the sound was read, to stay in sync with the pictures;
		 * but not before what OBS mixes now. */
		o->nextTs = std::max(now - Margin - block, std::min(o->mixedAt + 2 * block, now));
		obs_source_set_async_decoupled(o->self, true); /* forgets the previous times */
		obs_source_set_async_decoupled(o->self, false);
	}
	*ts = o->nextTs;
	o->nextTs += block;
	return true;
}
} // namespace

std::function<obs_missing_files_t *(obs_source_t *)> BoardOutput::missingFiles;

void BoardOutput::registerSource()
{
	struct obs_source_info info = {};
	info.id = Id;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB |
			    OBS_SOURCE_DO_NOT_DUPLICATE | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) {
		return "Mediaboard";
	};
	info.create = create;
	info.destroy = destroy;
	info.get_width = width;
	info.get_height = height;
	info.video_render = render;
	info.video_get_color_space = colorSpace;
	info.enum_active_sources = enumActive;
	info.audio_mix = mixAudio;
	info.missing_files = [](void *data) {
		return BoardOutput::missingFiles ? BoardOutput::missingFiles(static_cast<Output *>(data)->self)
						 : nullptr;
	};
	/* Without what newer versions of OBS add: older ones would refuse it. */
	obs_register_source_s(&info, offsetof(struct obs_source_info, video_get_color_space) + sizeof(void *));
}

void BoardOutput::setScene(obs_source_t *output, obs_scene_t *scene)
{
	Output *o = output ? static_cast<Output *>(obs_obj_get_data(output)) : nullptr;
	OBSSource next = scene ? obs_scene_get_source(scene) : nullptr;
	if (!o)
		return;
	OBSSource previous = o->current();
	if (previous == next)
		return;
	/* The new one first: what is in both keeps playing. */
	if (next && !obs_source_add_active_child(output, next))
		return;
	{
		std::lock_guard<std::mutex> lock(o->mutex);
		o->scene = next;
	}
	if (previous)
		obs_source_remove_active_child(output, previous);
}

void BoardOutput::setBypass(obs_source_t *output, bool bypass)
{
	if (Output *o = output ? static_cast<Output *>(obs_obj_get_data(output)) : nullptr)
		o->bypass = bypass;
}

void BoardOutput::setMedia(obs_source_t *output, const std::vector<obs_source_t *> &media)
{
	Output *o = output ? static_cast<Output *>(obs_obj_get_data(output)) : nullptr;
	struct obs_audio_info info = {};
	if (!o || !obs_get_audio_info(&info))
		return;

	/* Only this (the UI) thread changes the list: reading needs no lock.
	 * The callbacks are added and removed outside of it. */
	std::vector<std::unique_ptr<Tap>> taps, removed;
	for (obs_source_t *source : media) {
		bool known =
			std::any_of(o->taps.begin(), o->taps.end(), [&](const auto &t) { return t->key == source; });
		if (source && !known)
			taps.push_back(
				std::make_unique<Tap>(source, get_audio_channels(info.speakers), info.samples_per_sec));
	}
	{
		std::lock_guard<std::mutex> lock(o->tapsMutex);
		for (auto &t : o->taps)
			(std::find(media.begin(), media.end(), t->key) != media.end() ? taps : removed)
				.push_back(std::move(t));
		o->taps.swap(taps);
	}
}

namespace {
/* Built for OBS 31: what came later is looked for when it runs. */
template<typename T> T obsFunction(const char *name)
{
#ifdef _WIN32
	HMODULE module = GetModuleHandleA("obs.dll");
	return module ? reinterpret_cast<T>(reinterpret_cast<void *>(GetProcAddress(module, name))) : nullptr;
#else
	return reinterpret_cast<T>(dlsym(RTLD_DEFAULT, name));
#endif
}

using GetMonitoring = bool (*)(const obs_source_t *);
using SetMonitoring = void (*)(obs_source_t *, bool);

GetMonitoring newGet()
{
	static const GetMonitoring get = obsFunction<GetMonitoring>("obs_source_get_monitoring_enabled");
	return get;
}

SetMonitoring newSet()
{
	static const SetMonitoring set = obsFunction<SetMonitoring>("obs_source_set_monitoring_enabled");
	return set;
}
} // namespace

bool BoardOutput::monitored(obs_source_t *source)
{
	return newGet() ? newGet()(source) : obs_source_get_monitoring_type(source) != OBS_MONITORING_TYPE_NONE;
}

bool BoardOutput::monitorOnly(obs_source_t *source)
{
	return !newGet() && obs_source_get_monitoring_type(source) == OBS_MONITORING_TYPE_MONITOR_ONLY;
}

void BoardOutput::setMonitored(obs_source_t *source, bool on)
{
	if (newSet())
		newSet()(source, on);
	else
		obs_source_set_monitoring_type(source,
					       on ? OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT : OBS_MONITORING_TYPE_NONE);
}
