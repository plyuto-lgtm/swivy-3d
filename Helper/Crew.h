// Work inside work: parts side by side, and the faces of a part side by side as soon as a core has nothing else to do.
// `dispatch_apply` runs the inner work on one core only.
#pragma once
#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <list>
#include <mutex>
#include <pthread.h>
#include <thread>

class Crew {
 public:
  /// Calls f(i) for every i below n. The caller helps, and returns when everything is done. The first error is thrown here.
  static void run(size_t n, const std::function<void(size_t)> &f) {
    if (n < 2 || getenv("MESHC_SERIAL")) { for (size_t i = 0; i < n; i++) f(i); return; }
    static Crew &crew = *new Crew;  // lives as long as the process
    Job job{n, f};
    std::unique_lock hold(crew.lock);
    const auto place = crew.jobs.insert(crew.jobs.end(), &job);
    crew.wake.notify_all();
    hold.unlock();
    job.work();
    hold.lock();
    crew.jobs.erase(place);
    crew.finished.wait(hold, [&] { return job.helpers == 0; });
    hold.unlock();
    if (job.error) std::rethrow_exception(job.error);
  }

 private:
  struct Job {
    size_t n;
    const std::function<void(size_t)> &f;
    std::atomic<size_t> next{0};
    int helpers = 0;
    std::once_flag failed;
    std::exception_ptr error;
    void work() {
      for (size_t i; (i = next++) < n;) try { f(i); } catch (...) { std::call_once(failed, [&] { error = std::current_exception(); }); }
    }
  };
  std::mutex lock;
  std::condition_variable wake, finished;
  std::list<Job *> jobs;  // the oldest first: new parts are more important than the inside of a part

  Crew() {
    const unsigned count = std::max(2u, std::thread::hardware_concurrency()) - 1;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8 << 20);
    pthread_attr_set_qos_class_np(&a, QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    for (unsigned i = 0; i < count; i++) { pthread_t t; pthread_create(&t, &a, [](void *c) -> void * { static_cast<Crew *>(c)->help(); return nullptr; }, this); }
    pthread_attr_destroy(&a);
  }
  void help() {
    std::unique_lock hold(lock);
    for (;;) {
      Job *job = nullptr;
      for (Job *j : jobs) if (j->next < j->n) { job = j; break; }
      if (!job) { wake.wait(hold); continue; }
      job->helpers++;
      hold.unlock();
      job->work();
      hold.lock();
      if (--job->helpers == 0) finished.notify_all();
    }
  }
};
