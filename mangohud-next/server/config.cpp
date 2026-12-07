#include <yaml-cpp/yaml.h>
#include <string_view>
#include <unordered_map>
#include <cctype>
#include <cstdint>
#include <cmath>
#include <spdlog/spdlog.h>
#include <filesystem>

#include "config.h"
#include "common/table_structs.h"
#include "string_utils.h"
#include "IconsForkAwesome.h"
#include "icon_lookup.h"

static constexpr const char* default_cell_color = "FFFFFFFF";
static constexpr const char* default_progress_background_color = "303030FF";

static bool validate_table(const YAML::Node& table) {
    if (!table) {
        SPDLOG_DEBUG("table missing");
        return false;
    }

    const auto rows = table["rows"];
    if (!rows) {
        SPDLOG_ERROR("invalid config: rows missing");
        return false;
    }
    if (!rows.IsSequence()) {
        SPDLOG_ERROR("rows is not a list");
        return false;
    }

    if (const auto padding = table["padding"]) {
        try {
            const float value = padding.as<float>();
            if (!std::isfinite(value) || value < 0.0f) {
                SPDLOG_ERROR("table padding must be a finite non-negative number");
                return false;
            }
        } catch (const YAML::BadConversion&) {
            SPDLOG_ERROR("table padding must be a number");
            return false;
        }
    }

    if (const auto trim_background = table["trim_background"]) {
        try {
            trim_background.as<bool>();
        } catch (const YAML::BadConversion&) {
            SPDLOG_ERROR("table trim_background must be a boolean");
            return false;
        }
    }

    if (const auto font = table["font"]; font && !font.IsScalar()) {
        SPDLOG_ERROR("table font must be a string");
        return false;
    }

    const auto cols = table["cols"];
    if (cols && !cols.IsScalar()) {
        SPDLOG_ERROR("cols must be a scalar integer");
        return false;
    }

    for (const auto& row : rows) {
        if (!row.IsSequence()) {
            SPDLOG_ERROR("row is not a list");
            return false;
        }
        for (const auto& cell : row) {
            if (cell.IsNull()) continue;
            if (!cell.IsMap()) {
                SPDLOG_ERROR("cell must be null or a map/object");
                return false;
            }
            if (cell["table"] && !validate_table(cell["table"]))
                return false;
        }
    }

    return true;
}

static bool validate_yaml(const YAML::Node& doc) {
    const auto hud = doc["hud"];
    if (hud) {
        const auto windows = hud["windows"];
        if (!windows) {
            SPDLOG_ERROR("invalid config: hud.windows missing");
            return false;
        }
        if (!windows.IsSequence()) {
            SPDLOG_ERROR("hud.windows is not a list");
            return false;
        }
        if (windows.size() == 0) {
            SPDLOG_ERROR("hud.windows must contain at least one window");
            return false;
        }

        for (const auto& window : windows) {
            if (!window.IsMap()) {
                SPDLOG_ERROR("hud window is not a map/object");
                return false;
            }
            const auto background = window["background"];
            if (background && !background.IsScalar()) {
                SPDLOG_ERROR("hud window background must be a boolean");
                return false;
            }
            if (background) {
                try {
                    background.as<bool>();
                } catch (const YAML::BadConversion&) {
                    SPDLOG_ERROR("hud window background must be a boolean");
                    return false;
                }
            }
            const auto position = window["position"];
            if (position) {
                if (!position.IsSequence() || position.size() != 2) {
                    SPDLOG_ERROR("hud window position must be a two-item list");
                    return false;
                }
                try {
                    position[0].as<float>();
                    position[1].as<float>();
                } catch (const YAML::BadConversion&) {
                    SPDLOG_ERROR("hud window position must contain numbers");
                    return false;
                }
            }
            if (!validate_table(window["table"]))
                return false;
        }

        return true;
    }

    return validate_table(doc["hud_table"]);
}

static MetricRef parse_value(const YAML::Node& v) {
    if (!v) throw std::runtime_error("missing value");

    if (v.IsScalar())
        return { "GLOBAL", v.as<std::string>() };

    if (v.IsSequence()) {
        if (v.size() == 2)
            return { v[0].as<std::string>(), v[1].as<std::string>() };

        if (v.size() == 3)
            return { v[0].as<std::string>() + std::to_string(v[1].as<int>()),
                     v[2].as<std::string>() };
    }

    throw std::runtime_error("value must be scalar or sequence");
}

