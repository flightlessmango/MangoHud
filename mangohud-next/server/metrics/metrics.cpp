#include "metrics.h"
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

static constexpr size_t MAX_METRIC_HISTORY = 120;

static void record_metric_history(
    const MetricTable& source,
    MetricHistoryTable& history,
    std::chrono::steady_clock::time_point timestamp)
{
    for (const auto& [group, metric_table] : source) {
        for (const auto& [name, metric] : metric_table) {
            if (!metric.val)
                continue;

            double value;

            if (const auto* v = std::get_if<int>(&*metric.val))
                value = *v;
            else if (const auto* v = std::get_if<uint64_t>(&*metric.val))
                value = static_cast<double>(*v);
            else if (const auto* v = std::get_if<float>(&*metric.val))
                value = *v;
            else
                continue;

            auto& samples = history[group][name];

            samples.push_back({timestamp, value});

            if (samples.size() > MAX_METRIC_HISTORY)
                samples.pop_front();
        }
    }
}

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

static std::string metric_history_to_json(const MetricHistoryTable::mapped_type& history) {
    std::string out = "{";
    bool first = true;

    for (const auto& [key, samples] : history) {
        if (!first)
            out.push_back(',');
        first = false;

        append_json_string(out, key);
        out += R"(:{"timestamps_ms":[)";

            if (!samples.empty()) {
                const auto origin = samples.front().timestamp;

                for (size_t i = 0; i < samples.size(); ++i) {
                    if (i)
                        out.push_back(',');

                    const auto elapsed =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        samples[i].timestamp - origin).count();

                        append_json_value(out, elapsed);
                }
            }

            out += R"(],"values":[)";

            for (size_t i = 0; i < samples.size(); ++i) {
                if (i)
                    out.push_back(',');

                append_json_value(out, samples[i].value);
            }

            out += "]}";
        }

        out.push_back('}');
        return out;
}

Metrics::Metrics(IPCServer& ipc, std::shared_ptr<Config> cfg_, CPU& cpu_)
: cfg(cfg_), ipc(ipc), cpu(cpu_) {
    client_thread     = std::thread(&Metrics::update_client, this);
    pthread_setname_np(client_thread.native_handle(), "update_client");
    thread            = std::thread(&Metrics::update, this);
    pthread_setname_np(thread.native_handle(), "update_metrics");
}

void Metrics::add_client_pid(pid_t pid) {
    for (const auto& gpu : gpus.available())
        gpu->add_pid(pid);
}

