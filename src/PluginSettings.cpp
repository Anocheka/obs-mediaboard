#include "PluginSettings.hpp"

#include "audio/DeviceOutput.hpp"

#include "plugin-support.h"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <util/platform.h>
#include <util/util.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QButtonGroup>
#include <QFrame>
#include <QHBoxLayout>
#include <QRadioButton>
#include <QLabel>
#include <QSpinBox>
#include <QVBoxLayout>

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
	obs_data_set_default_bool(d, "monitor_obs", true);
	return d;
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
	bool gridMode = obs_data_get_bool(d, "grid_mode");
	choice(MainStr("List"), views, !gridMode);
	QRadioButton *grid = choice(MainStr("Grid"), views, gridMode);
	QCheckBox *covers = check(QTStr("HideCovers"), obs_data_get_bool(d, "hide_covers"), 0);
	covers->setToolTip(QTStr("HideCovers.Tip"));

	column->addStretch();
	column = new QVBoxLayout();
	column->setSpacing(6);
	columns->addLayout(column);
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

	/* Only what the choices above use is shown. */
	auto refresh = [&]() {
		stack->setVisible(several->isChecked());
		crossfade->setVisible(single->isChecked());
		duration->setVisible(single->isChecked() && crossfade->isChecked());
		doubleRow->setVisible(select->isChecked());
		for (QWidget *w : std::initializer_list<QWidget *>{withObs, obsOutput, line, withOutputs})
			w->setVisible(monitoring->isChecked());
		for (auto &o : outputs)
			o.second->setVisible(monitoring->isChecked());
	};
	for (QAbstractButton *b : std::initializer_list<QAbstractButton *>{several, crossfade, select, monitoring})
		QObject::connect(b, &QAbstractButton::toggled, &dialog, refresh);
	refresh();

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
	obs_data_set_bool(d, "click_select_mode", select->isChecked());
	obs_data_set_bool(d, "double_click_toggle", doubleClick->currentIndex() != 2);
	obs_data_set_bool(d, "double_click_pause", doubleClick->currentIndex() == 1);
	obs_data_set_bool(d, "grid_mode", grid->isChecked());
	obs_data_set_bool(d, "hide_covers", covers->isChecked());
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
	save(settings);
}
} // namespace PluginSettings
