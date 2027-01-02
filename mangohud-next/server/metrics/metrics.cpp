#include "metrics.h"
#include "memory.hpp"
#include <variant>
#include <type_traits>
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

Metrics::Metrics(IPCServer& ipc, std::shared_ptr<Config> cfg_, CPU& cpu_) : cfg(cfg_), ipc(ipc), cpu(cpu_) {
    client_thread     = std::thread(&Metrics::update_client, this);
    pthread_setname_np(client_thread.native_handle(), "update_client");
    thread            = std::thread(&Metrics::update, this);
    pthread_setname_np(thread.native_handle(), "update_metrics");
}

void Metrics::add_client_pid(pid_t pid) {
    for (const auto& gpu : gpus.available())
        gpu->add_pid(pid);
}

using MetricGroup = MetricTable::mapped_type;

static void populate_gpu_metrics(MetricGroup& group, const std::string& name,
                                 const std::optional<gpu_metrics_system_t>& sample) {
    group["NAME"] = {name};
    if (!sample)
        return;

    const auto& gpu_metrics = *sample;
    group["LOAD"] = {gpu_metrics.load, "%"};
    group["VRAM_USED"] = {gpu_metrics.vram_used, "GiB"};
    group["GTT_USED"] = {gpu_metrics.gtt_used, "GiB"};
    group["VRAM_TOTAL"] = {gpu_metrics.memory_total, "GiB"};
    group["VRAM_CLOCK"] = {gpu_metrics.memory_clock, "MHz"};
    group["VRAM_TEMP"] = {gpu_metrics.memory_temp, "°C"};
    group["TEMP"] = {gpu_metrics.temperature, "°C"};
    group["JUNCTION_TEMP"] = {gpu_metrics.junction_temperature, "°C"};
    group["CORE_CLOCK"] = {gpu_metrics.core_clock, "MHz"};
    group["VOLTAGE"] = {gpu_metrics.voltage, "mV"};
    group["POWER"] = {gpu_metrics.power_usage, "W"};
    group["POWER_LIMIT"] = {gpu_metrics.power_limit, "W"};
    group["FAN_SPEED"] = {gpu_metrics.fan_speed, gpu_metrics.fan_rpm ? "RPM" : "%"};
}

static void populate_process_metrics(MetricGroup& group, const gpu_metrics_process_t& process) {
    group["PROCESS_LOAD"] = {process.load, "%"};
    group["PROCESS_VRAM_USED"] = {process.vram_used, "GiB"};
    group["PROCESS_GTT_USED"] = {process.gtt_used, "GiB"};
}

static void populate_cpu_metrics(MetricTable& table, const cpu_info_t& cpu_metrics,
                                 const std::vector<core_info_t>& cores) {
    auto& group = table["CPU"];
    group["LOAD"] = {cpu_metrics.load, "%"};
    group["FREQ"] = {cpu_metrics.frequency, "MHz"};
    group["TEMP"] = {cpu_metrics.temp, "°C"};
    group["POWER"] = {(int)cpu_metrics.power, "W"};
    group["UNCORE_POWER"] = {(int)cpu_metrics.uncore_power, "W"};

    const auto max_core = std::max_element(
        cores.begin(), cores.end(),
        [](const auto& a, const auto& b) { return a.load < b.load; });
    if (max_core != cores.end())
        group["MAX_LOAD"] = {max_core->load, "%"};

    for (size_t i = 0; i < cores.size(); i++) {
        auto& core = table["CPU" + std::to_string(i)];
        core["LOAD"] = {cores[i].load, "%"};
        core["FREQ"] = {cores[i].frequency, "MHz"};
    }
}

static void populate_ram_metrics(MetricGroup& group, const RamInfo& ram,
                                 std::optional<int> temperature) {
    group["TOTAL"] = {ram.total, "GiB"};
    group["USED"] = {ram.used, "GiB"};
    group["SWAP_USED"] = {ram.swap_used, "GiB"};
    if (temperature)
        group["TEMP"] = {*temperature, "°C"};
}

void Metrics::populate_client_metrics(MetricGroup& metrics, Client& client) {
    auto& frame_stats = client.stats_for(SampleType::Frame);
    auto& refresh_stats = client.stats_for(SampleType::Refresh);
    auto& app_stats = client.stats_for(SampleType::App);
    auto& hud_stats = client.stats_for(SampleType::Hud);

    metrics["ENGINE_NAME"] = {engine_name(client.pEngineName)};
    metrics["VULKAN_DRIVER"] = {client.vulkanDriver};
    metrics["HDR"] = {client.hdr.status()};
    metrics["ANTI_LAG"] = {client.anti_lag_status == 1 ? "ON" : "OFF"};
    metrics["FOCUSED"] = {client.focused() ? "true" : "false"};
    metrics["FOCUSED_SEATS"] = {join_strings(client.focused_seats, ",")};
    if (client.resolutionWidth && client.resolutionHeight)
        metrics["RESOLUTION"] = {std::to_string(client.resolutionWidth) + "x" + std::to_string(client.resolutionHeight)};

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
    metrics["FRAMETIMES"] = {frame_stats.frametimes_copy(), "ms"};
    metrics["REFRESH_FRAMETIMES"] = {refresh_stats.frametimes_copy(), "ms"};
    metrics["APP_FRAMETIMES"] = {app_stats.frametimes_copy(), "ms"};
    metrics["HUD_FRAMETIMES"] = {hud_stats.frametimes_copy(), "ms"};
    metrics["FRAME_COUNT"] = {frame_stats.frame_count()};
}

