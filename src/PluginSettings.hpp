#pragma once

#include <obs.hpp>

class QWidget;

/* Settings of the plugin itself, for every scene collection. */
namespace PluginSettings {
/* Same keys as in the saved data of a Mediaboard, plus "monitoring". */
OBSDataAutoRelease defaults();

OBSDataAutoRelease load();
void save(obs_data_t *settings);

void showDialog(QWidget *parent);
} // namespace PluginSettings
