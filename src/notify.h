#pragma once
#ifndef MANGOHUD_NOTIFY_H
#define MANGOHUD_NOTIFY_H

#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include "overlay_params.h"

struct notify_thread
{
    ~notify_thread();

    int fd = -1, wd = -1;
    overlay_params *params = nullptr;
    std::atomic_bool quit = false;
    std::mutex mutex;
    std::mutex stop_mutex;
    std::condition_variable stop_cv;
    std::thread thread;
};

bool start_notifier(notify_thread& nt);
void stop_notifier(notify_thread& nt);
void stop_all_notifiers();

#endif //MANGOHUD_NOTIFY_H