static ProgressBound parse_progress_bound(const YAML::Node& v, float fallback) {
    if (!v)
        return fallback;

    if (v.IsScalar()) {
        try {
            return v.as<float>();
        } catch (const YAML::BadConversion&) {
            return parse_value(v);
        }
    }

    return parse_value(v);
}

static void parse_unit(const YAML::Node& cell, std::string& unit, bool& unit_override) {
    const YAML::Node value = cell["unit"];
    if (!value)
        return;

    if (value.IsScalar() && value.Tag() != "!") {
        try {
            if (value.as<bool>()) {
                unit_override = false;
                unit.clear();
            } else {
                unit_override = true;
                unit.clear();
            }
            return;
        } catch (const YAML::BadConversion&) {
        }
    }

    unit = value.as<std::string>();
    unit_override = true;
}

static CellAlign parse_cell_align(const YAML::Node& cell) {
    if (!cell["align"])
        return CellAlign::Default;

    std::string align = cell["align"].as<std::string>();
    if (align == "left")
        return CellAlign::Left;

    if (align == "center")
        return CellAlign::Center;

    if (align == "right")
        return CellAlign::Right;

    SPDLOG_ERROR("invalid cell align '{}': expected left, center, or right", align);
    return CellAlign::Default;
}

static CellStyle parse_cell_style(const YAML::Node& cell) {
    CellStyle style;
    if (cell["padding"]) {
        style.padding = cell["padding"].as<float>();
        if (!std::isfinite(style.padding) || style.padding < 0.0f)
            throw std::runtime_error("cell padding must be a finite non-negative number");
    }
    if (const auto separator = cell["separator"]) {
        if (!separator.IsScalar())
            throw std::runtime_error("separator must be a boolean or string");
        if (separator.Tag() == "!" || !YAML::convert<bool>::decode(separator, style.separator))
            style.separator_text = separator.as<std::string>();
    }
    if (cell["separator_color"])
        style.separator_color = cell["separator_color"].as<std::string>();
    if (cell["separator_thickness"])
        style.separator_thickness = std::max(1.0f, cell["separator_thickness"].as<float>());

    if (cell["background_color"])
        style.background_color = cell["background_color"].as<std::string>();

    if (cell["font_size"])
        style.font_size = cell["font_size"].as<float>();

    if (cell["font_scale"])
        style.font_scale = cell["font_scale"].as<float>();

    if (cell["colspan"])
        style.colspan = std::max(1, cell["colspan"].as<int>());

    if (cell["truncate"])
        style.truncate = std::max(0, cell["truncate"].as<int>());

    if (cell["wrap"])
        style.wrap = std::max(0, cell["wrap"].as<int>());

    if (cell["value_reserve"] && (cell["value"] || cell["format"])) {
        style.value_reserve = std::max(0, cell["value_reserve"].as<int>());
        style.value_reserve_override = true;
    }

    style.align = parse_cell_align(cell);

    return style;
}

static void append_colspan_placeholders(std::vector<MaybeCell>& row, const CellStyle& style) {
    for (int i = 1; i < style.colspan; i++)
        row.push_back(std::nullopt);
}

