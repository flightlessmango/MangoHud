#include "metrics.h"
#include "sensor_catalog.h"
#include "frame_benchmark.h"
#include "statistics_csv.h"
#include <map>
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
        else if (const auto* value = std::get_if<float>(&*metric.val))
            args.push_back(*value);
        else if (const auto* value = std::get_if<std::string>(&*metric.val))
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

static void truncate_text(std::string& text, int max_chars) {
    if (max_chars <= 0 || text.size() <= static_cast<std::size_t>(max_chars))
        return;

    if (max_chars <= 3)
        text.resize(max_chars);
    else {
        text.resize(max_chars - 3);
        text += "...";
        return;
    }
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

void Metrics::update() {
    int prior_reset_token = 0;
    StatisticsCsv hardware_csv;
    std::chrono::steady_clock::time_point next_hardware_log{};
    while (!stop.load()) {
        const auto reset_token = cfg->get<int>("statistics_reset_token");
        if (reset_token != prior_reset_token) {
            hardware_sensors::reset_stats();
            prior_reset_token = reset_token;
        }
        const auto selected_sensors = cfg->get<std::vector<std::string>>("sensors");
        hardware_sensors::set_paused(cfg->get<bool>("sensor_stats_paused"));
        hardware_sensors::update(selected_sensors, cfg->get<bool>("sensor_diagnostics"),
                                 cfg->get<int>("sensor_avg_window_ms"));
        const auto clock = std::chrono::steady_clock::now();
        if (auto* out = hardware_csv.configure(cfg->get<bool>("log_hardware_csv"),
                cfg->get<std::string>("log_directory"), "hardware",
                "unix_ms,sensor_id,status,value,unit\n"); out && clock >= next_hardware_log) {
            next_hardware_log = clock + std::chrono::milliseconds(
                std::max(500, cfg->get<int>("log_hardware_interval_ms")));
            const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            for (const auto& selection : selected_sensors) {
                const auto id = hardware_sensors::parse_selection(selection).id;
                const auto entry = hardware_sensors::get(id);
                const auto status = entry ? entry->second.status : hardware_sensors::SampleStatus::missing;
                std::fputs(fmt::format("{},", time).c_str(), out);
                StatisticsCsv::field(out, id);
                std::fprintf(out, ",%s,", hardware_sensors::status_code(status));
                if (entry && status == hardware_sensors::SampleStatus::valid &&
                    std::isfinite(entry->second.value))
                    std::fputs(fmt::format("{}", entry->second.value).c_str(), out);
                std::fputc(',', out);
                if (entry)
                    StatisticsCsv::field(out, entry->first.unit);
                std::fputc('\n', out);
            }
            std::fflush(out);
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
            gpu->stop_polling_if_idle(now, std::chrono::seconds(3));
            if (!gpu->polling_active())
                continue;

            auto gpu_metrics = gpu->get_system_metrics();
            new_metrics[gpu_index]["LOAD"] = {gpu_metrics.load, "%"};
            new_metrics[gpu_index]["VRAM_USED"] = {gpu_metrics.vram_used, "GiB"};
            new_metrics[gpu_index]["GTT_USED"] = {gpu_metrics.gtt_used, "GiB"};
            new_metrics[gpu_index]["VRAM_TOTAL"] = {gpu_metrics.memory_total, "GiB"};
            new_metrics[gpu_index]["VRAM_CLOCK"] = {gpu_metrics.memory_clock, "MHz"};
            if (gpu_metrics.optional_readings & GPU_MEMORY_TEMP)
                new_metrics[gpu_index]["VRAM_TEMP"] = {gpu_metrics.memory_temp, "°C"};
            new_metrics[gpu_index]["TEMP"] = {gpu_metrics.temperature, "°C"};
            if (gpu_metrics.optional_readings & GPU_JUNCTION_TEMP)
                new_metrics[gpu_index]["JUNCTION_TEMP"] = {gpu_metrics.junction_temperature, "°C"};
            new_metrics[gpu_index]["CORE_CLOCK"] = {gpu_metrics.core_clock, "MHz"};
            new_metrics[gpu_index]["VOLTAGE"] = {gpu_metrics.voltage, "mV"};
            new_metrics[gpu_index]["POWER"] = {(int)gpu_metrics.power_usage, "W"};
            new_metrics[gpu_index]["POWER_LIMIT"] = {(int)gpu_metrics.power_limit, "W"};
            if (gpu_metrics.optional_readings & GPU_FAN_SPEED)
                new_metrics[gpu_index]["FAN_SPEED"] = {gpu_metrics.fan_speed, gpu_metrics.fan_rpm ? "RPM" : "%"};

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
        new_metrics["CPU"]["LOAD"] = {cpu_metrics.load, "%"};
        new_metrics["CPU"]["FREQ"] = {cpu_metrics.frequency, "MHz"};
        new_metrics["CPU"]["TEMP"] = {cpu_metrics.temp, "°C"};
        new_metrics["CPU"]["POWER"] = {(int)cpu_metrics.power, "W"};
        new_metrics["CPU"]["UNCORE_POWER"] = {(int)cpu_metrics.uncore_power, "W"};

        auto core_metrics = cpu.get_core_info();

        if (!core_metrics.empty()) {
            const auto max_core = std::max_element(
                core_metrics.begin(), core_metrics.end(),
                [](const auto& a, const auto& b) {
                    return a.load < b.load;
                }
            );

            new_metrics["CPU"]["MAX_LOAD"] = {max_core->load, "%"};
        }

        for (size_t i = 0; i < core_metrics.size(); i++) {
            const std::string core_index = "CPU" + std::to_string(i);

            new_metrics[core_index]["LOAD"] = {core_metrics[i].load, "%"};
            new_metrics[core_index]["FREQ"] = {core_metrics[i].frequency, "MHz"};
        }

        auto ram_metrics = get_ram_info();
        for (auto& [k, v] : ram_metrics)
            new_metrics["RAM"][to_uppercase(k)] = {v, "GiB"};

        {
            std::lock_guard lock(m);
            new_metrics.swap(metrics);
            new_gpu_metrics.swap(client_gpu_metrics);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

void Metrics::update_client() {
    struct ClientBenchmark {
        FrameBenchmark data;
        StatisticsCsv csv;
        bool needs_baseline = true;
    };
    std::map<std::weak_ptr<Client>, ClientBenchmark, std::owner_less<>> benchmarks;
    int prior_reset_token = 0;
    while (!stop.load()) {
        const bool benchmark_enabled = cfg->get<bool>("benchmark");
        const bool benchmark_paused = cfg->get<bool>("benchmark_paused");
        const bool log_frames = cfg->get<bool>("log_frame_csv");
        const auto log_directory = log_frames ? cfg->get<std::string>("log_directory") : std::string{};
        const auto reset_token = cfg->get<int>("statistics_reset_token");
        if (reset_token != prior_reset_token || !benchmark_enabled) {
            benchmarks.clear();
            prior_reset_token = reset_token;
        }
        std::erase_if(benchmarks, [](const auto& entry) { return entry.first.expired(); });
        MetricTable new_metrics;
        std::vector<std::shared_ptr<Client>> clients;
        {
            std::lock_guard clients_lock(ipc.clients_mtx);
            clients = ipc.clients;
        }

        for (const auto& client : clients) {
            auto& metrics = new_metrics[std::to_string(client->pid)];
            std::unique_lock lock(client->m);

            auto& frame_stats = client->stats_for(SampleType::Frame);
            auto& refresh_stats = client->stats_for(SampleType::Refresh);
            auto& app_stats = client->stats_for(SampleType::App);
            auto& hud_stats = client->stats_for(SampleType::Hud);

            metrics["ENGINE_NAME"] = {engine_name(client->pEngineName)};
            metrics["VULKAN_DRIVER"] = {client->vulkanDriver};
            metrics["HDR"] = {client->hdr.status()};
            metrics["FOCUSED"] = {client->focused() ? "true" : "false"};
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
            if (benchmark_enabled) {
                auto& bench = benchmarks[std::weak_ptr<Client>(client)];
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
                            if (log_frames && ms)
                                log_rows.emplace_back(frame, *ms);
                        }
                    }
                }
                const auto& summary = bench.data.snapshot();
                metrics["BENCHMARK_PAUSED"] = {std::string(benchmark_paused ? "true" : "false")};
                metrics["BENCHMARK_FRAMES"] = {summary.count};
                metrics["BENCHMARK_DURATION"] = {static_cast<float>(summary.total_ms / 1000), "s"};
                if (summary.count > 0) {
                    const auto mean = summary.total_ms / summary.count;
                    metrics["BENCHMARK_FPS_AVG"] = {static_cast<float>(1000 / mean), "FPS"};
                    metrics["BENCHMARK_FPS_MIN"] = {static_cast<float>(1000 / summary.max_ms), "FPS"};
                    metrics["BENCHMARK_FPS_MAX"] = {static_cast<float>(1000 / summary.min_ms), "FPS"};
                    metrics["BENCHMARK_FT_AVG"] = {static_cast<float>(mean), "ms"};
                    metrics["BENCHMARK_FT_MIN"] = {static_cast<float>(summary.min_ms), "ms"};
                    metrics["BENCHMARK_FT_MAX"] = {static_cast<float>(summary.max_ms), "ms"};
                    if (summary.low_1)
                        metrics["BENCHMARK_FPS_LOW_1"] = {static_cast<float>(*summary.low_1), "FPS"};
                    if (summary.low_01)
                        metrics["BENCHMARK_FPS_LOW_01"] = {static_cast<float>(*summary.low_01), "FPS"};
                }
                const auto pid = client->pid;
                lock.unlock();
                if (auto* out = bench.csv.configure(log_frames, log_directory,
                        "frames-" + std::to_string(pid), "monotonic_ns,sequence,frametime_ms,fps\n")) {
                    for (const auto& [frame, ms] : log_rows)
                        std::fputs(fmt::format("{},{},{},{}\n", frame.t_ns, frame.seq,
                                              ms, 1000 / ms).c_str(), out);
                }
            }
        }

        {
            std::lock_guard lock(m);
            new_metrics.swap(client_metrics);
        }
        populate_tables(clients);
        std::this_thread::sleep_for(std::chrono::milliseconds(7));
    }
}

std::string Metrics::system_json_snapshot() {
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
        if (group == "SENSOR_LABEL")
            return {sensor.label};
        if (group == "SENSOR_STATUS")
            return {std::string(status_code(sample.status))};
        std::optional<double> value;
        if (group == "SENSOR" && sample.status == SampleStatus::valid)
            value = sample.value;
        else if (group == "SENSOR_MIN")
            value = sample.minimum;
        else if (group == "SENSOR_MAX")
            value = sample.maximum;
        else if (group == "SENSOR_AVG")
            value = sample.average;
        if (value && std::isfinite(*value) &&
            std::abs(*value) <= std::numeric_limits<float>::max())
            return {static_cast<float>(*value), sensor.unit};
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

    // TODO Add ram temp
    // SPDLOG_ERROR("Metric does not exist {} {}", a, b);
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
        out.windows.clear();
        out.windows.reserve(local.windows.size());

        for (auto& window : local.windows) {
            HudWindow out_window;
            out_window.background = window.background;
            out_window.position = window.position;
            assign_values(&window.table, client->pid, &out_window.table);
            out.windows.push_back(std::move(out_window));
        }

        renderer->set_hud(std::move(out));
    }
}

void Metrics::assign_values(hudTable* t, pid_t pid, hudTable* render_table) {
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
                truncate_text(out.text, out.style.truncate);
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

                if (metric.val && std::holds_alternative<std::string>(*metric.val))
                    out.text = std::get<std::string>(*metric.val);

                if (metric.val && std::holds_alternative<float>(*metric.val)) {
                    value = std::get<float>(*metric.val);
                    if (vc.unit_override)
                        out.unit = vc.unit;
                    else
                        out.unit = metric.unit;

                    format_into(out.text, "%.*f", vc.precision, value);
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
                    const uint64_t i_value = std::get<uint64_t>(*metric.val);

                    if (vc.unit_override)
                        out.unit = vc.unit;
                    else
                        out.unit = metric.unit;

                    out.text = std::to_string(i_value);
                }
                truncate_text(out.text, out.style.truncate);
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

                auto metric_float = [&](const MetricRef& ref, float fallback, std::string* unit = nullptr) -> float {
                    Metric metric = get(ref.a.c_str(), ref.b.c_str(), pid);
                    if (!metric.val)
                        return fallback;

                    if (unit && unit->empty())
                        *unit = metric.unit;

                    if (std::holds_alternative<float>(*metric.val))
                        return std::get<float>(*metric.val);

                    if (std::holds_alternative<int>(*metric.val))
                        return static_cast<float>(std::get<int>(*metric.val));

                    if (std::holds_alternative<uint64_t>(*metric.val))
                        return static_cast<float>(std::get<uint64_t>(*metric.val));
                    return fallback;
                };

                auto resolve_bound = [&](const ProgressBound& bound, float fallback) -> float {
                    if (std::holds_alternative<float>(bound))
                        return std::get<float>(bound);

                    return metric_float(std::get<MetricRef>(bound), fallback);
                };

                ProgressCell progress = pc;
                progress.unit = pc.unit;
                progress.value = metric_float(pc.ref, 0.0f, pc.unit_override ? nullptr : &progress.unit);
                progress.min_value = resolve_bound(pc.min, 0.0f);
                progress.max_value = resolve_bound(pc.max, 100.0f);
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
                    const std::string value = formatted(progress.value);
                    const std::string min = formatted(progress.min_value);
                    const std::string max = formatted(progress.max_value);
                    const std::string percent = formatted(normalized * 100.0f);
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

                    progress.text = render_text(left_pad(value, reserve_value.size()), left_pad(percent, reserve_percent.size()));
                    progress.layout_text = render_text(reserve_value, reserve_percent);
                    truncate_text(progress.text, progress.style.truncate);
                    truncate_text(progress.layout_text, progress.style.truncate);
                }

                parsed_row.push_back(Cell{std::move(progress)});
                continue;
            }

            if (std::holds_alternative<ExecCell>(c)) {
                auto& ec = std::get<ExecCell>(c);
                auto [valid, text] = exec.get(ec.command);
                out.vec = color.get(ec.color);
                if (valid)
                    out.text = std::move(text);
                out.unit = ec.unit;
                out.style = ec.style;
                truncate_text(out.text, out.style.truncate);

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
                assign_values(tc.table.get(), pid, out_table.table.get());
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
