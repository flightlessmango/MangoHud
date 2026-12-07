#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <mutex>
#include <unordered_map>

struct gpu_metrics_process_t {
    int     load;
    float   vram_used;
    float   gtt_used;
};

enum GpuOptionalReading : unsigned {
    GPU_MEMORY_TEMP   = 1u << 0,
    GPU_JUNCTION_TEMP = 1u << 1,
    GPU_FAN_SPEED     = 1u << 2,
    GPU_LOAD          = 1u << 3,
    GPU_VRAM_USED     = 1u << 4,
    GPU_GTT_USED      = 1u << 5,
    GPU_VRAM_TOTAL    = 1u << 6,
    GPU_VRAM_CLOCK    = 1u << 7,
    GPU_TEMP          = 1u << 8,
    GPU_CORE_CLOCK    = 1u << 9,
    GPU_VOLTAGE       = 1u << 10,
    GPU_POWER         = 1u << 11,
    GPU_POWER_LIMIT   = 1u << 12,
    GPU_OPTIONAL_ALL  = GPU_MEMORY_TEMP | GPU_JUNCTION_TEMP | GPU_FAN_SPEED,
    GPU_ALL_METRICS   = GPU_OPTIONAL_ALL | GPU_LOAD | GPU_VRAM_USED | GPU_GTT_USED |
                        GPU_VRAM_TOTAL | GPU_VRAM_CLOCK | GPU_TEMP | GPU_CORE_CLOCK |
                        GPU_VOLTAGE | GPU_POWER | GPU_POWER_LIMIT,
};

struct gpu_metrics_system_t {
    int     load;

    float   vram_used;
    float   gtt_used;
    float   memory_total;
    int     memory_clock;
    int     memory_temp;

    int     temperature;
    int     junction_temperature;

    int     core_clock;
    int     voltage;

    float   power_usage;
    float   power_limit;

    bool    is_apu;
    float   apu_cpu_power;
    int     apu_cpu_temp;

    bool    is_power_throttled;
    bool    is_current_throttled;
    bool    is_temp_throttled;
    bool    is_other_throttled;

    int     fan_speed;
    bool    fan_rpm;
    unsigned optional_readings;
};

constexpr std::chrono::milliseconds gpu_metrics_update_period{500};
constexpr std::chrono::milliseconds gpu_metrics_polling_period{25};
constexpr size_t gpu_metrics_sample_count = gpu_metrics_update_period / gpu_metrics_polling_period;

using SystemMetricsBuffer = std::array<gpu_metrics_system_t, gpu_metrics_sample_count>;
using ProcessMetricsBuffer = std::array<gpu_metrics_process_t, gpu_metrics_sample_count>;

#define AVERAGE(FIELD, T)                                               \
    do {                                                                \
        T value_sum = {};                                               \
        for (size_t s = 0; s < samples; s++)                            \
            value_sum += metrics_buffer[s].FIELD;                       \
        metrics.FIELD = value_sum / static_cast<T>(samples);            \
    } while(0)

#define MAX(FIELD)                                                       \
    do {                                                                \
        auto value = metrics_buffer[0].FIELD;                           \
        for (size_t s = 1; s < samples; s++)                            \
            value = value > metrics_buffer[s].FIELD ? value : metrics_buffer[s].FIELD; \
        metrics.FIELD = value;                                          \
    } while(0)

