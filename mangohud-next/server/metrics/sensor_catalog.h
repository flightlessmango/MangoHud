#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hardware_sensors {

enum class SampleStatus { valid, missing, denied, invalid, fault, warming_up, unsupported, sentinel, unverified, read_error };
enum class SensorKind { measurement, limit, critical, indicator, control, unknown };

struct Sample {
    SampleStatus status;
    double value = 0;
    bool alarm = false;
    int error = 0;
    std::string raw;
    std::optional<double> minimum;
    std::optional<double> maximum;
    std::optional<double> average;
    uint64_t sample_count = 0;
};

struct Sensor {
    std::string id;
    std::string label;
    std::string unit;
    std::function<Sample()> read;
    SensorKind kind = SensorKind::measurement;
    std::string source;
    double scale = 1.0;
};

std::vector<Sensor> discover(const std::filesystem::path& sys = "/sys",
                             const std::filesystem::path& proc = "/proc",
                             bool use_nvml = true);
struct Selection {
    std::string_view id;
    std::string_view label;
    std::string_view unit;
    std::string_view group;
    unsigned precision = 2;
    unsigned sample_ms = 500;
    unsigned display_ms = 500;
    bool extrema = false;
    std::optional<bool> show_cur;
    std::optional<bool> show_min;
    std::optional<bool> show_max;
    std::optional<bool> show_avg;
    unsigned avg_window_ms = 0;
    std::optional<unsigned> color;
    bool graph = false;
    int order = 0;
};
Selection parse_selection(std::string_view text);
const char* status_text(SampleStatus status);
const char* status_code(SampleStatus status);
const char* kind_text(SensorKind kind);
std::string_view sensor_group(std::string_view id);
struct StatsState {
    bool paused = false;
    double active_duration_s = 0.0;
    uint64_t total_samples = 0;
    size_t active_sensors = 0;
};

void update(const std::vector<std::string>& selections,
            bool diagnostics = false,
            unsigned default_avg_window_ms = 0,
            bool allow_unverified = false,
            bool stats_include_unverified = false);
void reset_stats();
void set_paused(bool paused);
bool is_paused();
StatsState stats_state();
std::vector<std::pair<Sensor, Sample>> snapshot_samples();
uint64_t publish_revision();
std::vector<double> history(std::string_view id);
std::optional<std::pair<Sensor, Sample>> get(std::string_view id);

}
