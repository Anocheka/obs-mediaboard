#include "MidiControl.hpp"

#include "../Mediaboard.hpp"
#include "../PluginSettings.hpp"
#include "../models/MediaData.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <RtMidi.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

#define QTStr(str) QString(obs_module_text(str))
#define MainStr(str) QString(obs_frontend_get_locale_string(str))

QString MidiMessage::text() const
{
	static const char *names[] = {"", "Note", "CC", "Program", "Pitch"};
	if (type == None)
		return QString();
	QString out = QString("%1").arg(names[type]);
	if (type != Pitch)
		out += " " + QString::number(number);
	return out + QString("  (ch. %1)").arg(channel + 1);
}

struct MidiControl::Input {
	QString name;
	RtMidiIn port{RtMidi::UNSPECIFIED, "Mediaboard"};

	static void callback(double, std::vector<unsigned char> *bytes, void *data);
};

/* ---------- Window ---------- */

class MidiDialog : public QDialog {
public:
	MidiDialog(MidiControl &control_, QWidget *parent) : QDialog(parent), control(control_)
	{
		setAttribute(Qt::WA_DeleteOnClose);
		setWindowTitle(QTStr("PluginMenu") + " - " + QTStr("MidiControl"));
		resize(760, 480);
		QVBoxLayout *layout = new QVBoxLayout(this);

		layout->addWidget(new QLabel("<b>" + QTStr("Midi.Inputs") + "</b>", this));
		inputs = new QListWidget(this);
		inputs->setMaximumHeight(110);
		layout->addWidget(inputs);

		layout->addWidget(new QLabel("<b>" + QTStr("Midi.Mappings") + "</b>", this));
		table = new QTableWidget(0, 6, this);
		table->setHorizontalHeaderLabels({"", QTStr("Midi.Message"), "", QTStr("Mediaboard"),
						  QTStr("Midi.Media"), QTStr("Midi.Action")});
		table->verticalHeader()->hide();
		table->verticalHeader()->setDefaultSectionSize(36);
		table->setSelectionBehavior(QAbstractItemView::SelectRows);
		table->setEditTriggers(QAbstractItemView::NoEditTriggers);
		for (int c : {0, 1, 2})
			table->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
		for (int c : {3, 4, 5})
			table->horizontalHeader()->setSectionResizeMode(c, QHeaderView::Stretch);
		layout->addWidget(table, 1);

		last = new QLabel(this);
		layout->addWidget(last);

		QHBoxLayout *buttons = new QHBoxLayout();
		layout->addLayout(buttons);
		QPushButton *add = new QPushButton(QTStr("Midi.Add"), this);
		QPushButton *remove = new QPushButton(MainStr("Remove"), this);
		QPushButton *close = new QPushButton(MainStr("Close"), this);
		buttons->addWidget(add);
		buttons->addWidget(remove);
		buttons->addStretch();
		buttons->addWidget(close);
		for (QPushButton *b : {add, remove, close})
			b->setAutoDefault(false);
		connect(add, &QPushButton::clicked, this, [this]() {
			control.mappings.emplace_back();
			fillTable();
			table->selectRow(table->rowCount() - 1);
			learn(table->rowCount() - 1);
		});
		connect(remove, &QPushButton::clicked, this, [this]() {
			int row = table->currentRow();
			if (row < 0 || row >= (int)control.mappings.size())
				return;
			control.mappings.erase(control.mappings.begin() + row);
			learning = -1;
			fillTable();
		});
		connect(close, &QPushButton::clicked, this, &QDialog::close);

		connect(&refreshTimer, &QTimer::timeout, this, &MidiDialog::fillInputs);
		refreshTimer.start(2000);
		fillInputs();
		fillTable();
	}

	/* True when the message was used to set a mapping. */
	bool received(const MidiMessage &message)
	{
		last->setText(QTStr("Midi.Last")
				      .arg(QString("%1  =  %2   %3")
						   .arg(message.text())
						   .arg(message.value)
						   .arg(message.device)));
		if (learning < 0 || learning >= (int)control.mappings.size() || message.value == 0)
			return false;
		MidiMapping &m = control.mappings[(size_t)learning];
		m.control = message;
		m.last = message.value;
		learning = -1;
		fillTable();
		return true;
	}

private:
	void learn(int row)
	{
		learning = learning == row ? -1 : row;
		fillTable();
		if (learning >= 0 && control.inputs.empty())
			last->setText(QTStr("Midi.NoInput"));
	}