inline gpu_metrics_system_t average_system_metrics(const SystemMetricsBuffer& metrics_buffer, size_t samples) {
    gpu_metrics_system_t metrics = {};

    auto aggregate_int = [&](unsigned bit, int gpu_metrics_system_t::*field, bool peak) {
        long long value = 0;
        size_t count = 0;
        for (size_t s = 0; s < samples; ++s) {
            if (!(metrics_buffer[s].optional_readings & bit))
                continue;
            const auto v = metrics_buffer[s].*field;
            value = peak ? (count ? std::max(value, static_cast<long long>(v)) : v)
                         : value + v;
            ++count;
        }
        if (count) {
            metrics.optional_readings |= bit;
            metrics.*field = static_cast<int>(peak ? value : value / static_cast<long long>(count));
        }
    };
    auto aggregate_float = [&](unsigned bit, float gpu_metrics_system_t::*field, bool peak) {
        double value = 0.0;
        size_t count = 0;
        for (size_t s = 0; s < samples; ++s) {
            if (!(metrics_buffer[s].optional_readings & bit))
                continue;
            const auto v = metrics_buffer[s].*field;
            value = peak ? (count ? std::max(value, static_cast<double>(v)) : v)
                         : value + v;
            ++count;
        }
        if (count) {
            metrics.optional_readings |= bit;
            metrics.*field = static_cast<float>(peak ? value : value / static_cast<double>(count));
        }
    };

    aggregate_int(GPU_LOAD, &gpu_metrics_system_t::load, false);
    aggregate_float(GPU_VRAM_USED, &gpu_metrics_system_t::vram_used, true);
    aggregate_float(GPU_GTT_USED, &gpu_metrics_system_t::gtt_used, true);
    aggregate_float(GPU_VRAM_TOTAL, &gpu_metrics_system_t::memory_total, false);
    aggregate_int(GPU_VRAM_CLOCK, &gpu_metrics_system_t::memory_clock, false);
    aggregate_int(GPU_TEMP, &gpu_metrics_system_t::temperature, false);
    aggregate_int(GPU_CORE_CLOCK, &gpu_metrics_system_t::core_clock, false);
    aggregate_int(GPU_VOLTAGE, &gpu_metrics_system_t::voltage, false);
    aggregate_float(GPU_POWER, &gpu_metrics_system_t::power_usage, false);
    aggregate_float(GPU_POWER_LIMIT, &gpu_metrics_system_t::power_limit, false);

    MAX(is_apu);
    AVERAGE(apu_cpu_power, float);
    AVERAGE(apu_cpu_temp, int);
    MAX(is_power_throttled);
    MAX(is_current_throttled);
    MAX(is_temp_throttled);
    MAX(is_other_throttled);

    aggregate_int(GPU_MEMORY_TEMP, &gpu_metrics_system_t::memory_temp, false);
    aggregate_int(GPU_JUNCTION_TEMP, &gpu_metrics_system_t::junction_temperature, false);
    aggregate_int(GPU_FAN_SPEED, &gpu_metrics_system_t::fan_speed, true);
    MAX(fan_rpm);

    return metrics;
}

inline gpu_metrics_process_t average_process_metrics(const ProcessMetricsBuffer& metrics_buffer, size_t samples) {
    gpu_metrics_process_t metrics = {};

    AVERAGE(load, int);
    MAX(vram_used);
    MAX(gtt_used);

    return metrics;
}

struct gpu_t {
    bool is_active;

    gpu_metrics_process_t process_metrics;
    gpu_metrics_system_t system_metrics;
};

struct memory_t {
    float used      = 0;
    float total     = 0;
    float swap_used = 0;

    float process_resident  = 0;
    float process_shared    = 0;
    float process_virtual   = 0;
};

struct io_stats_t {
    float read_mb_per_sec = 0.f;
    float write_mb_per_sec = 0.f;
};

typedef struct core_info_t {
   int load       = 0;
   int frequency  = 0;
   int temp       = 0;
   float power    = 0.f;
   float uncore_power = 0.f;
   bool has_load = false;
   bool has_frequency = false;
   bool has_temp = false;
   bool has_power = false;
   bool has_uncore_power = false;
} cpu_info_t;

struct mangohud_message {
    uint8_t num_of_gpus;
    gpu_t gpus[8];

    memory_t memory;
    io_stats_t io_stats;

    cpu_info_t cpu;
    uint16_t num_of_cores;
    core_info_t cores[1024];
};

struct process_metrics {
    gpu_metrics_process_t gpus[8];
    struct {
        float resident = 0;
        float shared = 0;
        float virt = 0;
    } memory;
    io_stats_t io_stats;
};

struct metrics {
    cpu_info_t cpu;
    uint16_t num_of_cores;
    core_info_t cores[1024];

    uint8_t num_of_gpus;
    gpu_metrics_system_t gpus[8];

    struct {
        float used = 0;
        float total = 0;
        float swap_used = 0;
    } memory;

    std::unordered_map<pid_t, process_metrics> pids;
};

extern std::mutex current_metrics_lock;
extern metrics current_metrics;
extern std::atomic<bool> should_exit;
