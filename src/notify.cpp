#include <algorithm>
#include <chrono>
#include <vector>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/inotify.h>
#include <spdlog/spdlog.h>
#include "config.h"
#include "notify.h"

#define EVENT_SIZE  ( sizeof (struct inotify_event) )
#define EVENT_BUF_LEN     ( 1024 * ( EVENT_SIZE + 16 ) )

static std::mutex notifiers_mtx;
static std::vector<notify_thread*> active_notifiers;

static void fileChanged(notify_thread *nt) {
    int length, i = 0;
    char buffer[EVENT_BUF_LEN];
    overlay_params local_params = *nt->params;

    while (!nt->quit.load()) {
        length = read( nt->fd, buffer, EVENT_BUF_LEN );
        while (i < length) {
            struct inotify_event *event =
                (struct inotify_event *) &buffer[i];
            i += EVENT_SIZE + event->len;
            if (event->mask & IN_MODIFY || event->mask & IN_DELETE_SELF) {
                // In the case of IN_DELETE_SELF, some editors may do a save-to-temp-file/delete-original/move-temp-file
                // so sleep a little to let file to be replaced
                {
                    std::unique_lock<std::mutex> lk(nt->stop_mutex);
                    if (nt->stop_cv.wait_for(lk, std::chrono::milliseconds(100), [nt]{ return nt->quit.load(); }))
                        return;
                }
                parse_overlay_config(&local_params, getenv("MANGOHUD_CONFIG"), false);
                if (nt->quit.load())
                    return;
                if ((event->mask & IN_DELETE_SELF) || (nt->params->config_file_path != local_params.config_file_path)) {
                    SPDLOG_DEBUG("Watching config file: {}", local_params.config_file_path.c_str());
                    inotify_rm_watch(nt->fd, nt->wd);
                    nt->wd = inotify_add_watch(nt->fd, local_params.config_file_path.c_str(), IN_MODIFY | IN_DELETE_SELF);
                }
                std::lock_guard<std::mutex> lk(nt->mutex);
                *nt->params = local_params;
            }
        }
        i = 0;
        std::unique_lock<std::mutex> lk(nt->stop_mutex);
        nt->stop_cv.wait_for(lk, std::chrono::milliseconds(100), [nt]{ return nt->quit.load(); });
    }
}

static void stop_notifier_locked(notify_thread& nt)
{
    {
        std::lock_guard<std::mutex> lk(nt.stop_mutex);
        nt.quit.store(true);
    }
    nt.stop_cv.notify_all();
    if (nt.thread.joinable())
        nt.thread.join();

    if (nt.fd >= 0) {
        inotify_rm_watch(nt.fd, nt.wd);
        close(nt.fd);
        nt.fd = -1;
        nt.wd = -1;
    }

    auto it = std::find(active_notifiers.begin(), active_notifiers.end(), &nt);
    if (it != active_notifiers.end())
        active_notifiers.erase(it);
}

bool start_notifier(notify_thread& nt)
{
    if (is_shutting_down())
        return false;

    register_teardown_guard();

    std::lock_guard<std::mutex> lk(notifiers_mtx);
    if (is_shutting_down())
        return false;

    stop_notifier_locked(nt);

    nt.quit.store(false);
    nt.fd = inotify_init1(IN_NONBLOCK);
    if (nt.fd < 0) {
        SPDLOG_ERROR("inotify_init1 failed: {}", strerror(errno));
        return false;
    }

    nt.wd = inotify_add_watch(nt.fd, nt.params->config_file_path.c_str(), IN_MODIFY | IN_DELETE_SELF);
    if (nt.wd < 0) {
        close(nt.fd);
        nt.fd = -1;
        return false;
    }

    nt.thread = std::thread(fileChanged, &nt);
    active_notifiers.push_back(&nt);
    return true;
}

void stop_notifier(notify_thread& nt)
{
    std::lock_guard<std::mutex> lk(notifiers_mtx);
    stop_notifier_locked(nt);
}

void stop_all_notifiers()
{
    std::lock_guard<std::mutex> lk(notifiers_mtx);
    for (notify_thread* nt : active_notifiers) {
        {
            std::lock_guard<std::mutex> stop_lk(nt->stop_mutex);
            nt->quit.store(true);
        }
        nt->stop_cv.notify_all();
    }
    while (!active_notifiers.empty()) {
        stop_notifier_locked(*active_notifiers.back());
    }
}

notify_thread::~notify_thread()
{
    stop_notifier(*this);
}
