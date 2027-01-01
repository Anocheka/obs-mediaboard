#pragma once

#include <obs.h>

#include <functional>
#include <vector>

/* The source of a mediaboard in the Audio Mixer: everything the board plays,
 * added up. Its fader, filters, monitoring and tracks are those of the board;
 * each media has a source of its own in the scene it shows. */
namespace BoardOutput {
extern const char *const Id;

void registerSource();
void setScene(obs_source_t *output, obs_scene_t *scene);
/* The sources to add up; call it before one of them is destroyed. */
void setMedia(obs_source_t *output, const std::vector<obs_source_t *> &media);
/* While the user has this scene on air, its sound is already in the mix. */
void setBypass(obs_source_t *output, bool bypass);
/* What the window "missing files" of OBS lists for a source. */
extern std::function<obs_missing_files_t *(obs_source_t *)> missingFiles;
/* Monitoring of a source: OBS 33 has new functions, and writes a line in its log
 * at each call of the old ones. */
bool monitored(obs_source_t *source);
bool monitorOnly(obs_source_t *source); /* before OBS 33 */
void setMonitored(obs_source_t *source, bool on);
} // namespace BoardOutput