static bool parse_table_node(hudTable& table, YAML::Node table_node, int font_size) {
    YAML::Node rows = table_node["rows"];
    table.rows.clear();
    table.font_size = font_size;
    table.font = table_node["font"] ? table_node["font"].as<std::string>() : std::string();
    std::size_t cols = 0;
    for (auto row : rows) {
        std::vector<MaybeCell> parsed_row;

        for (auto cell : row) {
            if (cell.IsNull()) {
                parsed_row.push_back(std::nullopt);
                continue;
            }

            if (cell["progress"]) {
                ProgressCell pc;
                pc.ref = parse_value(cell["progress"]);
                pc.min = parse_progress_bound(cell["min"], 0.0f);
                pc.max = parse_progress_bound(cell["max"], 100.0f);
                parse_unit(cell, pc.unit, pc.unit_override);
                pc.text = cell["text"] ? cell["text"].as<std::string>() : std::string();
                pc.color = cell["color"] ? cell["color"].as<std::string>() : default_cell_color;
                pc.background_color = cell["background_color"] ? cell["background_color"].as<std::string>() : default_progress_background_color;
                if (cell["precision"])
                    try_stoi(pc.precision, cell["precision"].as<std::string>());
                pc.style = parse_cell_style(cell);

                parsed_row.push_back(Cell{pc});
                append_colspan_placeholders(parsed_row, pc.style);
                continue;
            }

            if (cell["format"]) {
                FormatCell fc;
                fc.format = cell["format"].as<std::string>();
                if (cell["unit"])
                    fc.unit = cell["unit"].as<std::string>();
                if (!cell["values"] || !cell["values"].IsSequence())
                    throw std::runtime_error("format cell values must be a list of metric references");
                for (const auto& value : cell["values"])
                    fc.values.push_back(parse_value(value));
                fc.color = cell["color"] ? cell["color"].as<std::string>() : default_cell_color;
                fc.style = parse_cell_style(cell);

                parsed_row.push_back(Cell{fc});
                append_colspan_placeholders(parsed_row, fc.style);
                continue;
            }

            if (cell["text"]) {
                TextCell tc;
                tc.text = cell["text"].as<std::string>();
                tc.color = cell["color"] ? cell["color"].as<std::string>() : default_cell_color;
                tc.style = parse_cell_style(cell);

                parsed_row.push_back(Cell{tc});
                append_colspan_placeholders(parsed_row, tc.style);
                continue;
            };

            if (cell["value"]) {
                ValueCell vc;
                vc.ref = parse_value(cell["value"]);
                parse_unit(cell, vc.unit, vc.unit_override);
                vc.color = cell["color"] ? cell["color"].as<std::string>() : default_cell_color;
                if (cell["precision"])
                    try_stoi(vc.precision, cell["precision"].as<std::string>());
                vc.style = parse_cell_style(cell);

                parsed_row.push_back(Cell{vc});
                append_colspan_placeholders(parsed_row, vc.style);
                continue;
            }

            if (cell["graph"]) {
                GraphCell gc;
                gc.ref = parse_value(cell["graph"]);
                auto read_graph_number = [&](const char* key, float fallback, float low, float high) {
                    if (!cell[key])
                        return fallback;
                    const float value = cell[key].as<float>();
                    if (!std::isfinite(value) || value < low || value > high)
                        throw std::runtime_error(std::string("invalid graph ") + key);
                    return value;
                };
                auto& graph = gc.graph_style;
                graph.width = read_graph_number("width", graph.width, 1, 4096);
                graph.height = read_graph_number("height", graph.height, 1, 4096);
                graph.min = read_graph_number("min", graph.min, -1.0e9f, 1.0e9f);
                graph.max = read_graph_number("max", graph.max, -1.0e9f, 1.0e9f);
                graph.line_width = read_graph_number("line_width", graph.line_width, 0.1f, 32);
                if (graph.min >= graph.max)
                    throw std::runtime_error("graph min must be less than max");
                if (cell["color"])
                    gc.color = cell["color"].as<std::string>();
                gc.style = parse_cell_style(cell);
                parsed_row.push_back(Cell{gc});
                append_colspan_placeholders(parsed_row, gc.style);
                continue;
            }

            if (cell["exec"]) {
                ExecCell ec;
                ec.command = cell["exec"].as<std::string>();
                ec.unit = cell["unit"] ? cell["unit"].as<std::string>() : std::string();
                ec.color = cell["color"] ? cell["color"].as<std::string>() : default_cell_color;
                ec.style = parse_cell_style(cell);

                parsed_row.push_back(Cell{ec});
                append_colspan_placeholders(parsed_row, ec.style);
                continue;
            }

            if (cell["table"]) {
                TableCell tc;
                tc.table = std::make_shared<hudTable>();
                tc.style = parse_cell_style(cell);
                parse_table_node(*tc.table, cell["table"], font_size);
                parsed_row.push_back(Cell{tc});
                append_colspan_placeholders(parsed_row, tc.style);
                continue;
            }

            if (cell["icon"]) {
                const std::string icon_name = cell["icon"].as<std::string>();
                const std::string_view icon = lookup_icon(icon_name);
                TextCell ic;
                if (!icon.empty()) {
                    ic.text = std::string(icon);
                    ic.color = cell["color"] ? cell["color"].as<std::string>() : default_cell_color;
                    ic.style = parse_cell_style(cell);
                    parsed_row.push_back(Cell{ic});
                    append_colspan_placeholders(parsed_row, ic.style);
                    continue;
                } else {
                    SPDLOG_WARN("unknown icon name '{}'", icon_name);
                }
            }
        }

        cols = std::max(cols, parsed_row.size());
        table.rows.push_back(parsed_row);
    }

    table.cols = cols;
    table.padding = table_node["padding"] ? table_node["padding"].as<float>() : 0.0f;
    if (table_node["col_gap"])
        table.col_gap = std::max(0.0f, table_node["col_gap"].as<float>());
    if (table_node["row_gap"])
        table.row_gap = table_node["row_gap"].as<float>();
    if (table_node["debug_cell_boxes"])
        table.debug_cell_boxes = table_node["debug_cell_boxes"].as<bool>();
    if (table_node["trim_background"])
        table.trim_background = table_node["trim_background"].as<bool>();
    return true;
}

