#include "metrics.h"
#include "sensor_catalog.h"
#include "frame_benchmark.h"
#include "statistics_csv.h"
#include <map>
#include <unordered_set>
#include <cmath>
#include "memory.hpp"
#include <variant>
#include <string_view>
#include <cctype>
#include <algorithm>
#include <sys/stat.h>
#include <spdlog/fmt/bundled/format.h>
#include <spdlog/fmt/bundled/args.h>
#include <spdlog/fmt/bundled/printf.h>
#include "../common/json.h"
#include "../common/table_structs.h"
#include "../common/helpers.hpp"
#include "string_utils.h"

static TextCell format_metrics(const FormatCell& cell, const std::vector<Metric>& values) {
    TextCell out;
    out.style = cell.style;
    fmt::dynamic_format_arg_store<fmt::printf_context> args;
    for (const auto& metric : values) {
        if (!metric.val)
            return out;
        if (const auto* value = std::get_if<int>(&*metric.val))
            args.push_back(*value);
        else if (const auto* value = std::get_if<uint64_t>(&*metric.val))
            args.push_back(*value);
        else if (const auto* value = std::get_if<float>(&*metric.val)) {
            if (!std::isfinite(*value))
                return out;
            args.push_back(*value);
        } else if (const auto* value = std::get_if<std::string>(&*metric.val))
            args.push_back(*value);
        else
            return out;
    }

    try {
        out.text = fmt::vsprintf(fmt::string_view(cell.format), args);
        out.unit = cell.unit;
    } catch (const fmt::format_error&) {
        out.text = "[format error]";
    }
    return out;
}

static void replace_all(std::string& text, std::string_view from, std::string_view to) {
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
}

static std::string left_pad(std::string text, std::size_t width) {
    if (text.size() >= width)
        return text;

    return std::string(width - text.size(), ' ') + text;
}

static std::size_t utf8_codepoint_end(std::string_view text, std::size_t start) {
    if (start >= text.size())
        return text.size();
    std::size_t i = start + 1;
    while (i < text.size() && (static_cast<unsigned char>(text[i]) & 0xC0u) == 0x80u)
        ++i;
    return i;
}

static void truncate_text(std::string& text, int max_chars) {
    if (max_chars <= 0 || text.empty())
        return;

    std::vector<std::size_t> ends;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t next = utf8_codepoint_end(text, i);
        ends.push_back(next);
        i = next;
    }
    if (ends.size() <= static_cast<std::size_t>(max_chars))
        return;

    if (max_chars <= 3) {
        text.resize(ends[static_cast<std::size_t>(max_chars - 1)]);
    } else {
        text.resize(ends[static_cast<std::size_t>(max_chars - 4)]);
        text += "...";
    }
}

static void wrap_text(std::string& text, int max_cols) {
    if (max_cols <= 0 || text.empty())
        return;

    std::string result;
    result.reserve(text.size() + 8);
    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        const std::size_t nl = text.find('\n', line_start);
        const std::size_t line_end = (nl == std::string::npos) ? text.size() : nl;
        std::string_view line(text.data() + line_start, line_end - line_start);

        std::size_t pos = 0;
        while (pos < line.size()) {
            std::size_t count = 0;
            std::size_t cur = pos;
            std::size_t last_space = std::string_view::npos;
            std::size_t last_delim_after = std::string_view::npos;
            while (cur < line.size() && count < static_cast<std::size_t>(max_cols)) {
                const std::size_t next = utf8_codepoint_end(line, cur);
                if (next - cur == 1) {
                    const char ch = line[cur];
                    if (ch == ' ' || ch == '\t')
                        last_space = cur;
                    else if ((ch == '-' || ch == '/' || ch == '_') && next < line.size())
                        last_delim_after = next;
                }
                cur = next;
                ++count;
            }
            if (cur >= line.size()) {
                result.append(line.substr(pos));
                break;
            }
            if (last_space != std::string_view::npos && last_space > pos) {
                result.append(line.substr(pos, last_space - pos));
                result.push_back('\n');
                pos = last_space + 1;
                while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t'))
                    ++pos;
            } else if (last_delim_after != std::string_view::npos && last_delim_after > pos) {
                result.append(line.substr(pos, last_delim_after - pos));
                result.push_back('\n');
                pos = last_delim_after;
            } else {
                result.append(line.substr(pos, cur - pos));
                result.push_back('\n');
                pos = cur;
            }
        }

        if (nl == std::string::npos)
            break;
        result.push_back('\n');
        line_start = nl + 1;
    }
    text = std::move(result);
}

static void apply_alias(std::string& text, const MetricRef* ref,
                        const std::unordered_map<std::string, std::string>& aliases) {
    if (aliases.empty())
        return;
    if (ref) {
        const std::string key = (ref->a == "GLOBAL") ? ref->b : (ref->a + "." + ref->b);
        if (const auto it = aliases.find(key); it != aliases.end()) {
            text = it->second;
            return;
        }
    }
    if (const auto it = aliases.find(text); it != aliases.end())
        text = it->second;
}

static bool parse_gpu_index(const char* key, size_t& index) {
    if (!key || std::strncmp(key, "GPU", 3) != 0)
        return false;

    const char* p = key + 3;
    if (!std::isdigit(static_cast<unsigned char>(*p)) || p[1] != '\0')
        return false;

    index = static_cast<size_t>(*p - '0');
    return true;
}

static std::string metrics_to_json(const MetricTable::mapped_type& metrics) {
    std::string out;

    out.push_back('{');
    bool first = true;
    for (const auto& [key, metric] : metrics) {
        if (!first)
            out.push_back(',');
        first = false;

        append_json_string(out, key);
        out += R"(:{"value":)";

        if (metric.val) {
            std::visit([&out](const auto& value) {
                append_json_value(out, value);
            }, *metric.val);
        } else {
            out += "null";
        }

        if (!metric.unit.empty()) {
            out += R"(,"unit":)";
            append_json_string(out, metric.unit);
        }

        out.push_back('}');
    }

    out.push_back('}');
    return out;
}

Metrics::Metrics(IPCServer& ipc, std::shared_ptr<Config> cfg_) : cfg(cfg_), ipc(ipc) {
    client_thread     = std::thread(&Metrics::update_client, this);
    pthread_setname_np(client_thread.native_handle(), "update_client");
    thread            = std::thread(&Metrics::update, this);
    pthread_setname_np(thread.native_handle(), "update_metrics");
}

void Metrics::add_client_pid(pid_t pid) {
    process_info.invalidate_pid(pid);
    for (const auto& gpu : gpus.available())
        gpu->add_pid(pid);
}

namespace {

struct HwCsvAccum {
    std::string label;
    std::string unit;
    std::string status = "UNAVAILABLE";
    uint64_t count = 0;
    double sum = 0.0;
    std::optional<double> min_val;
    std::optional<double> max_val;

