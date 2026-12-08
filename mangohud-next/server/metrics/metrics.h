#pragma once
#include <string>
#include <unordered_map>
#include <mutex>
#include <thread>
#include <atomic>
#include <string_view>
#include "../config.h"
#include "gpu/gpus.hpp"
#include "cpu/cpu.hpp"
#include "exec.h"
#include "process_info.h"
#include "../../ipc/ipc.h"
#include "../../render/colors.h"

using MetricValue = std::variant<int, uint64_t, float, std::vector<float>, std::string>;
struct Metric {
    std::optional<MetricValue> val;
    std::string unit;
};
using MetricTable = std::unordered_map<std::string,
                   std::unordered_map<std::string, Metric>>;
class Metrics {
public:
    std::shared_ptr<Config> cfg;
    Metrics(IPCServer& ipc, std::shared_ptr<Config> cfg_);
    void update();
    Metric get(const char* a, const char* b, const pid_t pid);
    void update_table();
    void update_client();
    void add_client_pid(pid_t pid);
    std::string system_json_snapshot();
    std::string clients_json_snapshot();
    std::string stats_state_json_snapshot();
    void sync_pause_state();
    std::vector<std::shared_ptr<GPU>> available_gpus() const { return gpus.available(); }

    ~Metrics() {
        stop.store(true);
        if (thread.joinable())
            thread.join();

        if (client_thread.joinable())
            client_thread.join();
    }

private:
    struct ClientStatsSnap {
        pid_t pid = 0;
        std::string app_name;
        bool focused = false;
        bool paused = false;
        uint64_t frames = 0;
        double duration_s = 0.0;
        std::optional<double> fps_avg;
        std::optional<double> fps_min;
        std::optional<double> fps_max;
        std::optional<double> fps_1_low;
        std::optional<double> fps_01_low;
        bool frame_csv_active = false;
        std::string frame_csv_path;
        uint64_t csv_rows = 0;
    };

    struct HardwareStatsSnap {
        bool paused = false;
        double duration_s = 0.0;
        uint64_t total_samples = 0;
        size_t active_sensors = 0;
        bool csv_active = false;
        std::string csv_path;
        uint64_t csv_rows = 0;
    };

    IPCServer& ipc;
    GPUS gpus;
    CPU cpu;
    std::mutex m;
    std::thread thread;
    std::thread client_thread;
    std::atomic<bool> stop {false};
    ColorCache color;
    Exec exec;
    process_info::ProcessInfoProvider process_info;
    MetricTable metrics;
    MetricTable client_metrics;
    std::unordered_map<pid_t, MetricTable> client_gpu_metrics;
    HardwareStatsSnap hw_stats_snap;
    std::vector<ClientStatsSnap> client_stats_snaps;

    void populate_tables(const std::vector<std::shared_ptr<Client>>& clients);
    void assign_values(hudTable* t, pid_t pid, hudTable* render_table,
                       const std::unordered_map<std::string, std::string>& aliases);
    void format_into(std::string& dst, const char* fmt, ...) const;
    std::string engine_name(const std::string& engine) ;
};