std::optional<HudPosition> parse_hud_position_name(std::string_view text) {
    if (text.empty() || text == "auto" || text == "custom")
        return std::nullopt;
    std::string norm;
    norm.reserve(text.size());
    for (char ch : text) {
        if (ch == '_' || ch == ' ')
            norm.push_back('-');
        else
            norm.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    if (norm == "top-left") return HudPosition::TopLeft;
    if (norm == "top-center" || norm == "top-middle") return HudPosition::TopCenter;
    if (norm == "top-right") return HudPosition::TopRight;
    if (norm == "middle-left") return HudPosition::MiddleLeft;
    if (norm == "middle-right") return HudPosition::MiddleRight;
    if (norm == "bottom-left") return HudPosition::BottomLeft;
    if (norm == "bottom-center" || norm == "bottom-middle") return HudPosition::BottomCenter;
    if (norm == "bottom-right") return HudPosition::BottomRight;
    return std::nullopt;
}

const char* hud_position_to_string(HudPosition pos) {
    switch (pos) {
    case HudPosition::TopLeft: return "top-left";
    case HudPosition::TopCenter: return "top-center";
    case HudPosition::TopRight: return "top-right";
    case HudPosition::MiddleLeft: return "middle-left";
    case HudPosition::MiddleRight: return "middle-right";
    case HudPosition::BottomLeft: return "bottom-left";
    case HudPosition::BottomCenter: return "bottom-center";
    case HudPosition::BottomRight: return "bottom-right";
    case HudPosition::Count: break;
    }
    return "top-left";
}

std::optional<HudPosition> Config::configured_hud_position() const {
    return parse_hud_position_name(get<std::string>("hud_position"));
}

std::string Config::cycle_hud_position() {
    std::lock_guard lock(m);
    const auto it = options_.find("hud_position");
    std::string cur;
    if (it != options_.end()) {
        if (const auto* s = std::get_if<std::string>(&it->second))
            cur = *s;
    }
    const auto parsed = parse_hud_position_name(cur);
    const uint32_t next_idx = parsed
        ? (static_cast<uint32_t>(*parsed) + 1) % static_cast<uint32_t>(HudPosition::Count)
        : static_cast<uint32_t>(HudPosition::TopCenter);
    const std::string next_name = hud_position_to_string(static_cast<HudPosition>(next_idx));
    options_["hud_position"] = next_name;
    return next_name;
}

std::vector<std::pair<std::string, std::string>> Config::get_hotkeys() const {
    std::shared_lock lock(m);
    std::vector<std::pair<std::string, std::string>> out;
    static constexpr std::array<std::pair<const char*, const char*>, 8> keys = {{
        {"toggle_hud", "hotkey_toggle_hud"},
        {"toggle_hud_position", "hotkey_toggle_hud_position"},
        {"toggle_logging", "hotkey_toggle_logging"},
        {"reset_stats", "hotkey_reset_stats"},
        {"reset_sensor_metrics", "hotkey_reset_sensor_metrics"},
        {"reset_fps_metrics", "hotkey_reset_fps_metrics"},
        {"pause_stats", "hotkey_pause_stats"},
        {"reload_cfg", "hotkey_reload_cfg"},
    }};
    out.reserve(keys.size());
    for (const auto& [action, opt_key] : keys) {
        std::string val;
        if (const auto it = options_.find(opt_key); it != options_.end()) {
            if (const auto* s = std::get_if<std::string>(&it->second))
                val = *s;
        }
        out.emplace_back(action, std::move(val));
    }
    return out;
}

std::optional<std::string> Config::set_option(std::string_view key, const std::string& text) {
    if (const auto alias_it = option_aliases_.find(key); alias_it != option_aliases_.end())
        key = alias_it->second;

    const auto spec = possible_.find(key);
    if (spec == possible_.end())
        return "unknown option: " + std::string(key);
    // TODO: Apply blacklist changes to running clients.
    if (key == "output") {
        // TODO: Support changing output mode for existing client surfaces.
        return "output cannot be changed at runtime (yet)";
    }
    if (key == "hud_position" && !text.empty() && text != "auto" && text != "custom" &&
        !parse_hud_position_name(text)) {
        return "invalid hud_position '" + text +
               "' (expected top-left, top-center, top-right, middle-left, middle-right, bottom-left, bottom-center, bottom-right, or auto)";
    }

    std::optional<Value> value;
    try {
        const auto node = spec->second.type == String ? YAML::Node(text) : YAML::Load(text);
        value = to_value(spec->second, node);
    } catch (const YAML::Exception&) {
        return "invalid value for option: " + std::string(key);
    }
    if (!value)
        return "invalid value for option: " + std::string(key);

    {
        std::lock_guard lock(m);
        if (key == "no_display")
            hide_hud.store(std::get<bool>(*value));
        options_[std::string(key)] = std::move(*value);
    }
    return std::nullopt;
}

bool Config::parse_table_yaml(HudConfig& hud, YAML::Node doc) {
    const int font_size = get<int>("font_size");
    std::lock_guard lock(m);
    hud.windows.clear();
    const auto hud_node = doc["hud"];
    if (hud_node) {
        for (const auto& window_node : hud_node["windows"]) {
            HudWindow window;
            if (window_node["background"])
                window.background = window_node["background"].as<bool>();
            if (window_node["position"])
                window.position = {window_node["position"][0].as<float>(), window_node["position"][1].as<float>()};
            parse_table_node(window.table, window_node["table"], font_size);
            hud.windows.push_back(std::move(window));
        }
        if (hud.windows.empty())
            hud.windows.emplace_back();

        return true;
    }

    hud.windows.emplace_back();
    return parse_table_node(hud.default_window().table, doc["hud_table"], font_size);
}

void Config::parse_table(std::string file) {
    std::error_code ec;
    auto load_default = [&]() -> void {
        try {
            YAML::Node def = YAML::Load(std::string{HudYaml});
            parse_table_yaml(*hud, def);
        } catch (const YAML::Exception& e) {
            SPDLOG_ERROR("YAML error while loading default HUD config: {}", e.what());
            return;
        } catch (const std::exception& e) {
            SPDLOG_ERROR("Error while loading default HUD config: {}", e.what());
            return;
        } catch (...) {
            SPDLOG_ERROR("Unknown error while loading default HUD config");
            return;
        }
    };

    try {
        if (!std::filesystem::exists(file, ec)) {
            SPDLOG_DEBUG("Config file doesn't exist, falling back to default");
            update(YAML::Node());
            load_default();
            return;
        }

        YAML::Node doc = YAML::LoadFile(file);
        update(doc["options"]);

        if (!validate_yaml(doc)) {
            SPDLOG_ERROR("HUD config validation failed: {}", file);
            SPDLOG_DEBUG("Falling back to default config");
            load_default();
            return;
        }

        parse_table_yaml(*hud, doc);
        return;

    } catch (const YAML::BadFile& e) {
        SPDLOG_ERROR("{} {}", e.what(), file);
    } catch (const YAML::ParserException& e) {
        SPDLOG_ERROR("{} in {}", e.what(), file);
    } catch (const YAML::Exception& e) {
        SPDLOG_ERROR("YAML error while parsing HUD table from {}: {}", file, e.what());
    } catch (const std::exception& e) {
        SPDLOG_ERROR("Error while parsing HUD table from {}: {}", file, e.what());
    } catch (...) {
        SPDLOG_ERROR("Unknown error while parsing HUD table from {}", file);
    }

    SPDLOG_DEBUG("Falling back to default config");
    load_default();
}