    void observe(std::string_view st, std::optional<double> val) {
        status = std::string(st);
        if (val && std::isfinite(*val)) {
            min_val = min_val ? std::min(*min_val, *val) : *val;
            max_val = max_val ? std::max(*max_val, *val) : *val;
            sum += *val;
            ++count;
        }
    }
};

void write_hw_summary_csv(const std::string& summary_path,
                          double active_duration_s,
                          const std::map<std::string, HwCsvAccum>& rows) {
    if (summary_path.empty())
        return;
    FILE* out = std::fopen(summary_path.c_str(), "w");
    if (!out)
        return;
    std::fputs("metric_id,label,unit,status,sample_count,active_duration_s,min,max,avg\n", out);
    for (const auto& [id, acc] : rows) {
        StatisticsCsv::field(out, id);
        std::fputc(',', out);
        StatisticsCsv::field(out, acc.label.empty() ? id : acc.label);
        std::fputc(',', out);
        StatisticsCsv::field(out, acc.unit);
        std::fputc(',', out);
        StatisticsCsv::field(out, acc.status);
        std::fprintf(out, ",%llu,%.3f,",
                     static_cast<unsigned long long>(acc.count),
                     std::isfinite(active_duration_s) ? active_duration_s : 0.0);
        if (acc.min_val && std::isfinite(*acc.min_val))
            std::fputs(fmt::format("{}", *acc.min_val).c_str(), out);
        std::fputc(',', out);
        if (acc.max_val && std::isfinite(*acc.max_val))
            std::fputs(fmt::format("{}", *acc.max_val).c_str(), out);
        std::fputc(',', out);
        if (acc.count > 0 && std::isfinite(acc.sum / acc.count))
            std::fputs(fmt::format("{}", acc.sum / acc.count).c_str(), out);
        std::fputc('\n', out);
    }
    std::fflush(out);
    std::fclose(out);
}

void write_frame_summary_csv(const std::string& summary_path,
                             pid_t pid,
                             const std::string& app_name,
                             const FrameBenchmark::Result& res) {
    if (summary_path.empty())
        return;
    FILE* out = std::fopen(summary_path.c_str(), "w");
    if (!out)
        return;
    std::fputs("pid,app_name,frames,duration_s,fps_avg,fps_min,fps_max,fps_1_low,fps_01_low,ft_avg_ms,ft_min_ms,ft_max_ms\n", out);
    std::fprintf(out, "%d,", static_cast<int>(pid));
    StatisticsCsv::field(out, app_name.empty() ? "client" : app_name);
    const double dur_s = (res.total_ms > 0.0 && std::isfinite(res.total_ms)) ? (res.total_ms / 1000.0) : 0.0;
    std::fprintf(out, ",%llu,%.3f,", static_cast<unsigned long long>(res.count), dur_s);
    const bool valid_stats = res.count > 0 && res.total_ms > 0.0 && res.min_ms > 0.0 && res.max_ms > 0.0;
    const double mean = valid_stats ? (res.total_ms / res.count) : 0.0;
    if (valid_stats && std::isfinite(1000.0 / mean))
        std::fputs(fmt::format("{:.3f}", 1000.0 / mean).c_str(), out);
    std::fputc(',', out);
    if (valid_stats && std::isfinite(1000.0 / res.max_ms))
        std::fputs(fmt::format("{:.3f}", 1000.0 / res.max_ms).c_str(), out);
    std::fputc(',', out);
    if (valid_stats && std::isfinite(1000.0 / res.min_ms))
        std::fputs(fmt::format("{:.3f}", 1000.0 / res.min_ms).c_str(), out);
    std::fputc(',', out);
    if (res.low_1 && std::isfinite(*res.low_1))
        std::fputs(fmt::format("{:.3f}", *res.low_1).c_str(), out);
    std::fputc(',', out);
    if (res.low_01 && std::isfinite(*res.low_01))
        std::fputs(fmt::format("{:.3f}", *res.low_01).c_str(), out);
    std::fputc(',', out);
    if (valid_stats && std::isfinite(mean))
        std::fputs(fmt::format("{:.3f}", mean).c_str(), out);
    std::fputc(',', out);
    if (valid_stats && std::isfinite(res.min_ms))
        std::fputs(fmt::format("{:.3f}", res.min_ms).c_str(), out);
    std::fputc(',', out);
    if (valid_stats && std::isfinite(res.max_ms))
        std::fputs(fmt::format("{:.3f}", res.max_ms).c_str(), out);
    std::fputc('\n', out);
    std::fflush(out);
    std::fclose(out);
}

std::optional<double> metric_to_double(const Metric& metric) {
    if (!metric.val)
        return std::nullopt;
    if (const auto* f = std::get_if<float>(&*metric.val))
        return std::isfinite(*f) ? std::optional<double>{*f} : std::nullopt;
    if (const auto* i = std::get_if<int>(&*metric.val))
        return static_cast<double>(*i);
    if (const auto* u = std::get_if<uint64_t>(&*metric.val))
        return static_cast<double>(*u);
    return std::nullopt;
}

}  // namespace