	void fillInputs()
	{
		QStringList wanted = control.wanted();
		QStringList found = MidiControl::available();
		QStringList all = found;
		for (const QString &name : wanted)
			if (!all.contains(name))
				all << name;
		QStringList state = all;
		state << QString::number(found.size());
		if (state == shownInputs)
			return;
		shownInputs = state;
		inputs->clear();
		inputs->setSelectionMode(QAbstractItemView::NoSelection);
		for (const QString &name : all) {
			QCheckBox *box = new QCheckBox(QString(name).replace("&", "&&"), inputs);
			box->setChecked(wanted.contains(name));
			/* Not plugged in: kept, and opened when it comes back. */
			QFont font = box->font();
			font.setItalic(!found.contains(name));
			box->setFont(font);
			QListWidgetItem *item = new QListWidgetItem(inputs);
			item->setSizeHint(box->sizeHint() + QSize(0, 6));
			inputs->setItemWidget(item, box);
			connect(box, &QCheckBox::toggled, this, [this, name](bool on) {
				QStringList names = control.wanted();
				names.removeAll(name);
				if (on)
					names << name;
				control.setWanted(names);
			});
		}
		if (all.isEmpty())
			(new QListWidgetItem(QTStr("Midi.None"), inputs))->setFlags(Qt::NoItemFlags);
	}

	void fillActions(QComboBox *box, const MidiMapping &m)
	{
		QSignalBlocker block(box);
		box->clear();
		if (m.uuid.isEmpty()) {
			box->addItem(QTStr("StopAll"), "StopAll");
			box->addItem(QTStr("SoundVolume"), "BoardVolume");
			box->addItem(MainStr("Mute"), "BoardMute");
			box->addItem(QTStr("Listen"), "Monitoring");
		} else {
			box->addItem(QTStr("HotkeyPlay"), "ToggleMedia");
			box->addItem(QTStr("HotkeyPause"), "PauseMedia");
			box->addItem(QTStr("HotkeyStop"), "StopMedia");
			box->addItem(QTStr("SoundVolume"), "MediaVolume");
			box->addItem(QTStr("Loop"), "LoopMedia");
		}
		box->setCurrentIndex(std::max(0, box->findData(m.action)));
	}

	void fillMedia(QComboBox *box, const MidiMapping &m)
	{
		QSignalBlocker block(box);
		box->clear();
		box->addItem(QTStr("Midi.WholeBoard"), QString());
		for (Mediaboard *b : Mediaboard::all())
			if (b->boardId == m.board)
				for (MediaObj *o : b->mediaObjects())
					box->addItem(o->getName(), o->getUUID());
		box->setCurrentIndex(std::max(0, box->findData(m.uuid)));
	}

	void fillTable()
	{
		int current = table->currentRow();
		table->setRowCount(0);
		for (int row = 0; row < (int)control.mappings.size(); row++) {
			MidiMapping &m = control.mappings[(size_t)row];
			table->insertRow(row);

			QCheckBox *on = new QCheckBox(table);
			on->setChecked(m.enabled);
			table->setCellWidget(row, 0, on);
			connect(on, &QCheckBox::toggled, this,
				[this, row](bool v) { control.mappings[(size_t)row].enabled = v; });

			QTableWidgetItem *text =
				new QTableWidgetItem(learning == row ? QTStr("Midi.Learning") : m.control.text());
			text->setToolTip(m.control.device);
			table->setItem(row, 1, text);

			QPushButton *learnButton = new QPushButton(QTStr("Midi.Learn"), table);
			learnButton->setAutoDefault(false);
			learnButton->setCheckable(true);
			learnButton->setChecked(learning == row);
			table->setCellWidget(row, 2, learnButton);
			connect(
				learnButton, &QPushButton::clicked, this, [this, row]() { learn(row); },
				Qt::QueuedConnection);

			QComboBox *board = new QComboBox(table), *media = new QComboBox(table),
				  *action = new QComboBox(table);
			for (Mediaboard *b : Mediaboard::all())
				board->addItem(b->boardName, b->boardId);
			board->setCurrentIndex(std::max(0, board->findData(m.board)));
			fillMedia(media, m);
			fillActions(action, m);
			m.action = action->currentData().toString();
			table->setCellWidget(row, 3, board);
			table->setCellWidget(row, 4, media);
			table->setCellWidget(row, 5, action);

			connect(board, &QComboBox::currentIndexChanged, this, [this, row, board, media, action]() {
				MidiMapping &x = control.mappings[(size_t)row];
				x.board = board->currentData().toString();
				x.uuid.clear();
				x.media.clear();
				fillMedia(media, x);
				fillActions(action, x);
				x.action = action->currentData().toString();
			});
			connect(media, &QComboBox::currentIndexChanged, this, [this, row, media, action]() {
				MidiMapping &x = control.mappings[(size_t)row];
				x.uuid = media->currentData().toString();
				x.media = x.uuid.isEmpty() ? QString() : media->currentText();
				fillActions(action, x);
				x.action = action->currentData().toString();
			});
			connect(action, &QComboBox::currentIndexChanged, this, [this, row, action]() {
				control.mappings[(size_t)row].action = action->currentData().toString();
			});
		}
		if (current >= 0 && current < table->rowCount())
			table->selectRow(current);
	}

