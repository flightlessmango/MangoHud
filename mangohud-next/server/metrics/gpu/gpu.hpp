#pragma once

#include <vector>
#include <string>
#include <atomic>
#include <iostream>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <map>
#include <regex>
#include <fstream>
#include <filesystem>
#include <set>

#include <pthread.h>
#include <spdlog/spdlog.h>

#include "gpu_metrics.hpp"

using namespace std::chrono_literals;
namespace fs = std::filesystem;

#ifdef MANGOHUD_LEGACY
// MangoHud legacy also has class named GPU, and linker resolves legacy's GPU destructor call
// to next's GPU destructor which leads to SEGFAULT
#define GPU NextGPU
#endif

class GPU {
public:
    const std::string drm_node;
    const std::string pci_dev;
    const uint16_t vendor_id;
    const uint16_t device_id;
    const int render_minor;
    std::string name;
    std::mutex system_metrics_mutex, process_metrics_mutex;

    // whether gpu is main one
    std::atomic<bool> is_active = false;
    std::atomic<bool> stop_thread = false;

    GPU(const std::string& drm_node, const std::string& pci_dev,
        uint16_t vendor_id, uint16_t device_id, const std::string& thread_name);

    virtual ~GPU() = default;

    void add_pid(pid_t pid);
    void print_metrics();
    void start_thread_worker();
    void request_polling();
    void stop_polling();
    void stop_polling_if_idle(std::chrono::steady_clock::time_point now,
                              std::chrono::nanoseconds idle_timeout);
    bool polling_active() const;
    // The per-process VRAM list is costly to query on some drivers, so it is
    // only collected while something reads PROCESS_VRAM_USED.
    void request_process_vram();

    virtual gpu_metrics_system_t get_system_metrics();
    virtual std::map<pid_t, gpu_metrics_process_t> get_process_metrics();
    virtual gpu_metrics_process_t get_process_metrics(const size_t pid);

protected:
    gpu_metrics_system_t system_metrics = {};
    std::map<pid_t, gpu_metrics_process_t> process_metrics;

    std::thread worker_thread;
    const std::string worker_thread_name;
    mutable std::mutex worker_mutex;
    std::mutex stop_mutex;
    std::condition_variable stop_cv;
    std::chrono::time_point<std::chrono::steady_clock> last_poll_request;
    std::atomic<std::chrono::steady_clock::time_point> last_process_vram_request = {};

    std::chrono::time_point<std::chrono::steady_clock> previous_time;
    std::chrono::nanoseconds delta_time_ns;

    virtual void pre_poll_overrides() {}
    bool process_vram_requested() const;
    void poll();
    void check_pids_existence();

    // System-related functions
    virtual int     get_load()                  { return -1; }

    virtual float   get_vram_used()             { return 0.f; }
    virtual float   get_gtt_used()              { return 0.f; }
    virtual float   get_memory_total()          { return 0.f; }
    virtual int     get_memory_clock()          { return 0; }
    virtual int     get_memory_temp()           { return 0; }

    virtual int     get_temperature()           { return 0; }
    virtual int     get_junction_temperature()  { return 0; }

    virtual int     get_core_clock()            { return 0; }
    virtual int     get_voltage()               { return 0; }

    virtual float   get_power_usage()           { return 0.f; }
    virtual float   get_power_limit()           { return 0.f; }

    virtual bool    get_is_apu()                { return false; }
    virtual float   get_apu_cpu_power()         { return 0.f;   }
    virtual int     get_apu_cpu_temp()          { return 0;     }

    virtual bool    get_is_power_throttled()    { return false; }
    virtual bool    get_is_current_throttled()  { return false; }
    virtual bool    get_is_temp_throttled()     { return false; }
    virtual bool    get_is_other_throttled()    { return false; }

    virtual int     get_fan_speed()             { return 0; }
    virtual bool    get_fan_rpm()               { return true; }

    // Process-related functions
    virtual int     get_process_load(pid_t pid)         { return 0; }
    virtual float   get_process_vram_used(pid_t pid)    { return 0.f; }
    virtual float   get_process_gtt_used(pid_t pid)     { return 0.f; }
};
