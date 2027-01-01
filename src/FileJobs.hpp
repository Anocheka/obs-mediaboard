#pragma once

#include <QObject>

#include <functional>

/* What may be slow on a large folder or a network disk is done here, one after
 * the other, out of the interface. */
namespace FileJobs {
/* done: then, in the interface, unless the context is gone. */
void post(QObject *context, std::function<void()> work, std::function<void()> done);
/* For a long work: OBS closes. */
bool stopping();
void shutdown();
} // namespace FileJobs