	MidiControl &control;
	QListWidget *inputs;
	QTableWidget *table;
	QLabel *last;
	QTimer refreshTimer;
	QStringList shownInputs;
	int learning = -1;
};

/* ---------- Devices ---------- */

MidiControl &MidiControl::instance()
{
	static MidiControl control;
	return control;
}

MidiControl::~MidiControl() = default;

QStringList MidiControl::available()
{
	QStringList out;
	try {
		RtMidiIn probe(RtMidi::UNSPECIFIED, "Mediaboard");
		for (unsigned i = 0; i < probe.getPortCount(); i++)
			out << QString::fromStdString(probe.getPortName(i));
	} catch (RtMidiError &e) {
		blog(LOG_WARNING, "[Mediaboard] MIDI: %s", e.getMessage().c_str());
	}
	return out;
}

QStringList MidiControl::wanted()
{
	QStringList out;
	OBSDataAutoRelease settings = PluginSettings::load();
	OBSDataArrayAutoRelease list = obs_data_get_array(settings, "midi_inputs");
	for (size_t i = 0; i < obs_data_array_count(list); i++) {
		OBSDataAutoRelease d = obs_data_array_item(list, i);
		out << QString::fromUtf8(obs_data_get_string(d, "name"));
	}
	return out;
}

void MidiControl::setWanted(const QStringList &names)
{
	OBSDataAutoRelease settings = PluginSettings::load();
	OBSDataArrayAutoRelease list = obs_data_array_create();
	for (const QString &name : names) {
		OBSDataAutoRelease d = obs_data_create();
		obs_data_set_string(d, "name", name.toUtf8().constData());
		obs_data_array_push_back(list, d);
	}
	obs_data_set_array(settings, "midi_inputs", list);
	PluginSettings::save(settings);
	openInputs();
}

/* On the thread of the driver. */
void MidiControl::Input::callback(double, std::vector<unsigned char> *bytes, void *data)
{
	const auto &b = *bytes;
	if (b.size() < 2)
		return;
	MidiMessage m;
	m.device = static_cast<Input *>(data)->name;
	m.channel = b[0] & 0x0F;
	m.number = b[1];
	int third = b.size() > 2 ? b[2] : 0;
	switch (b[0] & 0xF0) {
	case 0x80:
		m.type = MidiMessage::Note;
		break;
	case 0x90:
		m.type = MidiMessage::Note;
		m.value = third;
		break;
	case 0xB0:
		m.type = MidiMessage::Control;
		m.value = third;
		break;
	case 0xC0:
		m.type = MidiMessage::Program;
		m.value = 127;
		break;
	case 0xE0:
		m.type = MidiMessage::Pitch;
		m.number = 0;
		m.value = third;
		break;
	default:
		return;
	}
	MidiControl *control = &instance();
	QMetaObject::invokeMethod(control, [control, m]() { control->received(m); }, Qt::QueuedConnection);
}

void MidiControl::openInputs()
{
	QStringList names = wanted();
	QStringList present = names.isEmpty() ? QStringList() : available();
	inputs.erase(
		std::remove_if(inputs.begin(), inputs.end(),
			       [&](const auto &i) { return !names.contains(i->name) || !present.contains(i->name); }),
		inputs.end());

	bool missing = false;
	for (const QString &name : names) {
		if (std::any_of(inputs.begin(), inputs.end(), [&](const auto &i) { return i->name == name; }))
			continue;
		try {
			auto input = std::make_unique<Input>();
			input->name = name;
			for (unsigned i = 0; i < input->port.getPortCount() && !input->port.isPortOpen(); i++)
				if (QString::fromStdString(input->port.getPortName(i)) == name)
					input->port.openPort(i, "Mediaboard");
			if (!input->port.isPortOpen()) {
				missing = true;
				continue;
			}
			input->port.setCallback(Input::callback, input.get());
			inputs.push_back(std::move(input));
			blog(LOG_INFO, "[Mediaboard] MIDI input '%s'", name.toUtf8().constData());
		} catch (RtMidiError &e) {
			missing = true;
			blog(LOG_WARNING, "[Mediaboard] MIDI: %s", e.getMessage().c_str());
		}
	}

	/* A chosen device is not there: look again now and then. */
	if (!retryTimer.isActive() && missing) {
		connect(&retryTimer, &QTimer::timeout, this, &MidiControl::openInputs, Qt::UniqueConnection);
		retryTimer.start(5000);
	} else if (!missing) {
		retryTimer.stop();
	}
}