void Metrics::update() {
    while (!stop.load()) {
        MetricTable new_metrics;
        std::unordered_map<pid_t, MetricTable> new_gpu_metrics;
        const auto clients = snapshot(ipc.clients, ipc.clients_mtx);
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
            new_metrics[gpu_index]["VRAM_TEMP"] = {gpu_metrics.memory_temp, "°C"};
            new_metrics[gpu_index]["TEMP"] = {gpu_metrics.temperature, "°C"};
            new_metrics[gpu_index]["JUNCTION_TEMP"] = {gpu_metrics.junction_temperature, "°C"};
            new_metrics[gpu_index]["CORE_CLOCK"] = {gpu_metrics.core_clock, "MHz"};
            new_metrics[gpu_index]["VOLTAGE"] = {gpu_metrics.voltage, "mV"};
            new_metrics[gpu_index]["POWER"] = {(int)gpu_metrics.power_usage, "W"};
            new_metrics[gpu_index]["POWER_LIMIT"] = {(int)gpu_metrics.power_limit, "W"};
            new_metrics[gpu_index]["FAN_SPEED"] = {gpu_metrics.fan_speed, gpu_metrics.fan_rpm ? "RPM" : "%"};

            for (const auto& client : clients) {
                const auto process = gpu->get_process_metrics(client->pid);
                auto& process_metrics = new_gpu_metrics[client->pid][gpu_index];
                process_metrics["PROCESS_LOAD"] = {process.load, "%"};
                process_metrics["PROCESS_VRAM_USED"] = {process.vram_used, "GiB"};
                process_metrics["PROCESS_GTT_USED"] = {process.gtt_used, "GiB"};
            }
        }

        cpu.set_custom_temp_sensor(cfg->get<std::string>("cpu_sensor"));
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

        if (auto ram_temp = get_ram_temp())
            new_metrics["RAM"]["TEMP"] = {*ram_temp, "°C"};

        {
            std::lock_guard lock(m);

            const auto timestamp = std::chrono::steady_clock::now();

            record_metric_history(new_metrics, metrics_history, timestamp);

            for (const auto& [pid, gpu_metrics] : new_gpu_metrics) {
                record_metric_history(
                    gpu_metrics,
                    client_gpu_metrics_history[pid],
                    timestamp);
            }

            // Remove history belonging to processes no longer reporting GPU metrics.
            for (auto it = client_gpu_metrics_history.begin();
                 it != client_gpu_metrics_history.end();) {
                if (new_gpu_metrics.find(it->first) == new_gpu_metrics.end())
                    it = client_gpu_metrics_history.erase(it);
                else
                    ++it;
                 }

                 new_metrics.swap(metrics);
                new_gpu_metrics.swap(client_gpu_metrics);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

void Metrics::update_client() {
    while (!stop.load()) {
        MetricTable new_metrics;
        std::vector<std::shared_ptr<Client>> clients;
        {
            std::lock_guard clients_lock(ipc.clients_mtx);
            clients = ipc.clients;
        }

        for (const auto& client : clients) {
            auto& metrics = new_metrics[std::to_string(client->pid)];
            std::lock_guard lock(client->m);

            auto& frame_stats = client->stats_for(SampleType::Frame);
            auto& refresh_stats = client->stats_for(SampleType::Refresh);
            auto& app_stats = client->stats_for(SampleType::App);
            auto& hud_stats = client->stats_for(SampleType::Hud);

            metrics["ENGINE_NAME"] = {engine_name(client->pEngineName)};
            metrics["VULKAN_DRIVER"] = {client->vulkanDriver};
            metrics["HDR"] = {client->hdr.status()};
            metrics["ANTI_LAG"] = {client->anti_lag_status == 1 ? "ON" : "OFF"};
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
        }

        {
            std::lock_guard lock(m);

            const auto timestamp = std::chrono::steady_clock::now();

            if (last_client_history_sample.time_since_epoch().count() == 0 ||
                timestamp - last_client_history_sample >= std::chrono::milliseconds(500)) {

                record_metric_history(
                    new_metrics,
                    client_metrics_history,
                    timestamp);

                last_client_history_sample = timestamp;
                }

                // Remove history belonging to clients no longer reporting metrics.
                for (auto it = client_metrics_history.begin();
                     it != client_metrics_history.end();) {
                    if (new_metrics.find(it->first) == new_metrics.end())
                        it = client_metrics_history.erase(it);
                    else
                        ++it;
                     }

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

        if (auto history_group = metrics_history.find(group);
            history_group != metrics_history.end()) {
            out += ",\"history\":";
        out += metric_history_to_json(history_group->second);
            }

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

    if (std::strcmp(a, "GLOBAL") == 0) {
        if (const char* command = Exec::value_command(to_uppercase(b))) {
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

MetricHistory Metrics::get_history(const char* a, const char* b, const pid_t pid)
{
    if (!a || !b) {
        SPDLOG_ERROR("Metric history query with null key a={} b={}",
                     (const void*)a, (const void*)b);
        return {};
    }

    std::lock_guard<std::mutex> lock(m);

    // Per-process GPU metrics take precedence over other sources.
    if (auto client = client_gpu_metrics.find(pid);
        client != client_gpu_metrics.end()) {
        if (auto group = client->second.find(a);
            group != client->second.end()) {
            if (group->second.find(b) != group->second.end()) {
                auto history = client_gpu_metrics_history.find(pid);
                if (history == client_gpu_metrics_history.end())
                    return {};

                auto history_group = history->second.find(a);
                if (history_group == history->second.end())
                    return {};

                auto metric = history_group->second.find(b);
                return metric != history_group->second.end()
                ? metric->second
                : MetricHistory{};
            }
            }
        }

        // GLOBAL references with a PID resolve to that client's metrics.
        if (std::strcmp(a, "GLOBAL") == 0 && pid > 0) {
            const auto group_name = std::to_string(pid);

            auto client = client_metrics.find(group_name);
            if (client == client_metrics.end() ||
                client->second.find(b) == client->second.end())
                return {};

            auto history_group = client_metrics_history.find(group_name);
            if (history_group == client_metrics_history.end())
                return {};

            auto metric = history_group->second.find(b);
            return metric != history_group->second.end()
            ? metric->second
            : MetricHistory{};
        }

        // Otherwise resolve against system metrics.
        auto current_group = metrics.find(a);
        if (current_group == metrics.end() ||
            current_group->second.find(b) == current_group->second.end())
            return {};

        auto history_group = metrics_history.find(a);
        if (history_group == metrics_history.end())
            return {};

    auto metric = history_group->second.find(b);
    return metric != history_group->second.end()
    ? metric->second
    : MetricHistory{};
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
        // Resolve a dedicated graph row separately from ordinary cells.
        if (row.graph) {
            GraphCell graph = *row.graph;

            if (!graph.series.empty()) {
                // First collect the history for every configured series.
                std::vector<MetricHistory> histories(graph.series.size());

                std::optional<std::chrono::steady_clock::time_point> origin;

                for (std::size_t i = 0; i < graph.series.size(); ++i) {
                    auto& series = graph.series[i];

                    if (!series.color.empty())
                        series.vec = color.get(series.color);

                    histories[i] = get_history(
                        series.ref.a.c_str(),
                                               series.ref.b.c_str(),
                                               pid);

                    if (!histories[i].empty()) {
                        const auto first = histories[i].front().timestamp;

                        if (!origin || first < *origin)
                            origin = first;
                    }
                }

                // Resolve samples using one shared time origin.
                if (origin) {
                    for (std::size_t i = 0; i < graph.series.size(); ++i) {
                        auto& series = graph.series[i];

                        const auto& history = histories[i];

                        series.data.reserve(history.size());
                        series.timestamps.reserve(history.size());

                        for (const auto& sample : history) {
                            series.data.push_back(
                                static_cast<float>(sample.value));

                            const auto elapsed =
                            std::chrono::duration<float, std::milli>(
                                sample.timestamp - *origin).count();

                                series.timestamps.push_back(elapsed);
                        }
                    }
                }
            } else {
                // Existing single-series resolution.
                Metric metric = get(
                    graph.ref.a.c_str(), graph.ref.b.c_str(), pid);

                // Existing vector-based metrics, such as FRAMETIMES.
                if (metric.val &&
                    std::holds_alternative<std::vector<float>>(*metric.val)) {
                    graph.data = std::get<std::vector<float>>(*metric.val);
                    } else {
                        // Historical scalar metrics.
                        MetricHistory history = get_history(
                            graph.ref.a.c_str(), graph.ref.b.c_str(), pid);

                        if (!history.empty()) {
                            const auto origin = history.front().timestamp;

                            graph.data.reserve(history.size());
                            graph.timestamps.reserve(history.size());

                            for (const auto& sample : history) {
                                graph.data.push_back(
                                    static_cast<float>(sample.value));

                                const auto elapsed =
                                std::chrono::duration<float, std::milli>(
                                    sample.timestamp - origin).count();

                                    graph.timestamps.push_back(elapsed);
                            }
                        }
                    }
            }

            render_table->rows.push_back(HudTableRow{
                .cells = {},
                .graph = std::move(graph),
            });
            continue;
        }

        std::vector<MaybeCell> parsed_row;
        parsed_row.reserve(t->cols);

        for (auto& cell : row.cells) {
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
                out.graph_min = gc.min;
                out.graph_max = gc.max;

                Metric metric = get(gc.ref.a.c_str(), gc.ref.b.c_str(), pid);

                // Existing vector-based metrics, such as FRAMETIMES.
                if (metric.val && std::holds_alternative<std::vector<float>>(*metric.val)) {
                    out.data = std::get<std::vector<float>>(*metric.val);
                } else {
                    // Historical scalar metrics.
                    MetricHistory history = get_history(
                        gc.ref.a.c_str(), gc.ref.b.c_str(), pid);

                    if (!history.empty()) {
                        const auto origin = history.front().timestamp;

                        out.data.reserve(history.size());
                        out.timestamps.reserve(history.size());

                        for (const auto& sample : history) {
                            out.data.push_back(static_cast<float>(sample.value));

                            const auto elapsed =
                            std::chrono::duration<float, std::milli>(
                                sample.timestamp - origin).count();

                                out.timestamps.push_back(elapsed);
                        }
                    }
                }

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
        render_table->rows.push_back(HudTableRow{
            .cells = std::move(parsed_row),
                                     .graph = std::nullopt,
        });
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
