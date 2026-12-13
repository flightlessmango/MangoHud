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
#include "../../ipc/ipc.h"
#include "../../render/colors.h"
#include <deque>
#include <chrono>

using MetricValue = std::variant<int, uint64_t, float, std::vector<float>, std::string>;
struct Metric {
    std::optional<MetricValue> val;
    std::string unit;
};
using MetricTable = std::unordered_map<std::string,
                   std::unordered_map<std::string, Metric>>;
struct MetricSample {
    std::chrono::steady_clock::time_point timestamp;
    double value;
};

using MetricHistory = std::deque<MetricSample>;

using MetricHistoryTable = std::unordered_map<
    std::string,
    std::unordered_map<std::string, MetricHistory>>;

class Metrics {
public:
    std::shared_ptr<Config> cfg;
    Metrics(IPCServer& ipc, std::shared_ptr<Config> cfg_, CPU& cpu_);
    void update();
    Metric get(const char* a, const char* b, const pid_t pid);
    MetricHistory get_history(const char* a, const char* b, const pid_t pid);
    void update_table();
    void update_client();
    void add_client_pid(pid_t pid);
    std::string system_json_snapshot();
    std::string clients_json_snapshot();
    std::vector<std::shared_ptr<GPU>> available_gpus() const { return gpus.available(); }

    ~Metrics() {
        stop.store(true);
        if (thread.joinable())
            thread.join();

        if (client_thread.joinable())
            client_thread.join();
    }

private:
    IPCServer& ipc;
    GPUS gpus;
    CPU& cpu;
    std::mutex m;
    std::thread thread;
    std::thread client_thread;
    std::atomic<bool> stop {false};
    ColorCache color;
    Exec exec;
    MetricTable metrics;
    MetricTable client_metrics;
    MetricHistoryTable metrics_history;
    MetricHistoryTable client_metrics_history;
    std::unordered_map<pid_t, MetricHistoryTable> client_gpu_metrics_history;
    std::unordered_map<pid_t, MetricTable> client_gpu_metrics;
    std::chrono::steady_clock::time_point last_client_history_sample{};

    void populate_tables(const std::vector<std::shared_ptr<Client>>& clients);
    void assign_values(hudTable* t, pid_t pid, hudTable* render_table);
    void format_into(std::string& dst, const char* fmt, ...) const;
    std::string engine_name(const std::string& engine) ;
};
