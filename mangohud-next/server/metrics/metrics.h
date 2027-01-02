#pragma once
#include <string>
#include <unordered_map>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <atomic>
#include <string_view>
#include "../config.h"
#include "gpu/gpus.hpp"
#include "cpu/cpu.hpp"
#include "exec.h"
#include "../../ipc/ipc.h"
#include "../../render/colors.h"

using MetricValue = std::variant<int, uint64_t, float, std::vector<float>, std::string>;
struct Metric {
    std::optional<MetricValue> val;
    std::string unit;
};
using MetricTable = std::unordered_map<std::string,
                   std::unordered_map<std::string, Metric>>;
struct MetricDefinition {
    std::string_view type;
    std::string unit;
};
using MetricSchema = std::unordered_map<std::string,
                    std::unordered_map<std::string, MetricDefinition>>;
struct MetricCatalog {
    MetricSchema system;
    MetricSchema client;
};

class Metrics {
public:
    std::shared_ptr<Config> cfg;
    Metrics(IPCServer& ipc, std::shared_ptr<Config> cfg_, CPU& cpu_);
    void update();
    Metric get(const MetricRef& ref, const Client& client);
    void update_table();
    void update_client();
    void add_client_pid(pid_t pid);
    static const MetricCatalog& metric_catalog();
    static bool is_known_metric(const MetricRef& ref);
    static const std::string& metrics_json_catalog();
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
    std::shared_mutex m;
    std::thread thread;
    std::thread client_thread;
    std::atomic<bool> stop {false};
    ColorCache color;
    Exec exec;
    MetricTable metrics;
    MetricTable client_metrics;
    std::unordered_map<pid_t, MetricTable> client_gpu_metrics;

    void populate_tables(const std::vector<std::shared_ptr<Client>>& clients);
    void assign_values(hudTable* t, const Client& client, hudTable* render_table);
    void format_into(std::string& dst, const char* fmt, ...) const;
    static void populate_client_metrics(MetricTable::mapped_type& metrics, Client& client);
    static std::string engine_name(const std::string& engine);
};