static constexpr const char* cpu_name_key = "CPU_NAME";

const MetricCatalog& Metrics::metric_catalog() {
    static const MetricCatalog catalog = [] {
        MetricTable system, client;
        populate_gpu_metrics(system["GPU"], {}, gpu_metrics_system_t{});
        system["GPU"]["FAN_SPEED"].unit.clear();
        populate_cpu_metrics(system, {}, {core_info_t{}});
        system["CPU_CORE"] = std::move(system.at("CPU0"));
        system.erase("CPU0");
        populate_ram_metrics(system["RAM"], {}, 0);
        system["GLOBAL"][cpu_name_key] = {std::string{}};

        Client dummy(0, nullptr, nullptr, nullptr);
        dummy.resolutionWidth = dummy.resolutionHeight = 1;
        populate_client_metrics(client["GLOBAL"], dummy);
        populate_process_metrics(client["GPU"], {});
        for (const auto& [key, command] : Exec::value_commands()) {
            auto& scope = std::string_view(command).find("{pid}") == std::string_view::npos
                ? system : client;
            scope["GLOBAL"][std::string(key)] = {std::string{}};
        }

        const auto make_schema = [](MetricTable& table) {
            MetricSchema schema;
            for (auto& [group_name, group] : table) {
                auto& definitions = schema[group_name];
                for (auto& [key, metric] : group) {
                    const auto type = [](const auto& value) -> std::string_view {
                        using T = std::decay_t<decltype(value)>;
                        if constexpr (std::is_same_v<T, int>)
                            return "int";
                        else if constexpr (std::is_same_v<T, uint64_t>)
                            return "uint64";
                        else if constexpr (std::is_same_v<T, float>)
                            return "float";
                        else if constexpr (std::is_same_v<T, std::vector<float>>)
                            return "float[]";
                        else {
                            static_assert(std::is_same_v<T, std::string>);
                            return "string";
                        }
                    };
                    definitions.emplace(key, MetricDefinition{
                        metric.val ? std::visit(type, *metric.val) : "unknown",
                        std::move(metric.unit)});
                }
            }
            return schema;
        };
        return MetricCatalog{make_schema(system), make_schema(client)};
    }();
    return catalog;
}

bool Metrics::is_known_metric(const MetricRef& ref) {
    const auto& catalog = metric_catalog();
    std::string group = ref.a;
    size_t gpu_index;
    if (group == "GPU_ACTIVE" || parse_gpu_index(group.c_str(), gpu_index)) {
        group = "GPU";
    } else if (group.starts_with("CPU") && group.size() > 3 &&
               (group.size() == 4 || group[3] != '0') &&
               std::all_of(group.begin() + 3, group.end(), [](char c) {
                   return c >= '0' && c <= '9';
               })) {
        group = "CPU_CORE";
    } else if (group == "GPU" || group == "CPU_CORE") {
        return false;
    }

    const auto contains = [&](const MetricSchema& table) {
        const auto it = table.find(group);
        return it != table.end() && it->second.contains(ref.b);
    };
    if (contains(catalog.system) || contains(catalog.client))
        return true;
    if (group != "GLOBAL")
        return false;
    const auto key = to_uppercase(ref.b);
    return key == cpu_name_key || Exec::value_command(key) != nullptr;
}

const std::string& Metrics::metrics_json_catalog() {
    const auto scope_json = [](const MetricSchema& scope) {
        std::string result = "{";
        bool first = true;
        for (const auto& [name, group] : scope) {
            if (!first)
                result += ',';
            first = false;
            append_json_string(result, name);
            result += ":{";
            bool first_metric = true;
            for (const auto& [key, metric] : group) {
                if (!first_metric)
                    result += ',';
                first_metric = false;
                append_json_string(result, key);
                result += R"(:{"value":null,"type":)";
                append_json_string(result, metric.type);
                if (!metric.unit.empty()) {
                    result += R"(,"unit":)";
                    append_json_string(result, metric.unit);
                }
                result += '}';
            }
            result += '}';
        }
        result += '}';
        return result;
    };
    const auto& catalog = metric_catalog();
    static const std::string json =
        "{\"system\":" + scope_json(catalog.system) + ",\"client\":" + scope_json(catalog.client) + '}';
    return json;
}