void MidiControl::shutdown()
{
	retryTimer.stop();
	inputs.clear();
	mappings.clear();
	if (dialog)
		delete dialog.data();
}

void MidiControl::received(const MidiMessage &message)
{
	if (dialog && dialog->received(message))
		return;

	for (MidiMapping &m : mappings) {
		if (!m.enabled || !m.control.sameControl(message))
			continue;
		bool fader = m.action.endsWith("Volume");
		/* Buttons act once, when they are pressed. */
		bool pressed = message.type == MidiMessage::Note || message.type == MidiMessage::Program
				       ? message.value > 0
				       : message.value >= 64 && m.last < 64;
		m.last = message.value;
		if (!fader && !pressed)
			continue;
		if (fader && message.type == MidiMessage::Note)
			continue;
		for (Mediaboard *b : Mediaboard::all()) {
			if (b->boardId != m.board)
				continue;
			MediaObj *obj = m.uuid.isEmpty() ? nullptr : MediaObj::findByUUID(m.uuid);
			if (obj || m.uuid.isEmpty())
				b->remoteCommand(m.action, obj, message.value * 100 / 127);
			break;
		}
	}
}

void MidiControl::showDialog(QWidget *parent)
{
	if (!dialog)
		dialog = new MidiDialog(*this, parent);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

/* ---------- Saved with the scene collection ---------- */

void MidiControl::saveMappings(obs_data_t *saveData)
{
	OBSDataArrayAutoRelease list = obs_data_array_create();
	for (MidiMapping &m : mappings) {
		if (MediaObj *obj = m.uuid.isEmpty() ? nullptr : MediaObj::findByUUID(m.uuid))
			m.media = obj->getName(); /* it can have been renamed */
		OBSDataAutoRelease d = obs_data_create();
		obs_data_set_bool(d, "enabled", m.enabled);
		obs_data_set_string(d, "device", m.control.device.toUtf8().constData());
		obs_data_set_int(d, "type", m.control.type);
		obs_data_set_int(d, "channel", m.control.channel);
		obs_data_set_int(d, "number", m.control.number);
		obs_data_set_string(d, "board", m.board.toUtf8().constData());
		obs_data_set_string(d, "media", m.media.toUtf8().constData());
		obs_data_set_string(d, "action", m.action.toUtf8().constData());
		obs_data_array_push_back(list, d);
	}
	obs_data_set_array(saveData, "mediaboard_midi", list);
}

void MidiControl::loadMappings(obs_data_t *saveData)
{
	mappings.clear();
	OBSDataArrayAutoRelease list = obs_data_get_array(saveData, "mediaboard_midi");
	for (size_t i = 0; i < obs_data_array_count(list); i++) {
		OBSDataAutoRelease d = obs_data_array_item(list, i);
		MidiMapping m;
		m.enabled = obs_data_get_bool(d, "enabled");
		m.control.device = QString::fromUtf8(obs_data_get_string(d, "device"));
		m.control.type =
			std::clamp((int)obs_data_get_int(d, "type"), (int)MidiMessage::None, (int)MidiMessage::Pitch);
		m.control.channel = (int)obs_data_get_int(d, "channel");
		m.control.number = (int)obs_data_get_int(d, "number");
		m.board = QString::fromUtf8(obs_data_get_string(d, "board"));
		m.media = QString::fromUtf8(obs_data_get_string(d, "media"));
		m.action = QString::fromUtf8(obs_data_get_string(d, "action"));
		if (!m.media.isEmpty()) {
			for (Mediaboard *b : Mediaboard::all())
				if (b->boardId == m.board)
					if (MediaObj *obj = b->findSound(m.media))
						m.uuid = obj->getUUID();
			if (m.uuid.isEmpty())
				continue; /* the media is gone */
		}
		mappings.push_back(m);
	}
	openInputs();
}
