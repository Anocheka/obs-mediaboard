#pragma once

#include <obs.hpp>

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <functional>
#include <memory>
#include <vector>

class MidiDialog;
class RtMidiIn;

struct MidiMessage {
	enum Type { None, Note, Control, Program, Pitch };
	QString device;
	int type = None;
	int channel = 0; /* 0-15 */
	int number = 0;
	int value = 0; /* 0-127 */

	bool sameControl(const MidiMessage &o) const
	{
		return type == o.type && channel == o.channel && number == o.number && device == o.device;
	}
	QString text() const;
};

/* One key, pad, knob or fader and what it does. */
struct MidiMapping {
	bool enabled = true;
	MidiMessage control;
	QString board;       /* id, empty for the first one */
	QString uuid, media; /* empty: the whole board; the name is for the saved file */
	QString action = "ToggleMedia";
	int last = 0;
};

/* Triggers the media and the boards from MIDI controllers. Devices are only
 * opened when they were ticked in the window. */
class MidiControl : public QObject {
public:
	~MidiControl();
	static MidiControl &instance();

	/* With the scene collection. */
	void saveMappings(obs_data_t *saveData);
	void loadMappings(obs_data_t *saveData);

	void openInputs();
	void shutdown();
	void showDialog(QWidget *parent);

private:
	friend class MidiDialog;

	struct Input;

	static QStringList available();
	QStringList wanted();
	void setWanted(const QStringList &names);
	void received(const MidiMessage &message);

	std::vector<std::unique_ptr<Input>> inputs;
	std::vector<MidiMapping> mappings;
	QTimer retryTimer;
	QPointer<MidiDialog> dialog;
};
