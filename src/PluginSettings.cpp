#include "PluginSettings.hpp"
#include "components/SceneTree.hpp"

#include "audio/DeviceOutput.hpp"

#include "plugin-support.h"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/platform.h>
#include <util/util.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QButtonGroup>
#include <QFrame>
#include <QHBoxLayout>
#include <QRadioButton>
#include <QLabel>
#include <QSlider>
#include <QSpinBox>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>

#define QTStr(str) QString(obs_module_text(str))
#define MainStr(str) QString(obs_frontend_get_locale_string(str))

namespace PluginSettings {

static BPtr<char> settingsFile()
{
	BPtr<char> folder = obs_module_config_path("");
	os_mkdirs(folder);
	return obs_module_config_path("settings.json");
}

OBSDataAutoRelease load()
{
	obs_data_t *settings = obs_data_create_from_json_file_safe(settingsFile(), "bak");
	return settings ? settings : obs_data_create();
}

void save(obs_data_t *settings)
{
	obs_data_save_json_safe(settings, settingsFile(), "tmp", "bak");
}

OBSDataAutoRelease defaults()
{
	OBSDataAutoRelease settings = load();
	OBSDataAutoRelease d = obs_data_get_obj(settings, "defaults");
	if (!d)
		d = obs_data_create();
	obs_data_set_default_bool(d, "allow_overlap", false);
	obs_data_set_default_bool(d, "stack_by_list", true);
	obs_data_set_default_int(d, "crossfade_ms", 1000);
	obs_data_set_default_bool(d, "double_click_toggle", true);
	obs_data_set_default_bool(d, "hide_covers", true);
	obs_data_set_default_bool(d, "hide_extensions", true);
	obs_data_set_default_bool(d, "filmstrip", true);
	obs_data_set_default_bool(d, "strip_full", true);
	obs_data_set_default_bool(d, "strip_names", true);
	obs_data_set_default_bool(d, "monitor_obs", true);
	obs_data_set_default_bool(d, "listen_send", true);
	obs_data_set_default_int(d, "strip_height", SceneTree::DefaultStrip);
	obs_data_set_default_int(d, "pad_width", SceneTree::MinTileWidth);
	return d;
}

static int unit = -1; /* read once */

bool decibels()
{
	if (unit < 0) {
		OBSDataAutoRelease settings = load();
		unit = obs_data_get_bool(settings, "volume_in_percent") ? 0 : 1;
	}
	return unit == 1;
}

QString volumeText(double amplitude)
{
	if (!decibels())
		return QString("%1 %").arg((int)std::lround(amplitude * 100));
	if (amplitude < 0.001)
		return QString::fromUtf8("-\u221E dB");
	const double db = 20 * std::log10(amplitude);
	return QString("%1%2 dB").arg(db >= 0.05 ? "+" : "").arg(std::fabs(db) < 0.05 ? 0.0 : db, 0, 'f', 1);
}

/* A page of the plugin: it opens without the internet. */
void openEncodingGuide()
{
	const bool french = QString(obs_get_locale()).startsWith("fr");
	BPtr<char> page = obs_module_file(french ? "help/encoding-fr.html" : "help/encoding-en.html");
	if (page)
		QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromUtf8(page.Get())));
}

static QLabel *heading(const QString &text, QWidget *parent)
{
	QLabel *label = new QLabel("<b>" + text.toHtmlEscaped() + "</b>", parent);
	label->setContentsMargins(0, 8, 0, 2);
	return label;
}

static QString link(const char *url, const char *text)
{
	return QString("<a href=\"%1\">%2</a>").arg(url, text);
}

