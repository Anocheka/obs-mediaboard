#pragma once

#include <obs.hpp>

#include <QList>
#include <QString>

#include <memory>
#include <vector>

/* Plays what some OBS sources output on one audio device of the computer,
 * next to (and independent of) the OBS mix and its monitoring device.
 * Devices are opened and closed on a thread of their own: some virtual ones
 * (NDI...) take a while, and OBS must not wait for them. */
class DeviceOutput {
public:
	struct Device {
		QString id;
		QString name;
	};

	DeviceOutput() = default;
	~DeviceOutput();

	static QList<Device> devices();
	/* Before the plugin is unloaded: waits for the devices to close. */
	static void shutdown();

	/* Finds the device by id, then by name (ids can change). */
	void start(const QString &id, const QString &name);
	void stop();
	/* Opening or open; false when it failed or was unplugged. */
	bool running() const;

	void setSources(const std::vector<obs_source_t *> &sources);

private:
	struct Tap;
	struct Core;

	static void captured(void *param, obs_source_t *source, const struct audio_data *data, bool muted);

	std::shared_ptr<Core> core;
};
