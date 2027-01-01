#include "FileJobs.hpp"

#include <util/threading.h>

#include <QCoreApplication>
#include <QPointer>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace {
struct Job {
	QPointer<QObject> context;
	std::function<void()> work, done;
};
std::thread thread;
std::mutex mutex;
std::condition_variable wake;
std::deque<Job> jobs;
std::atomic<bool> ending{false};

void run()
{
	os_set_thread_name("mediaboard files");
	while (true) {
		Job job;
		{
			std::unique_lock<std::mutex> lock(mutex);
			wake.wait(lock, []() { return ending || !jobs.empty(); });
			if (ending)
				return;
			job = std::move(jobs.front());
			jobs.pop_front();
		}
		job.work();
		if (ending || !job.done)
			continue;
		/* The context is only looked at in its own thread. */
		QMetaObject::invokeMethod(
			qApp,
			[context = job.context, done = std::move(job.done)]() {
				if (context && !ending)
					done();
			},
			Qt::QueuedConnection);
	}
}
} // namespace

void FileJobs::post(QObject *context, std::function<void()> work, std::function<void()> done)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (ending)
			return;
		jobs.push_back({context, std::move(work), std::move(done)});
		if (!thread.joinable())
			thread = std::thread(run);
	}
	wake.notify_one();
}

bool FileJobs::stopping()
{
	return ending;
}

void FileJobs::shutdown()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		ending = true;
		jobs.clear();
	}
	wake.notify_all();
	if (thread.joinable())
		thread.join();
}