void showDialog(QWidget *parent)
{
	OBSDataAutoRelease d = defaults();
	QDialog dialog(parent);
	dialog.setWindowTitle(QTStr("Settings.Title"));
	QVBoxLayout *layout = new QVBoxLayout(&dialog);
	/* Rows appear and disappear with the choices: the window follows. */
	layout->setSizeConstraint(QLayout::SetFixedSize);

	QLabel *title = heading(QTStr("Settings.Defaults"), &dialog);
	QFont font = title->font();
	font.setPointSizeF(font.pointSizeF() * 1.2);
	title->setFont(font);
	layout->addWidget(title);

	/* Two columns, since there can be many audio outputs. */
	QHBoxLayout *columns = new QHBoxLayout();
	columns->setSpacing(32);
	layout->addLayout(columns);
	QVBoxLayout *column = new QVBoxLayout();
	column->setSpacing(6);
	columns->addLayout(column);

	auto indented = [&](QWidget *w, int level) {
		QHBoxLayout *row = new QHBoxLayout();
		row->setContentsMargins(level * 22, 0, 0, 0);
		row->addWidget(w);
		row->addStretch();
		column->addLayout(row);
	};
	auto text = [&](const QString &t) {
		QLabel *label = new QLabel(t, &dialog);
		label->setContentsMargins(0, 8, 0, 0);
		column->addWidget(label);
	};
	auto check = [&](const QString &t, bool on, int level) {
		QCheckBox *box = new QCheckBox(t, &dialog);
		box->setChecked(on);
		indented(box, level);
		return box;
	};
	/* One of several: a group for each question. */
	auto choice = [&](const QString &t, QButtonGroup *group, bool on) {
		QRadioButton *button = new QRadioButton(t, &dialog);
		button->setChecked(on);
		group->addButton(button);
		indented(button, 0);
		return button;
	};

	text(QTStr("WhenMediaStarts"));
	QButtonGroup *modes = new QButtonGroup(&dialog);
	bool overlap = obs_data_get_bool(d, "allow_overlap");
	QRadioButton *several = choice(QTStr("AllowOverlap"), modes, overlap);
	QCheckBox *stack = check(QTStr("StackByList"), obs_data_get_bool(d, "stack_by_list"), 1);
	stack->setToolTip(QTStr("StackByList.Tip"));
	QRadioButton *single = choice(QTStr("PlayModeSingle"), modes, !overlap);
	QCheckBox *crossfade = check(QTStr("AutoCrossfade"), obs_data_get_bool(d, "auto_crossfade"), 1);
	QSpinBox *duration = new QSpinBox(&dialog);
	duration->setRange(0, 10000);
	duration->setSingleStep(100);
	duration->setSuffix(" ms");
	duration->setValue((int)obs_data_get_int(d, "crossfade_ms"));
	indented(duration, 2);

	text(QTStr("SceneSwitch"));
	QComboBox *sceneSwitch = new QComboBox(&dialog);
	sceneSwitch->addItems({QTStr("SceneSwitch.Keep"), QTStr("SceneSwitch.Sound"), QTStr("SceneSwitch.Picture"),
			       QTStr("SceneSwitch.Leave")});
	sceneSwitch->setCurrentIndex((int)obs_data_get_int(d, "scene_switch"));
	indented(sceneSwitch, 0);

	text(QTStr("TabOrder"));
	QComboBox *tabOrder = new QComboBox(&dialog);
	tabOrder->addItems({QTStr("TabOrder.First"), QTStr("TabOrder.Last")});
	tabOrder->setCurrentIndex(obs_data_get_bool(d, "last_tab_front") ? 1 : 0);
	indented(tabOrder, 0);

	text(QTStr("WhenClicked"));
	QButtonGroup *clicks = new QButtonGroup(&dialog);
	bool selectOnly = obs_data_get_bool(d, "click_select_mode");
	choice(QTStr("ClickPlay"), clicks, !selectOnly);
	QRadioButton *select = choice(QTStr("ClickSelectMode"), clicks, selectOnly);
	QWidget *doubleRow = new QWidget(&dialog);
	QHBoxLayout *doubleLayout = new QHBoxLayout(doubleRow);
	doubleLayout->setContentsMargins(0, 0, 0, 0);
	doubleLayout->addWidget(new QLabel(QTStr("DoubleClick"), doubleRow));
	QComboBox *doubleClick = new QComboBox(doubleRow);
	doubleClick->addItems({QTStr("DoubleClickToggle"), QTStr("DoubleClickPause"), QTStr("DoubleClickNothing")});
	doubleClick->setCurrentIndex(!obs_data_get_bool(d, "double_click_toggle") ? 2
				     : obs_data_get_bool(d, "double_click_pause") ? 1
										  : 0);
	doubleLayout->addWidget(doubleClick);
	indented(doubleRow, 1);

	text(QTStr("Display"));
	QButtonGroup *views = new QButtonGroup(&dialog);
	const bool gridMode = obs_data_get_bool(d, "grid_mode");
	const bool stripMode = !gridMode && obs_data_get_bool(d, "filmstrip");
	/* The size comes under the look it is for. */
	auto sizeSlider = [&](const char *key, int least, int most) {
		QWidget *row = new QWidget(&dialog);
		QHBoxLayout *rowLayout = new QHBoxLayout(row);
		rowLayout->setContentsMargins(0, 0, 0, 0);
		rowLayout->addWidget(new QLabel(QTStr("DisplaySize"), row));
		QSlider *slider = new QSlider(Qt::Horizontal, row);
		slider->setRange(least, most);
		slider->setValue((int)obs_data_get_int(d, key));
		slider->setMinimumWidth(160);
		rowLayout->addWidget(slider);
		indented(row, 1);
		return std::make_pair(row, slider);
	};
	choice(MainStr("List"), views, !gridMode && !stripMode);
	QRadioButton *grid = choice(QTStr("Grid"), views, gridMode);
	auto padSize = sizeSlider("pad_width", SceneTree::MinPad, SceneTree::MaxPad);
	QRadioButton *filmstrip = choice(QTStr("Filmstrip"), views, stripMode);
	filmstrip->setToolTip(QTStr("Filmstrip.Tip"));
	auto stripSize = sizeSlider("strip_height", SceneTree::MinStrip, SceneTree::MaxStrip);
	QCheckBox *stripFull = check(QTStr("StripFull"), obs_data_get_bool(d, "strip_full"), 1);
	QCheckBox *stripNames = check(QTStr("StripNames"), obs_data_get_bool(d, "strip_names"), 1);
	/* The line under the filmstrips is for the names: without them, the
	 * full height comes back. */
	auto linkNames = [stripFull, stripNames]() {
		if (!stripNames->isChecked())
			stripFull->setChecked(true);
		stripFull->setEnabled(stripNames->isChecked());
	};
	linkNames();
	QObject::connect(stripNames, &QCheckBox::toggled, &dialog, linkNames);
	QCheckBox *covers = check(QTStr("HideCovers"), obs_data_get_bool(d, "hide_covers"), 0);
	covers->setToolTip(QTStr("HideCovers.Tip"));
	QCheckBox *extensions = check(QTStr("HideExtensions"), obs_data_get_bool(d, "hide_extensions"), 0);

	column->addStretch();
	column = new QVBoxLayout();
	column->setSpacing(6);
	columns->addLayout(column);

	text(QTStr("FadesDefault"));
	auto fade = [&](const QString &name, const char *key) {
		QWidget *row = new QWidget(&dialog);
		QHBoxLayout *rowLayout = new QHBoxLayout(row);
		rowLayout->setContentsMargins(0, 0, 0, 0);
		rowLayout->addWidget(new QLabel(name, row));
		QSpinBox *spin = new QSpinBox(row);
		spin->setRange(0, 10000);
		spin->setSingleStep(100);
		spin->setSuffix(" ms");
		spin->setValue((int)obs_data_get_int(d, key));
		rowLayout->addWidget(spin);
		indented(row, 0);
		return spin;
	};
	QSpinBox *fadeIn = fade(QTStr("FadeIn"), "fade_in_ms"), *fadeOut = fade(QTStr("FadeOut"), "fade_out_ms");
	QCheckBox *linkFades = check(QTStr("LinkFades"), obs_data_get_bool(d, "link_fades"), 0);
	linkFades->setToolTip(QTStr("LinkFades.Tip"));
	for (auto pair : {std::make_pair(fadeIn, fadeOut), std::make_pair(fadeOut, fadeIn)})
		QObject::connect(pair.first, &QSpinBox::valueChanged, &dialog, [linkFades, other = pair.second](int v) {
			if (linkFades->isChecked())
				other->setValue(v);
		});

	text(QTStr("Listen"));
	QCheckBox *monitoring = check(QTStr("MonitoringOn"), obs_data_get_bool(d, "monitoring"), 0);
	const char *deviceName = nullptr, *deviceId = nullptr;
	obs_get_audio_monitoring_device(&deviceName, &deviceId);
	auto subtitle = [&](const char *key) {
		QLabel *label = new QLabel(QTStr(key), &dialog);
		label->setEnabled(false);
		indented(label, 1);
		return label;
	};
	QLabel *withObs = subtitle("Settings.MonitorWithObs");
	QCheckBox *obsOutput = check(QTStr("ListenObs").arg(QString::fromUtf8(deviceName ? deviceName : "")),
				     obs_data_get_bool(d, "monitor_obs"), 1);
	QFrame *line = new QFrame(&dialog);
	line->setFrameShape(QFrame::HLine);
	line->setFrameShadow(QFrame::Sunken);
	column->addWidget(line);
	QLabel *withOutputs = subtitle("Settings.MonitorWithOutputs");
	QList<std::pair<DeviceOutput::Device, QCheckBox *>> outputs;
	OBSDataArrayAutoRelease chosen = obs_data_get_array(d, "monitor_devices");
	QStringList chosenNames;
	for (size_t i = 0; i < obs_data_array_count(chosen); i++) {
		OBSDataAutoRelease o = obs_data_array_item(chosen, i);
		chosenNames << QString::fromUtf8(obs_data_get_string(o, "name"));
	}
	for (const DeviceOutput::Device &device : DeviceOutput::devices())
		outputs << std::make_pair(device, check(QString(device.name).replace("&", "&&"),
							chosenNames.contains(device.name), 1));
	/* Either OBS or other outputs, as in the menu of a board. */
	QObject::connect(obsOutput, &QCheckBox::toggled, &dialog, [&](bool on) {
		for (auto &o : outputs)
			if (on)
				o.second->setChecked(false);
	});
	for (auto &o : outputs)
		QObject::connect(o.second, &QCheckBox::toggled, &dialog, [obsOutput](bool on) {
			if (on)
				obsOutput->setChecked(false);
		});

	QCheckBox *send = check(QTStr("ListenSend"), obs_data_get_bool(d, "listen_send"), 0);
	send->setToolTip(QTStr("ListenSend.Tip"));

	/* Only what the choices above use is shown. */
	auto refresh = [&]() {
		stack->setVisible(several->isChecked());
		crossfade->setVisible(single->isChecked());
		duration->setVisible(single->isChecked() && crossfade->isChecked());
		doubleRow->setVisible(select->isChecked());
		stripSize.first->setVisible(filmstrip->isChecked());
		stripFull->setVisible(filmstrip->isChecked());
		stripNames->setVisible(filmstrip->isChecked());
		padSize.first->setVisible(grid->isChecked());
		send->setVisible(monitoring->isChecked());
		for (QWidget *w : std::initializer_list<QWidget *>{withObs, obsOutput, line, withOutputs})
			w->setVisible(monitoring->isChecked());
		for (auto &o : outputs)
			o.second->setVisible(monitoring->isChecked());
	};
	for (QAbstractButton *b :
	     std::initializer_list<QAbstractButton *>{several, crossfade, select, monitoring, filmstrip, grid})
		QObject::connect(b, &QAbstractButton::toggled, &dialog, refresh);
	refresh();

	/* For the plugin, not only for the new boards. */
	column->addWidget(heading(QTStr("Settings.Warnings"), &dialog));
	OBSDataAutoRelease all = load();
	QCheckBox *keyFrames =
		check(QTStr("Settings.WarnKeyFrames"), !obs_data_get_bool(all, "no_key_frames_warning"), 0);
	QLabel *guide = new QLabel(link("#", "%1").arg(QTStr("EncodingGuide").toHtmlEscaped()), &dialog);
	QObject::connect(guide, &QLabel::linkActivated, &dialog, []() { openEncodingGuide(); });
	indented(guide, 1);

	column->addWidget(heading(QTStr("Settings.VolumeUnit"), &dialog));
	QButtonGroup *units = new QButtonGroup(&dialog);
	QRadioButton *inDb = choice(QTStr("Settings.Decibels"), units, decibels());
	choice(QTStr("Settings.Percent"), units, !decibels());

	column->addWidget(heading(MainStr("About"), &dialog));
	QLabel *about = new QLabel(&dialog);
	about->setText(
		QString("Mediaboard<br>%1<br><br>%2<br>%3<br>%4")
			.arg(QTStr("About.Version").arg(PLUGIN_VERSION, __DATE__),
			     QTStr("About.Author").arg(link("https://github.com/Anocheka/obs-mediaboard", "Anocheka")),
			     QTStr("About.Fork")
				     .arg(link("https://github.com/cg2121/obs-soundboard", "obs-soundboard"), "cg2121"),
			     QTStr("About.License")
				     .arg(link("https://www.gnu.org/licenses/old-licenses/gpl-2.0.html", "GPL-2.0"))));
	about->setOpenExternalLinks(true);
	column->addWidget(about);
	column->addStretch();

	QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);
	if (dialog.exec() != QDialog::Accepted)
		return;

	obs_data_set_bool(d, "allow_overlap", several->isChecked());
	obs_data_set_bool(d, "stack_by_list", stack->isChecked());
	obs_data_set_bool(d, "auto_crossfade", crossfade->isChecked());
	obs_data_set_int(d, "crossfade_ms", duration->value());
	obs_data_set_int(d, "scene_switch", sceneSwitch->currentIndex());
	obs_data_set_bool(d, "click_select_mode", select->isChecked());
	obs_data_set_bool(d, "double_click_toggle", doubleClick->currentIndex() != 2);
	obs_data_set_bool(d, "double_click_pause", doubleClick->currentIndex() == 1);
	obs_data_set_bool(d, "grid_mode", grid->isChecked());
	obs_data_set_bool(d, "filmstrip", filmstrip->isChecked());
	obs_data_set_bool(d, "strip_full", stripFull->isChecked());
	obs_data_set_bool(d, "strip_names", stripNames->isChecked());
	obs_data_set_bool(d, "last_tab_front", tabOrder->currentIndex() == 1);
	obs_data_set_int(d, "strip_height", stripSize.second->value());
	obs_data_set_int(d, "pad_width", padSize.second->value());
	obs_data_set_int(d, "fade_in_ms", fadeIn->value());
	obs_data_set_int(d, "fade_out_ms", fadeOut->value());
	obs_data_set_bool(d, "link_fades", linkFades->isChecked());
	obs_data_set_bool(d, "listen_send", !monitoring->isChecked() || send->isChecked());
	obs_data_set_bool(d, "hide_covers", covers->isChecked());
	obs_data_set_bool(d, "hide_extensions", extensions->isChecked());
	obs_data_set_bool(d, "monitoring", monitoring->isChecked());
	OBSDataArrayAutoRelease devices = obs_data_array_create();
	for (auto &o : outputs) {
		if (!o.second->isChecked())
			continue;
		OBSDataAutoRelease device = obs_data_create();
		obs_data_set_string(device, "id", o.first.id.toUtf8().constData());
		obs_data_set_string(device, "name", o.first.name.toUtf8().constData());
		obs_data_array_push_back(devices, device);
	}
	obs_data_set_array(d, "monitor_devices", devices);
	obs_data_set_bool(d, "monitor_obs", !obs_data_array_count(devices));
	OBSDataAutoRelease settings = load();
	obs_data_set_obj(settings, "defaults", d);
	obs_data_set_bool(settings, "no_key_frames_warning", !keyFrames->isChecked());
	obs_data_set_bool(settings, "volume_in_percent", !inDb->isChecked());
	save(settings);
	unit = -1;
}
} // namespace PluginSettings