void Metrics::update() {
    while (!stop.load()) {
        MetricTable new_metrics;
        std::unordered_map<pid_t, MetricTable> new_gpu_metrics;
        const auto clients = snapshot(ipc.clients, ipc.clients_mtx);
        const auto now = std::chrono::steady_clock::now();
        for (const auto& [i, gpu] : enumerate(gpus.available())) {
            const std::string gpu_index = "GPU" + std::to_string(i);
            gpu->stop_polling_if_idle(now, std::chrono::seconds(3));
            std::optional<gpu_metrics_system_t> sample;
            if (gpu->polling_active())
                sample = gpu->get_system_metrics();
            populate_gpu_metrics(new_metrics[gpu_index], gpu->name, sample);
            if (!sample)
                continue;

            for (const auto& client : clients)
                populate_process_metrics(new_gpu_metrics[client->pid][gpu_index],
                                         gpu->get_process_metrics(client->pid));
        }

        cpu.set_custom_temp_sensor(cfg->get<std::string>("cpu_sensor"));
        cpu.poll();
        populate_cpu_metrics(new_metrics, cpu.get_info(), cpu.get_core_info());

        populate_ram_metrics(new_metrics["RAM"], get_ram_info(), get_ram_temp());

        for (const auto& client : clients) {
            auto& process_metrics = new_gpu_metrics[client->pid]["RAM"];
            for (auto& [k, v] : get_process_memory(client->pid))
                process_metrics["PROCESS_" + to_uppercase(k)] = {v, "GiB"};
        }

        {
            std::lock_guard lock(m);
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

            populate_client_metrics(metrics, *client);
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
    std::shared_lock lock(m);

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
    for (const auto& gpu : gpus.available())
        gpu->request_process_vram();

    std::shared_lock lock(m);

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

Metric Metrics::get(const MetricRef& ref, const Client& client)
{
    auto group = ref.a == "GPU_ACTIVE" ? client.active_gpu() : ref.a;

    if (group == "GLOBAL") {
        const auto key = to_uppercase(ref.b);
        if (key == cpu_name_key)
            return {cpu.get_name()};
        if (const char* command = Exec::value_command(key)) {
            std::string resolved_command = command;
            replace_all(resolved_command, "{pid}", std::to_string(client.pid));

            auto [valid, text] = exec.get(resolved_command);
            if (valid)
                return {std::move(text)};

            return {};
        }
    }

    size_t gpu_index = 0;
    if (parse_gpu_index(group.c_str(), gpu_index)) {
        auto available_gpus = gpus.available();
        if (gpu_index < available_gpus.size()) {
            if (ref.b == "NAME")
                return {available_gpus[gpu_index]->name};
            if (ref.b == "PROCESS_VRAM_USED")
                available_gpus[gpu_index]->request_process_vram();
            available_gpus[gpu_index]->request_polling();
        }
    }

    std::shared_lock lock(m);

    if (auto process = client_gpu_metrics.find(client.pid); process != client_gpu_metrics.end()) {
        if (auto gpu = process->second.find(group); gpu != process->second.end()) {
            if (auto metric = gpu->second.find(ref.b); metric != gpu->second.end())
                return metric->second;
        }
    }

    const auto* outer = &metrics;
    if (group == "GLOBAL" && client.pid > 0) {
        group = std::to_string(client.pid);
        outer = &client_metrics;
    }

    if (auto itA = outer->find(group); itA != outer->end()) {
        auto& inner = itA->second;
        if (auto itB = inner.find(ref.b); itB != inner.end())
            return itB->second;
    }

    // TODO Add ram temp
    // SPDLOG_ERROR("Metric does not exist {} {}", group, ref.b);
    return {};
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
            assign_values(&window.table, *client, &out_window.table);
            out.windows.push_back(std::move(out_window));
        }

        renderer->set_hud(std::move(out));
    }
}

void Metrics::assign_values(hudTable* t, const Client& client, hudTable* render_table) {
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
                    values.push_back(get(ref, client));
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
                Metric metric = get(vc.ref, client);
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
                std::vector<float> data;
                out.style = gc.style;
                Metric metric = get(gc.ref, client);
                if (metric.val && std::holds_alternative<std::vector<float>>(*metric.val))
                    out.data = std::get<std::vector<float>>(*metric.val);

                parsed_row.push_back(std::move(out));
                continue;
            }

            if (std::holds_alternative<ProgressCell>(c)) {
                auto& pc = std::get<ProgressCell>(c);

                auto metric_float = [&](const MetricRef& ref, float fallback, std::string* unit = nullptr) -> float {
                    Metric metric = get(ref, client);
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
                assign_values(tc.table.get(), client, out_table.table.get());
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
                if (value.style.border.any())
                    value.style.border_vec = color.get(value.style.border_color);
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