void Metrics::update() {
    using Clock = std::chrono::steady_clock;
    int prior_all_reset_token = 0;
    int prior_sensor_reset_token = 0;
    StatisticsCsv hardware_csv;
    Clock::time_point next_hardware_log{};
    Clock::time_point hw_started = Clock::now();
    Clock::time_point hw_pause_started{};
    Clock::duration hw_paused_total{};
    bool hw_paused_prev = false;
    Clock::duration hw_log_active_elapsed{};
    Clock::time_point hw_log_prev_tick{};
    std::map<std::string, HwCsvAccum> hw_csv_accum;

    auto finalize_hw_csv = [&](double active_s) {
        if (!hardware_csv.is_open())
            return;
        write_hw_summary_csv(hardware_csv.summary_path(), active_s, hw_csv_accum);
        hardware_csv.close();
        hw_log_active_elapsed = {};
        hw_log_prev_tick = {};
        hw_csv_accum.clear();
    };

    while (!stop.load()) {
        const auto clock = Clock::now();
        const int all_reset_token = cfg->get<int>("statistics_reset_token");
        const int sensor_reset_token = cfg->get<int>("sensor_stats_reset_token");
        const bool sensor_paused = cfg->get<bool>("sensor_stats_paused");
        if (sensor_paused != hw_paused_prev) {
            if (sensor_paused) {
                hw_pause_started = clock;
            } else if (hw_pause_started != Clock::time_point{}) {
                hw_paused_total += (clock - hw_pause_started);
                hw_pause_started = Clock::time_point{};
            }
            hw_paused_prev = sensor_paused;
        }

        auto current_hw_duration_s = [&]() -> double {
            const auto ref = (hw_paused_prev && hw_pause_started != Clock::time_point{})
                ? hw_pause_started
                : clock;
            const auto dur = (ref - hw_started) - hw_paused_total;
            return std::max(0.0, std::chrono::duration<double>(dur).count());
        };

        if (all_reset_token != prior_all_reset_token ||
            sensor_reset_token != prior_sensor_reset_token) {
            finalize_hw_csv(std::chrono::duration<double>(hw_log_active_elapsed).count());
            hardware_sensors::reset_stats();
            hw_started = clock;
            hw_paused_total = {};
            hw_pause_started = sensor_paused ? clock : Clock::time_point{};
            prior_all_reset_token = all_reset_token;
            prior_sensor_reset_token = sensor_reset_token;
        }

        const auto selected_sensors = cfg->get<std::vector<std::string>>("sensors");
        const bool include_unverified = cfg->get<bool>("include_unverified_sensors");
        const bool include_unverified_stats = cfg->get<bool>("include_unverified_in_stats");
        hardware_sensors::set_paused(sensor_paused);
        hardware_sensors::update(selected_sensors, cfg->get<bool>("sensor_diagnostics"),
                                 cfg->get<int>("sensor_avg_window_ms"),
                                 include_unverified, include_unverified_stats);

        const bool log_hw = cfg->get<bool>("log_hardware_csv");
        const int log_duration_s = cfg->get<int>("log_duration_s");
        const auto log_dir = cfg->get<std::string>("log_directory");
        if (!log_hw && hardware_csv.is_open()) {
            finalize_hw_csv(std::chrono::duration<double>(hw_log_active_elapsed).count());
        }

        MetricTable new_metrics;
        std::unordered_map<pid_t, MetricTable> new_gpu_metrics;
        const auto clients = snapshot(ipc.clients, ipc.clients_mtx);
        {
            std::vector<pid_t> active_pids;
            active_pids.reserve(clients.size());
            for (const auto& client : clients)
                active_pids.push_back(client->pid);
            process_info.prune_clients(active_pids);
        }
        const auto now = std::chrono::steady_clock::now();
        for (const auto& [i, gpu] : enumerate(gpus.available())) {
            const std::string gpu_index = "GPU" + std::to_string(i);
            new_metrics[gpu_index]["NAME"] = {gpu->name};
            if (log_hw && selected_sensors.empty())
                gpu->request_polling();
            gpu->stop_polling_if_idle(now, std::chrono::seconds(3));
            if (!gpu->polling_active())
                continue;

            auto gpu_metrics = gpu->get_system_metrics();
            const unsigned opt = gpu_metrics.optional_readings;
            auto gpu_opt_int = [&](const char* key, unsigned bit, int val, const char* unit) {
                if (opt & bit)
                    new_metrics[gpu_index][key] = {val, unit};
                else
                    new_metrics[gpu_index][key] = {std::nullopt, unit};
            };
            auto gpu_opt_float = [&](const char* key, unsigned bit, float val, const char* unit) {
                if ((opt & bit) && std::isfinite(val))
                    new_metrics[gpu_index][key] = {val, unit};
                else
                    new_metrics[gpu_index][key] = {std::nullopt, unit};
            };
            gpu_opt_int("LOAD", GPU_LOAD, gpu_metrics.load, "%");
            gpu_opt_float("VRAM_USED", GPU_VRAM_USED, gpu_metrics.vram_used, "GiB");
            gpu_opt_float("GTT_USED", GPU_GTT_USED, gpu_metrics.gtt_used, "GiB");
            gpu_opt_float("VRAM_TOTAL", GPU_VRAM_TOTAL, gpu_metrics.memory_total, "GiB");
            gpu_opt_int("VRAM_CLOCK", GPU_VRAM_CLOCK, gpu_metrics.memory_clock, "MHz");
            gpu_opt_int("VRAM_TEMP", GPU_MEMORY_TEMP, gpu_metrics.memory_temp, "°C");
            gpu_opt_int("TEMP", GPU_TEMP, gpu_metrics.temperature, "°C");
            gpu_opt_int("JUNCTION_TEMP", GPU_JUNCTION_TEMP, gpu_metrics.junction_temperature, "°C");
            gpu_opt_int("CORE_CLOCK", GPU_CORE_CLOCK, gpu_metrics.core_clock, "MHz");
            gpu_opt_int("VOLTAGE", GPU_VOLTAGE, gpu_metrics.voltage, "mV");
            if ((opt & GPU_POWER) && std::isfinite(gpu_metrics.power_usage))
                new_metrics[gpu_index]["POWER"] = {(int)gpu_metrics.power_usage, "W"};
            else
                new_metrics[gpu_index]["POWER"] = {std::nullopt, "W"};
            if ((opt & GPU_POWER_LIMIT) && std::isfinite(gpu_metrics.power_limit))
                new_metrics[gpu_index]["POWER_LIMIT"] = {(int)gpu_metrics.power_limit, "W"};
            else
                new_metrics[gpu_index]["POWER_LIMIT"] = {std::nullopt, "W"};
            gpu_opt_int("FAN_SPEED", GPU_FAN_SPEED, gpu_metrics.fan_speed,
                        gpu_metrics.fan_rpm ? "RPM" : "%");

            for (const auto& client : clients) {
                const auto process = gpu->get_process_metrics(client->pid);
                auto& process_metrics = new_gpu_metrics[client->pid][gpu_index];
                process_metrics["PROCESS_LOAD"] = {process.load, "%"};
                process_metrics["PROCESS_VRAM_USED"] = {process.vram_used, "GiB"};
                process_metrics["PROCESS_GTT_USED"] = {process.gtt_used, "GiB"};
            }
        }

        cpu.poll();
        auto cpu_metrics = cpu.get_info();
        new_metrics["CPU"]["LOAD"] = cpu_metrics.has_load
            ? Metric{cpu_metrics.load, "%"} : Metric{std::nullopt, "%"};
        new_metrics["CPU"]["FREQ"] = cpu_metrics.has_frequency
            ? Metric{cpu_metrics.frequency, "MHz"} : Metric{std::nullopt, "MHz"};
        new_metrics["CPU"]["TEMP"] = cpu_metrics.has_temp
            ? Metric{cpu_metrics.temp, "°C"} : Metric{std::nullopt, "°C"};
        new_metrics["CPU"]["POWER"] = cpu_metrics.has_power
            ? Metric{(int)cpu_metrics.power, "W"} : Metric{std::nullopt, "W"};
        new_metrics["CPU"]["UNCORE_POWER"] = cpu_metrics.has_uncore_power
            ? Metric{(int)cpu_metrics.uncore_power, "W"} : Metric{std::nullopt, "W"};

        auto core_metrics = cpu.get_core_info();

        int max_core_load = 0;
        bool has_max_core_load = false;
        for (const auto& core : core_metrics) {
            if (core.has_load && (!has_max_core_load || core.load > max_core_load)) {
                max_core_load = core.load;
                has_max_core_load = true;
            }
        }
        new_metrics["CPU"]["MAX_LOAD"] = has_max_core_load
            ? Metric{max_core_load, "%"} : Metric{std::nullopt, "%"};

        for (size_t i = 0; i < core_metrics.size(); i++) {
            const std::string core_index = "CPU" + std::to_string(i);

            new_metrics[core_index]["LOAD"] = core_metrics[i].has_load
                ? Metric{core_metrics[i].load, "%"} : Metric{std::nullopt, "%"};
            new_metrics[core_index]["FREQ"] = core_metrics[i].has_frequency
                ? Metric{core_metrics[i].frequency, "MHz"} : Metric{std::nullopt, "MHz"};
        }

        const auto ram_snap = get_ram_snapshot();
        new_metrics["RAM"]["TOTAL"] = ram_snap.has_total
            ? Metric{ram_snap.total, "GiB"} : Metric{std::nullopt, "GiB"};
        new_metrics["RAM"]["USED"] = ram_snap.has_used
            ? Metric{ram_snap.used, "GiB"} : Metric{std::nullopt, "GiB"};
        new_metrics["RAM"]["SWAP_USED"] = ram_snap.has_swap_used
            ? Metric{ram_snap.swap_used, "GiB"} : Metric{std::nullopt, "GiB"};
        new_metrics["RAM"]["TEMP"] = (ram_snap.temp_c && std::isfinite(*ram_snap.temp_c))
            ? Metric{*ram_snap.temp_c, "°C"} : Metric{std::nullopt, "°C"};

        const auto catalog_state = hardware_sensors::stats_state();
        const double active_dur_s = selected_sensors.empty()
            ? current_hw_duration_s()
            : catalog_state.active_duration_s;
        new_metrics["HW_STATS"]["PAUSED"] = {std::string(sensor_paused ? "true" : "false")};
        new_metrics["HW_STATS"]["DURATION"] = {static_cast<float>(active_dur_s), "s"};

        const bool was_open = hardware_csv.is_open();
        FILE* out = hardware_csv.configure(
            log_hw, log_dir, "hardware",
            "timestamp_utc,unix_ms,elapsed_ms,paused,sensor_id,status,value,unit\n");
        if (out && !was_open) {
            hw_log_active_elapsed = {};
            hw_log_prev_tick = clock;
            next_hardware_log = clock;
            hw_csv_accum.clear();
        }
        if (out) {
            if (!sensor_paused && hw_log_prev_tick != Clock::time_point{})
                hw_log_active_elapsed += (clock - hw_log_prev_tick);
            hw_log_prev_tick = clock;

            if (!sensor_paused && clock >= next_hardware_log) {
                next_hardware_log = clock + std::chrono::milliseconds(
                    std::max(100, cfg->get<int>("log_hardware_interval_ms")));
                const auto sys_now = std::chrono::system_clock::now();
                const auto unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    sys_now.time_since_epoch()).count();
                const std::string utc_ts = StatisticsCsv::utc_iso_timestamp(sys_now);
                const double elapsed_ms = std::chrono::duration<double, std::milli>(
                    hw_log_active_elapsed).count();

                auto emit_hw_row = [&](std::string_view sensor_id,
                                       std::string_view label,
                                       std::string_view status_str,
                                       std::optional<double> val,
                                       std::string_view unit_str,
                                       bool allow_stats) {
                    StatisticsCsv::field(out, utc_ts);
                    std::fprintf(out, ",%lld,%.3f,false,",
                                 static_cast<long long>(unix_ms), elapsed_ms);
                    StatisticsCsv::field(out, sensor_id);
                    std::fprintf(out, ",%.*s,", static_cast<int>(status_str.size()), status_str.data());
                    if (val && std::isfinite(*val))
                        std::fputs(fmt::format("{}", *val).c_str(), out);
                    std::fputc(',', out);
                    StatisticsCsv::field(out, unit_str);
                    std::fputc('\n', out);
                    hardware_csv.increment_rows();

                    auto& acc = hw_csv_accum[std::string(sensor_id)];
                    acc.label = std::string(label);
                    acc.unit = std::string(unit_str);
                    acc.observe(status_str, allow_stats ? val : std::nullopt);
                };

                if (!selected_sensors.empty()) {
                    for (const auto& selection : selected_sensors) {
                        const auto id = hardware_sensors::parse_selection(selection).id;
                        const auto entry = hardware_sensors::get(id);
                        const auto status = entry ? entry->second.status : hardware_sensors::SampleStatus::missing;
                        const bool value_printable = entry &&
                            (status == hardware_sensors::SampleStatus::valid ||
                             (include_unverified && status == hardware_sensors::SampleStatus::unverified)) &&
                            std::isfinite(entry->second.value);
                        const bool stats_ok = entry &&
                            (status == hardware_sensors::SampleStatus::valid ||
                             (include_unverified_stats && include_unverified &&
                              status == hardware_sensors::SampleStatus::unverified));
                        emit_hw_row(
                            id,
                            entry ? entry->first.label : std::string(id),
                            hardware_sensors::status_code(status),
                            value_printable ? std::optional<double>{entry->second.value} : std::nullopt,
                            entry ? entry->first.unit : std::string{},
                            stats_ok);
                    }
                } else {
                    static constexpr std::array<std::pair<const char*, const char*>, 15> core_keys = {{
                        {"CPU", "LOAD"}, {"CPU", "FREQ"}, {"CPU", "TEMP"},
                        {"CPU", "POWER"}, {"CPU", "UNCORE_POWER"},
                        {"RAM", "USED"}, {"RAM", "TOTAL"}, {"RAM", "SWAP_USED"}, {"RAM", "TEMP"},
                        {"GPU0", "LOAD"}, {"GPU0", "TEMP"}, {"GPU0", "JUNCTION_TEMP"},
                        {"GPU0", "VRAM_TEMP"}, {"GPU0", "CORE_CLOCK"}, {"GPU0", "POWER"},
                    }};
                    for (const auto& [grp, key] : core_keys) {
                        auto git = new_metrics.find(grp);
                        if (git == new_metrics.end())
                            continue;
                        auto mit = git->second.find(key);
                        if (mit == git->second.end())
                            continue;
                        const std::string full_id = std::string(grp) + "." + key;
                        const auto val = metric_to_double(mit->second);
                        emit_hw_row(full_id, full_id, val ? "VALID" : "UNAVAILABLE",
                                    val, mit->second.unit, val.has_value());
                    }
                }
                std::fflush(out);
            }

            if (log_duration_s > 0 &&
                std::chrono::duration<double>(hw_log_active_elapsed).count() >= static_cast<double>(log_duration_s)) {
                finalize_hw_csv(std::chrono::duration<double>(hw_log_active_elapsed).count());
                cfg->set_option("log_hardware_csv", "false");
            }
        }

        HardwareStatsSnap hw_snap;
        hw_snap.paused = sensor_paused;
        hw_snap.duration_s = active_dur_s;
        hw_snap.total_samples = catalog_state.total_samples;
        hw_snap.active_sensors = catalog_state.active_sensors;
        hw_snap.csv_active = hardware_csv.is_open();
        hw_snap.csv_path = hardware_csv.path();
        hw_snap.csv_rows = hardware_csv.rows();

        {
            std::lock_guard lock(m);
            new_metrics.swap(metrics);
            new_gpu_metrics.swap(client_gpu_metrics);
            hw_stats_snap = std::move(hw_snap);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    finalize_hw_csv(std::chrono::duration<double>(hw_log_active_elapsed).count());
}

void Metrics::update_client() {
    struct ClientBenchmark {
        pid_t pid = 0;
        std::string app_name;
        FrameBenchmark data;
        StatisticsCsv csv;
        bool needs_baseline = true;
        double csv_start_total_ms = 0.0;
    };
    std::map<std::weak_ptr<Client>, ClientBenchmark, std::owner_less<>> benchmarks;
    int prior_all_reset_token = 0;
    int prior_bench_reset_token = 0;

    auto close_bench_csv = [](ClientBenchmark& bench) {
        if (!bench.csv.is_open())
            return;
        const auto& snap = bench.data.snapshot();
        write_frame_summary_csv(bench.csv.summary_path(), bench.pid, bench.app_name, snap);
        bench.csv.close();
        bench.csv_start_total_ms = 0.0;
    };

    while (!stop.load()) {
        const bool benchmark_enabled = cfg->get<bool>("benchmark");
        const bool benchmark_paused = cfg->get<bool>("benchmark_paused");
        const bool log_frames = cfg->get<bool>("log_frame_csv");
        const int log_duration_s = cfg->get<int>("log_duration_s");
        const bool track_frames = benchmark_enabled || log_frames;
        const auto log_directory = log_frames ? cfg->get<std::string>("log_directory") : std::string{};
        const int all_reset_token = cfg->get<int>("statistics_reset_token");
        const int bench_reset_token = cfg->get<int>("benchmark_reset_token");

        if (all_reset_token != prior_all_reset_token ||
            bench_reset_token != prior_bench_reset_token ||
            !track_frames) {
            for (auto& [_, bench] : benchmarks) {
                close_bench_csv(bench);
                bench.data.reset();
                bench.needs_baseline = true;
            }
            if (!track_frames)
                benchmarks.clear();
            prior_all_reset_token = all_reset_token;
            prior_bench_reset_token = bench_reset_token;
        }
        for (auto it = benchmarks.begin(); it != benchmarks.end();) {
            if (it->first.expired()) {
                close_bench_csv(it->second);
                it = benchmarks.erase(it);
            } else {
                ++it;
            }
        }

        MetricTable new_metrics;
        std::vector<ClientStatsSnap> new_client_snaps;
        std::vector<std::shared_ptr<Client>> clients;
        {
            std::lock_guard clients_lock(ipc.clients_mtx);
            clients = ipc.clients;
        }

        bool auto_stop_frames = false;
        for (const auto& client : clients) {
            auto& metrics = new_metrics[std::to_string(client->pid)];
            std::string app_name;
            if (const auto exe = process_info.get("CLIENT_EXE", client->pid);
                exe.handled && exe.value && !exe.value->empty()) {
                app_name = *exe.value;
            }

            ClientStatsSnap snap;
            snap.pid = client->pid;
            snap.app_name = app_name;
            snap.paused = benchmark_paused;

            std::unique_lock lock(client->m);

            auto& frame_stats = client->stats_for(SampleType::Frame);
            auto& refresh_stats = client->stats_for(SampleType::Refresh);
            auto& app_stats = client->stats_for(SampleType::App);
            auto& hud_stats = client->stats_for(SampleType::Hud);

            snap.focused = client->focused();
            metrics["ENGINE_NAME"] = {engine_name(client->pEngineName)};
            metrics["VULKAN_DRIVER"] = {client->vulkanDriver};
            metrics["HDR"] = {client->hdr.status()};
            metrics["FOCUSED"] = {snap.focused ? "true" : "false"};
            metrics["FOCUSED_SEATS"] = {join_strings(client->focused_seats, ",")};
            if (client->resolutionWidth && client->resolutionHeight)
                metrics["RESOLUTION"] = {std::to_string(client->resolutionWidth) + "x" + std::to_string(client->resolutionHeight)};

            // TODO fps and frametime updates should match other metrics at 500ms
            // frametimes should still be this fast
            metrics["FPS"] = {frame_stats.avg_fps(), "FPS"};
            metrics["REFRESH_FPS"] = {refresh_stats.avg_fps(), "FPS"};
            metrics["APP_FPS"] = {app_stats.avg_fps(), "FPS"};
            metrics["HUD_FPS"] = {hud_stats.avg_fps(), "FPS"};
            metrics["FRAMETIME"] = {frame_stats.avg_frametime(), "ms"};
            metrics["REFRESH_FRAMETIME"] = {refresh_stats.avg_frametime(), "ms"};
            metrics["APP_FRAMETIME"] = {app_stats.avg_frametime(), "ms"};
            metrics["HUD_FRAMETIME"] = {hud_stats.avg_frametime(), "ms"};
            const auto [frame_min, frame_max] = frame_stats.minmax_frametime();
            const auto [refresh_min, refresh_max] = refresh_stats.minmax_frametime();
            const auto [app_min, app_max] = app_stats.minmax_frametime();
            const auto [hud_min, hud_max] = hud_stats.minmax_frametime();
            metrics["FRAMETIME_MIN"] = {frame_min, "ms"};
            metrics["FRAMETIME_MAX"] = {frame_max, "ms"};
            metrics["REFRESH_FRAMETIME_MIN"] = {refresh_min, "ms"};
            metrics["REFRESH_FRAMETIME_MAX"] = {refresh_max, "ms"};
            metrics["APP_FRAMETIME_MIN"] = {app_min, "ms"};
            metrics["APP_FRAMETIME_MAX"] = {app_max, "ms"};
            metrics["HUD_FRAMETIME_MIN"] = {hud_min, "ms"};
            metrics["HUD_FRAMETIME_MAX"] = {hud_max, "ms"};
            metrics["FRAMETIMES"] = {frame_stats.frametimes_copy()};
            metrics["REFRESH_FRAMETIMES"] = {refresh_stats.frametimes_copy()};
            metrics["APP_FRAMETIMES"] = {app_stats.frametimes_copy()};
            metrics["HUD_FRAMETIMES"] = {hud_stats.frametimes_copy()};
            metrics["FRAME_COUNT"] = {frame_stats.frame_count()};

            if (track_frames) {
                auto& bench = benchmarks[std::weak_ptr<Client>(client)];
                bench.pid = client->pid;
                if (!app_name.empty())
                    bench.app_name = app_name;
                std::vector<std::pair<Sample, double>> log_rows;
                {
                    std::lock_guard frame_lock(frame_stats.m);
                    if (benchmark_paused || bench.needs_baseline) {
                        if (!frame_stats.samples.empty()) {
                            const auto& newest = frame_stats.samples.back();
                            bench.data.baseline(newest.seq, newest.t_ns);
                        }
                        bench.needs_baseline = benchmark_paused;
                    } else {
                        for (const auto& frame : frame_stats.samples) {
                            if (bench.data.already_seen(frame.seq, frame.t_ns))
                                continue;
                            const auto ms = bench.data.observe(frame.seq, frame.t_ns);
                            if (log_frames && ms && *ms > 0.0 && std::isfinite(*ms))
                                log_rows.emplace_back(frame, *ms);
                        }
                    }
                }
                const auto& summary = bench.data.snapshot();
                const bool valid_summary = summary.count > 0 && summary.total_ms > 0.0 &&
                                           summary.min_ms > 0.0 && summary.max_ms > 0.0;
                snap.frames = summary.count;
                snap.duration_s = (summary.total_ms > 0.0 && std::isfinite(summary.total_ms))
                    ? (summary.total_ms / 1000.0) : 0.0;
                if (valid_summary) {
                    const double mean = summary.total_ms / summary.count;
                    if (std::isfinite(1000.0 / mean))
                        snap.fps_avg = 1000.0 / mean;
                    if (std::isfinite(1000.0 / summary.max_ms))
                        snap.fps_min = 1000.0 / summary.max_ms;
                    if (std::isfinite(1000.0 / summary.min_ms))
                        snap.fps_max = 1000.0 / summary.min_ms;
                    if (summary.low_1 && std::isfinite(*summary.low_1))
                        snap.fps_1_low = *summary.low_1;
                    if (summary.low_01 && std::isfinite(*summary.low_01))
                        snap.fps_01_low = *summary.low_01;
                }

                if (benchmark_enabled) {
                    metrics["BENCHMARK_PAUSED"] = {std::string(benchmark_paused ? "true" : "false")};
                    metrics["BENCHMARK_FRAMES"] = {summary.count};
                    metrics["BENCHMARK_DURATION"] = {static_cast<float>(snap.duration_s), "s"};
                    if (valid_summary) {
                        const double mean = summary.total_ms / summary.count;
                        if (snap.fps_avg)
                            metrics["BENCHMARK_FPS_AVG"] = {static_cast<float>(*snap.fps_avg), "FPS"};
                        if (snap.fps_min)
                            metrics["BENCHMARK_FPS_MIN"] = {static_cast<float>(*snap.fps_min), "FPS"};
                        if (snap.fps_max)
                            metrics["BENCHMARK_FPS_MAX"] = {static_cast<float>(*snap.fps_max), "FPS"};
                        if (std::isfinite(mean))
                            metrics["BENCHMARK_FT_AVG"] = {static_cast<float>(mean), "ms"};
                        if (std::isfinite(summary.min_ms))
                            metrics["BENCHMARK_FT_MIN"] = {static_cast<float>(summary.min_ms), "ms"};
                        if (std::isfinite(summary.max_ms))
                            metrics["BENCHMARK_FT_MAX"] = {static_cast<float>(summary.max_ms), "ms"};
                        if (snap.fps_1_low)
                            metrics["BENCHMARK_FPS_LOW_1"] = {static_cast<float>(*snap.fps_1_low), "FPS"};
                        if (snap.fps_01_low)
                            metrics["BENCHMARK_FPS_LOW_01"] = {static_cast<float>(*snap.fps_01_low), "FPS"};
                    }
                }
                const auto pid = client->pid;
                lock.unlock();

                if (!log_frames && bench.csv.is_open())
                    close_bench_csv(bench);

                const std::string prefix = "frames-" +
                    StatisticsCsv::sanitize_prefix_part(bench.app_name) + "-pid" + std::to_string(pid);
                const bool was_open = bench.csv.is_open();
                if (auto* out = bench.csv.configure(log_frames, log_directory, prefix,
                        "timestamp_utc,monotonic_ns,elapsed_ms,sequence,frametime_ms,fps\n")) {
                    if (!was_open)
                        bench.csv_start_total_ms = summary.total_ms;
                    if (!benchmark_paused && !log_rows.empty()) {
                        const std::string utc_ts = StatisticsCsv::utc_iso_timestamp();
                        const double logged_span = std::max(0.0, summary.total_ms - bench.csv_start_total_ms);
                        double row_elapsed = logged_span;
                        double batch_ms = 0.0;
                        for (const auto& [frame, ms] : log_rows)
                            batch_ms += ms;
                        double cursor_ms = std::max(0.0, row_elapsed - batch_ms);
                        for (const auto& [frame, ms] : log_rows) {
                            cursor_ms += ms;
                            const double fps = 1000.0 / ms;
                            if (!std::isfinite(fps))
                                continue;
                            StatisticsCsv::field(out, utc_ts);
                            std::fputs(fmt::format(",{},{:.3f},{},{:.4f},{:.2f}\n",
                                                   frame.t_ns, cursor_ms, frame.seq, ms, fps).c_str(), out);
                            bench.csv.increment_rows();
                        }
                        std::fflush(out);
                    }
                    if (log_duration_s > 0 &&
                        (summary.total_ms - bench.csv_start_total_ms) >= static_cast<double>(log_duration_s) * 1000.0) {
                        close_bench_csv(bench);
                        auto_stop_frames = true;
                    }
                }
                snap.frame_csv_active = bench.csv.is_open();
                snap.frame_csv_path = bench.csv.path();
                snap.csv_rows = bench.csv.rows();
            } else {
                lock.unlock();
            }
            new_client_snaps.push_back(std::move(snap));
        }

        if (auto_stop_frames)
            cfg->set_option("log_frame_csv", "false");

        {
            std::lock_guard lock(m);
            new_metrics.swap(client_metrics);
            client_stats_snaps.swap(new_client_snaps);
        }
        populate_tables(clients);
        std::this_thread::sleep_for(std::chrono::milliseconds(7));
    }

    for (auto& [_, bench] : benchmarks)
        close_bench_csv(bench);
}

std::string Metrics::system_json_snapshot() {
    std::vector<std::string> selected_sensors;
    bool include_unverified = false;
    if (cfg) {
        selected_sensors = cfg->get<std::vector<std::string>>("sensors");
        include_unverified = cfg->get<bool>("include_unverified_sensors");
    }

    std::lock_guard lock(m);

    std::vector<std::string> groups;
    groups.reserve(metrics.size());
    for (const auto& group : metrics)
        groups.push_back(group.first);

    std::sort(groups.begin(), groups.end());
    std::unordered_map<std::string, bool> gpu_polling;
    for (const auto& [i, gpu] : enumerate(gpus.available()))
        gpu_polling["GPU" + std::to_string(i)] = gpu->polling_active();

    std::string out;
    out += "{\"system\":{";

    bool first = true;
    for (const auto& group : groups) {
        if (!first)
            out.push_back(',');
        first = false;
        append_json_string(out, group);
        out += ":{";
        if (auto it = gpu_polling.find(group); it != gpu_polling.end()) {
            out += "\"polling\":";
            append_json_value(out, it->second);
            out.push_back(',');
        }
        out += "\"metrics\":";
        out += metrics_to_json(metrics.at(group));
        out.push_back('}');
    }

    if (!selected_sensors.empty()) {
        if (!first)
            out.push_back(',');
        out += "\"SENSORS\":{\"metrics\":{";
        bool s_first = true;
        std::unordered_set<std::string> seen_ids;
        for (const auto& selection : selected_sensors) {
            const auto id = std::string(hardware_sensors::parse_selection(selection).id);
            if (!seen_ids.insert(id).second)
                continue;
            if (!s_first)
                out.push_back(',');
            s_first = false;
            const auto entry = hardware_sensors::get(id);
            const auto status = entry ? entry->second.status : hardware_sensors::SampleStatus::missing;
            append_json_string(out, id);
            out += ":{\"value\":";
            const bool val_ok = entry &&
                (status == hardware_sensors::SampleStatus::valid ||
                 (include_unverified && status == hardware_sensors::SampleStatus::unverified)) &&
                std::isfinite(entry->second.value);
            if (val_ok)
                append_json_value(out, entry->second.value);
            else
                out += "null";
            if (entry && !entry->first.unit.empty()) {
                out += ",\"unit\":";
                append_json_string(out, entry->first.unit);
            }
            out += ",\"status\":";
            append_json_string(out, hardware_sensors::status_code(status));
            if (entry) {
                out += ",\"scale\":";
                append_json_value(out, entry->first.scale);
                if (entry->second.minimum && std::isfinite(*entry->second.minimum)) {
                    out += ",\"min\":";
                    append_json_value(out, *entry->second.minimum);
                }
                if (entry->second.maximum && std::isfinite(*entry->second.maximum)) {
                    out += ",\"max\":";
                    append_json_value(out, *entry->second.maximum);
                }
                if (entry->second.average && std::isfinite(*entry->second.average)) {
                    out += ",\"avg\":";
                    append_json_value(out, *entry->second.average);
                }
            }
            out.push_back('}');
        }
        out += "}}";
    }

    out += "}}";
    return out;
}

std::string Metrics::clients_json_snapshot() {
    std::lock_guard lock(m);

    std::vector<const MetricTable::value_type*> client_entries;
    client_entries.reserve(client_metrics.size());
    for (const auto& client : client_metrics)
        client_entries.push_back(&client);

    std::sort(client_entries.begin(), client_entries.end(), [](const auto* a, const auto* b) {
        return std::stoll(a->first) < std::stoll(b->first);
    });

    std::string out;
    out += "{\"clients\":[";
    for (const auto* client : client_entries) {
        if (client != client_entries.front())
            out.push_back(',');
        out += "{\"pid\":";
        append_json_value(out, std::stoll(client->first));
        out += ",\"metrics\":";
        out += metrics_to_json(client->second);
        out += ",\"gpus\":{";
        if (auto it = client_gpu_metrics.find(std::stoll(client->first)); it != client_gpu_metrics.end()) {
            std::vector<std::string> groups;
            for (const auto& [group, metrics] : it->second)
                groups.push_back(group);
            std::sort(groups.begin(), groups.end());
            for (const auto& group : groups) {
                if (group != groups.front())
                    out.push_back(',');
                append_json_string(out, group);
                out.push_back(':');
                out += metrics_to_json(it->second.at(group));
            }
        }
        out += "}}";
    }
    out += "]}";

    return out;
}

void Metrics::sync_pause_state() {
    if (!cfg)
        return;
    const bool sensor_paused = cfg->get<bool>("sensor_stats_paused");
    hardware_sensors::set_paused(sensor_paused);
    const auto hw_state = hardware_sensors::stats_state();
    std::lock_guard lock(m);
    hw_stats_snap.paused = hw_state.paused;
    hw_stats_snap.duration_s = hw_state.active_duration_s;
    hw_stats_snap.total_samples = hw_state.total_samples;
    hw_stats_snap.active_sensors = hw_state.active_sensors;
}

std::string Metrics::stats_state_json_snapshot() {
    const bool bench_enabled = cfg ? cfg->get<bool>("benchmark") : false;
    const bool bench_paused = cfg ? cfg->get<bool>("benchmark_paused") : false;
    const bool sensor_paused_cfg = cfg ? cfg->get<bool>("sensor_stats_paused") : false;
    const bool log_hw = cfg ? cfg->get<bool>("log_hardware_csv") : false;
    const bool log_frames = cfg ? cfg->get<bool>("log_frame_csv") : false;
    const std::string pos_str = cfg ? cfg->get<std::string>("hud_position") : std::string{};

    hardware_sensors::set_paused(sensor_paused_cfg);
    const auto hw_live = hardware_sensors::stats_state();

    HardwareStatsSnap hw_snap;
    std::vector<ClientStatsSnap> client_snaps;
    {
        std::lock_guard lock(m);
        hw_stats_snap.paused = hw_live.paused;
        hw_stats_snap.duration_s = hw_live.active_duration_s;
        hw_stats_snap.total_samples = hw_live.total_samples;
        hw_stats_snap.active_sensors = hw_live.active_sensors;
        hw_snap = hw_stats_snap;
        client_snaps = client_stats_snaps;
    }

    auto append_opt_double = [](std::string& s, const std::optional<double>& val) {
        if (val && std::isfinite(*val))
            append_json_value(s, *val);
        else
            s += "null";
    };

    std::string out;
    out += "{\"hud_position\":";
    append_json_string(out, pos_str.empty() ? "auto" : pos_str);
    out += ",\"hardware\":{\"paused\":";
    append_json_value(out, hw_snap.paused);
    out += ",\"duration_s\":";
    append_json_value(out, std::isfinite(hw_snap.duration_s) ? hw_snap.duration_s : 0.0);
    out += ",\"total_samples\":";
    append_json_value(out, hw_snap.total_samples);
    out += ",\"active_sensors\":";
    append_json_value(out, static_cast<uint64_t>(hw_snap.active_sensors));
    out += ",\"csv_enabled\":";
    append_json_value(out, log_hw);
    out += ",\"csv_active\":";
    append_json_value(out, hw_snap.csv_active);
    out += ",\"csv_path\":";
    append_json_string(out, hw_snap.csv_path);
    out += ",\"csv_rows\":";
    append_json_value(out, hw_snap.csv_rows);
    out += "},\"benchmark\":{\"enabled\":";
    append_json_value(out, bench_enabled);
    out += ",\"paused\":";
    append_json_value(out, bench_paused);
    out += ",\"frame_csv_enabled\":";
    append_json_value(out, log_frames);
    out += ",\"clients\":[";
    for (size_t i = 0; i < client_snaps.size(); ++i) {
        if (i > 0)
            out.push_back(',');
        const auto& c = client_snaps[i];
        out += "{\"pid\":";
        append_json_value(out, static_cast<int64_t>(c.pid));
        out += ",\"app_name\":";
        append_json_string(out, c.app_name);
        out += ",\"focused\":";
        append_json_value(out, c.focused);
        out += ",\"paused\":";
        append_json_value(out, c.paused);
        out += ",\"frames\":";
        append_json_value(out, c.frames);
        out += ",\"duration_s\":";
        append_json_value(out, std::isfinite(c.duration_s) ? c.duration_s : 0.0);
        out += ",\"fps_avg\":";
        append_opt_double(out, c.fps_avg);
        out += ",\"fps_min\":";
        append_opt_double(out, c.fps_min);
        out += ",\"fps_max\":";
        append_opt_double(out, c.fps_max);
        out += ",\"fps_1_low\":";
        append_opt_double(out, c.fps_1_low);
        out += ",\"fps_01_low\":";
        append_opt_double(out, c.fps_01_low);
        out += ",\"frame_csv_active\":";
        append_json_value(out, c.frame_csv_active);
        out += ",\"frame_csv_path\":";
        append_json_string(out, c.frame_csv_path);
        out += ",\"csv_rows\":";
        append_json_value(out, c.csv_rows);
        out.push_back('}');
    }
    out += "]}}";
    return out;
}

Metric Metrics::get(const char* a, const char* b, const pid_t pid = 0)
{
    Metric null_out;
    if (!a || !b) {
        SPDLOG_ERROR("Metric query with null key a={} b={}", (const void*)a, (const void*)b);
        return null_out;
    }

    const std::string_view group(a);
    if (group == "SENSOR" || group.starts_with("SENSOR_")) {
        using namespace hardware_sensors;
        if (group == "SENSOR_HISTORY") {
            const auto samples = history(b);
            if (!samples.empty())
                return {std::vector<float>(samples.begin(), samples.end())};
            return null_out;
        }
        const auto entry = hardware_sensors::get(b);
        if (!entry)
            return group == "SENSOR_STATUS" ? Metric{std::string("UNAVAILABLE")} : null_out;
        const auto& [sensor, sample] = *entry;
        if (group == "SENSOR_LABEL") {
            return {sample.status == SampleStatus::unverified
                        ? sensor.label + " [UNVERIFIED]"
                        : sensor.label};
        }
        if (group == "SENSOR_STATUS")
            return {std::string(status_code(sample.status))};
        std::optional<double> value;
        std::string unit = sensor.unit;
        const bool include_unverified = cfg && cfg->get<bool>("include_unverified_sensors");
        if (group == "SENSOR") {
            if (sample.status == SampleStatus::valid) {
                value = sample.value;
            } else if (include_unverified && sample.status == SampleStatus::unverified) {
                value = sample.value;
                unit = sensor.unit.empty() ? "[UNVERIFIED]" : sensor.unit + " [UNVERIFIED]";
            }
        }
        else if (group == "SENSOR_MIN")
            value = sample.minimum;
        else if (group == "SENSOR_MAX")
            value = sample.maximum;
        else if (group == "SENSOR_AVG")
            value = sample.average;
        if (value && std::isfinite(*value) &&
            std::abs(*value) <= std::numeric_limits<float>::max())
            return {static_cast<float>(*value), std::move(unit)};
        return null_out;
    }

    if (std::strcmp(a, "GLOBAL") == 0) {
        const std::string key = to_uppercase(b);
        const auto native = process_info.get(key, pid);
        if (native.handled) {
            if (native.value)
                return {*native.value};
            return null_out;
        }
        if (const char* command = Exec::value_command(key)) {
            std::string resolved_command = command;
            replace_all(resolved_command, "{pid}", std::to_string(pid));

            auto [valid, text] = exec.get(resolved_command);
            if (valid)
                return {std::move(text)};

            return null_out;
        }
    }

    size_t gpu_index = 0;
    if (std::strcmp(b, "NAME") != 0 && parse_gpu_index(a, gpu_index)) {
        auto available_gpus = gpus.available();
        if (gpu_index < available_gpus.size())
            available_gpus[gpu_index]->request_polling();
    }

    std::lock_guard<std::mutex> lock(m);

    if (auto client = client_gpu_metrics.find(pid); client != client_gpu_metrics.end()) {
        if (auto group = client->second.find(a); group != client->second.end()) {
            if (auto metric = group->second.find(b); metric != group->second.end())
                return metric->second;
        }
    }

    const auto* outer = &metrics;
    std::string str = std::to_string(pid);
    if (std::strcmp(a, "GLOBAL") == 0 && pid > 0) {
        a = str.c_str();
        outer = &client_metrics;
    }

    if (auto itA = outer->find(a); itA != outer->end()) {
        auto& inner = itA->second;
        if (auto itB = inner.find(b); itB != inner.end())
            return itB->second;
    }

    // Missing/unknown metric query falls through to null_out
    return null_out;
}

void Metrics::populate_tables(const std::vector<std::shared_ptr<Client>>& clients)
{
    if (!cfg->hud)
        return;

    HudConfig local;
    {
        std::shared_lock lock(cfg->m);
        local = *cfg->hud;
    }
    const auto aliases = cfg->get_aliases();
    const auto pos_preset = cfg->configured_hud_position();

    for (const auto& client : clients) {
        Renderer* renderer = nullptr;
        {
            std::lock_guard lock(client->m);
            renderer = client->renderer.get();
        }

        if (!renderer)
            continue;

        HudConfig out;
        out.font = cfg->get<std::string>("font");
        out.use_position_preset = pos_preset.has_value();
        out.position_preset = pos_preset.value_or(HudPosition::TopLeft);
        out.offset_x = static_cast<float>(cfg->get<double>("offset_x"));
        out.offset_y = static_cast<float>(cfg->get<double>("offset_y"));
        out.margin_x = static_cast<float>(cfg->get<double>("margin_x"));
        out.margin_y = static_cast<float>(cfg->get<double>("margin_y"));
        out.windows.clear();
        out.windows.reserve(local.windows.size());

        for (auto& window : local.windows) {
            HudWindow out_window;
            out_window.background = window.background;
            out_window.position = window.position;
            assign_values(&window.table, client->pid, &out_window.table, aliases);
            out.windows.push_back(std::move(out_window));
        }

        renderer->set_hud(std::move(out));
    }
}

void Metrics::assign_values(hudTable* t, pid_t pid, hudTable* render_table,
                            const std::unordered_map<std::string, std::string>& aliases) {
    render_table->rows.clear();
    render_table->font = t->font;
    render_table->cols = t->cols;
    render_table->padding = t->padding;
    render_table->font_size = cfg->get<int>("font_size");
    render_table->col_gap = t->col_gap;
    render_table->row_gap = t->row_gap;
    render_table->debug_cell_boxes = t->debug_cell_boxes;
    render_table->trim_background = t->trim_background;
    render_table->rows.reserve(t->rows.size());
    for (auto& row : t->rows) {
        std::vector<MaybeCell> parsed_row;
        parsed_row.reserve(t->cols);
        for (auto& cell : row) {
            TextCell out {};
            if (!cell.has_value()) {
                parsed_row.push_back(std::nullopt);
                continue;
            }

            Cell& c = *cell;
            if (std::holds_alternative<TextCell>(c)) {
                auto& tc = std::get<TextCell>(c);
                out.vec = color.get(tc.color);
                out.text = tc.text;
                out.style = tc.style;
                apply_alias(out.text, nullptr, aliases);
                wrap_text(out.text, out.style.wrap);
                truncate_text(out.text, out.style.truncate);

                parsed_row.push_back(std::move(out));
                continue;
            }

            if (const auto* fc = std::get_if<FormatCell>(&c)) {
                std::vector<Metric> values;
                for (const auto& ref : fc->values)
                    values.push_back(get(ref.a.c_str(), ref.b.c_str(), pid));
                out = format_metrics(*fc, values);
                out.vec = color.get(fc->color);
                wrap_text(out.text, out.style.wrap);
                parsed_row.push_back(std::move(out));
                continue;
            }

            if (std::holds_alternative<ValueCell>(c)) {
                auto& vc = std::get<ValueCell>(c);
                out.vec = color.get(vc.color);
                out.style = vc.style;
                float value = 0;
                int i_value = 0;
                Metric metric = get(vc.ref.a.c_str(), vc.ref.b.c_str(), pid);
                if (!metric.val) {
                    if (vc.unit_override)
                        out.unit = vc.unit;
                    parsed_row.push_back(std::move(out));
                    continue;
                }

                if (metric.val && std::holds_alternative<std::string>(*metric.val)) {
                    out.text = std::get<std::string>(*metric.val);
                    apply_alias(out.text, &vc.ref, aliases);
                    wrap_text(out.text, out.style.wrap);
                    truncate_text(out.text, out.style.truncate);
                }

                if (metric.val && std::holds_alternative<float>(*metric.val)) {
                    value = std::get<float>(*metric.val);
                    if (std::isfinite(value)) {
                        if (vc.unit_override)
                            out.unit = vc.unit;
                        else
                            out.unit = metric.unit;

                        format_into(out.text, "%.*f", vc.precision, value);
                    }
                }

                if (metric.val && std::holds_alternative<int>(*metric.val)) {
                    i_value = std::get<int>(*metric.val);
                    if (vc.unit_override)
                        out.unit = vc.unit;
                    else
                        out.unit = metric.unit;

                    format_into(out.text, "%i", i_value);
                }

                if (metric.val && std::holds_alternative<uint64_t>(*metric.val)) {
                    const uint64_t u_value = std::get<uint64_t>(*metric.val);

                    if (vc.unit_override)
                        out.unit = vc.unit;
                    else
                        out.unit = metric.unit;

                    out.text = std::to_string(u_value);
                }
                parsed_row.push_back(std::move(out));
                continue;
            }

            if (std::holds_alternative<GraphCell>(c)) {
                auto& gc = std::get<GraphCell>(c);
                out.style = gc.style;
                out.graph_style = gc.graph_style;
                out.graph_style.line_color = color.get(gc.color);
                Metric metric = get(gc.ref.a.c_str(), gc.ref.b.c_str(), pid);
                if (metric.val && std::holds_alternative<std::vector<float>>(*metric.val))
                    out.data = std::get<std::vector<float>>(*metric.val);

                parsed_row.push_back(std::move(out));
                continue;
            }

            if (std::holds_alternative<ProgressCell>(c)) {
                auto& pc = std::get<ProgressCell>(c);

                auto metric_float = [&](const MetricRef& ref, float fallback,
                                        std::string* unit = nullptr,
                                        bool* found = nullptr) -> float {
                    Metric metric = get(ref.a.c_str(), ref.b.c_str(), pid);
                    if (!metric.val) {
                        if (found)
                            *found = false;
                        return fallback;
                    }

                    if (unit && unit->empty())
                        *unit = metric.unit;

                    if (std::holds_alternative<float>(*metric.val)) {
                        const float v = std::get<float>(*metric.val);
                        if (!std::isfinite(v)) {
                            if (found)
                                *found = false;
                            return fallback;
                        }
                        if (found)
                            *found = true;
                        return v;
                    }

                    if (std::holds_alternative<int>(*metric.val)) {
                        if (found)
                            *found = true;
                        return static_cast<float>(std::get<int>(*metric.val));
                    }

                    if (std::holds_alternative<uint64_t>(*metric.val)) {
                        if (found)
                            *found = true;
                        return static_cast<float>(std::get<uint64_t>(*metric.val));
                    }
                    if (found)
                        *found = false;
                    return fallback;
                };

                auto resolve_bound = [&](const ProgressBound& bound, float fallback) -> float {
                    if (std::holds_alternative<float>(bound))
                        return std::get<float>(bound);

                    return metric_float(std::get<MetricRef>(bound), fallback);
                };

                ProgressCell progress = pc;
                progress.unit = pc.unit;
                bool has_val = false;
                progress.value = metric_float(pc.ref, 0.0f,
                    pc.unit_override ? nullptr : &progress.unit, &has_val);
                progress.has_value = has_val;
                progress.min_value = resolve_bound(pc.min, 0.0f);
                progress.max_value = resolve_bound(pc.max, 100.0f);
                if (!has_val)
                    progress.value = progress.min_value;
                progress.vec = color.get(pc.color);
                progress.background_vec = color.get(pc.background_color);

                if (!pc.text.empty()) {
                    auto formatted = [&](float value) {
                        std::string out;
                        format_into(out, "%.*f", pc.precision, value);
                        return out;
                    };

                    const float range = progress.max_value - progress.min_value;
                    const float normalized = range == 0.0f ? 0.0f : (progress.value - progress.min_value) / range;
                    const std::string min = formatted(progress.min_value);
                    const std::string max = formatted(progress.max_value);
                    const std::string reserve_value = progress.unit == "%" ? "100" : (min.size() > max.size() ? min : max);
                    const std::string reserve_percent = "100";

                    auto render_text = [&](const std::string& value_text, const std::string& percent_text) {
                        std::string text = pc.text;
                        replace_all(text, "{value}", value_text);
                        replace_all(text, "{min}", min);
                        replace_all(text, "{max}", max);
                        replace_all(text, "{percent}", percent_text);
                        return text;
                    };

                    if (has_val) {
                        const std::string value = formatted(progress.value);
                        const std::string percent = formatted(normalized * 100.0f);
                        progress.text = render_text(left_pad(value, reserve_value.size()), left_pad(percent, reserve_percent.size()));
                    } else {
                        progress.text.clear();
                    }
                    progress.layout_text = render_text(reserve_value, reserve_percent);
                }

                parsed_row.push_back(Cell{std::move(progress)});
                continue;
            }

            if (std::holds_alternative<ExecCell>(c)) {
                auto& ec = std::get<ExecCell>(c);
                auto [valid, text] = exec.get(ec.command);
                out.vec = color.get(ec.color);
                if (valid) {
                    out.text = std::move(text);
                    apply_alias(out.text, nullptr, aliases);
                    wrap_text(out.text, ec.style.wrap);
                    truncate_text(out.text, ec.style.truncate);
                }
                out.unit = ec.unit;
                out.style = ec.style;

                parsed_row.push_back(std::move(out));
                continue;
            }

            if (std::holds_alternative<TableCell>(c)) {
                auto& tc = std::get<TableCell>(c);
                if (!tc.table)
                    continue;

                TableCell out_table;
                out_table.table = std::make_shared<hudTable>();
                out_table.style = tc.style;
                assign_values(tc.table.get(), pid, out_table.table.get(), aliases);
                parsed_row.push_back(Cell{std::move(out_table)});
                continue;
            }

        }
        for (auto& cell : parsed_row) {
            if (!cell)
                continue;
            if (auto* text = std::get_if<TextCell>(&*cell);
                text && !text->style.value_reserve_override &&
                (text->unit == "%" || text->unit == "W" || text->unit == "GiB"))
                text->style.value_reserve = 3;
            std::visit([&](auto& value) {
                if (!value.style.background_color.empty())
                    value.style.background_vec = color.get(value.style.background_color);
                if (value.style.separator)
                    value.style.separator_vec = color.get(value.style.separator_color);
            }, *cell);
        }
        render_table->rows.push_back(std::move(parsed_row));
    }
}

void Metrics::format_into(std::string& dst, const char* fmt, ...) const {
    va_list ap;
    va_start(ap, fmt);

    va_list ap2;
    va_copy(ap2, ap);
    int n = std::vsnprintf(nullptr, 0, fmt, ap2);
    va_end(ap2);

    if (n < 0) {
        dst.clear();
        va_end(ap);
        return;
    }

    dst.resize(static_cast<size_t>(n) + 1);
    std::vsnprintf(dst.data(), static_cast<size_t>(n) + 1, fmt, ap);
    dst.resize(static_cast<size_t>(n));

    va_end(ap);
}

std::string Metrics::engine_name(const std::string& engine)  {
    if (engine == "DXVK")       return "DXVK";
    if (engine == "vkd3d")      return "VKD3D";
    if (engine == "mesa zink")  return "ZINK";
    if (engine == "Damavand")   return "DAMAVAND";
    if (engine == "Feral3D")    return "Feral3D";
    if (engine == "OpenGL")     return "OpenGL";
    if (engine == "WINED3D")    return "WINED3D";
    return "VULKAN";
}
