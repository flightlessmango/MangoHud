#pragma once
#include <string>
#include <optional>
#include <mutex>
#include <shared_mutex>
#include <variant>
#include <vector>
#include <unordered_set>
#include <inttypes.h>
#include <charconv>
#include <cmath>
#include <memory>
#include <yaml-cpp/yaml.h>
#include <unordered_map>
#include <string>
#include <string_view>
#include <variant>
#include <stdexcept>
#include <spdlog/spdlog.h>
#include "common/table_structs.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <sys/stat.h>
#include "process_filter.h"

#ifdef Bool
#undef Bool
#endif

struct configSig {
    bool exists = false;
    std::int64_t size = 0;
    std::int64_t sec  = 0;
    std::int64_t nsec = 0;
};

inline std::string get_config_dir() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME")) {
        if (*xdg) return std::string(xdg);
    }
    if (const char* home = std::getenv("HOME")) {
        if (*home) return std::string(home) + "/.config";
    }
    throw std::runtime_error("Cannot determine config directory (no XDG_CONFIG_HOME or HOME)");
}

std::optional<HudPosition> parse_hud_position_name(std::string_view text);
const char* hud_position_to_string(HudPosition pos);

class Config {
public:
    mutable std::shared_mutex m;
    std::shared_ptr<HudConfig> hud;
    std::atomic<bool> hide_hud{false};

    Config() {
        config_path = get_config_dir() + "/MangoHud/MangoHud.yml";
        hud = std::make_shared<HudConfig>();
        for (const auto& [key, spec] : possible_)
            options_.emplace(std::string(key), spec.val);
    }

    bool inited = false;

    void update(YAML::Node doc) {
        {
            std::lock_guard lock(m);
            for (const auto& [key, spec] : possible_)
                options_[std::string(key)] = spec.val;
            aliases_.clear();

            load_yaml(doc);
            hide_hud.store(std::get<bool>(options_.at("no_display")));
            inited = true;
        }
    }

    template <class T>
    T get(std::string_view key) const
    {
        std::shared_lock lock(m);
        const auto it = options_.find(std::string(key));
        if (it != options_.end()) {
            if (const T* value = std::get_if<T>(&it->second))
                return *value;
            SPDLOG_ERROR("type mismatch for key: {}", key);
        } else {
            SPDLOG_ERROR("missing key: {}", key);
        }

        if (const auto spec = possible_.find(key); spec != possible_.end())
            if (const T* value = std::get_if<T>(&spec->second.val))
                return *value;
        return T{};
    }

    std::unordered_map<std::string, std::string> get_aliases() const
    {
        std::shared_lock lock(m);
        return aliases_;
    }

    bool is_blacklisted(std::string_view name) const
    {
        mangohud_filter::ProcessIdentity id;
        id.proc_name = std::string(name);
        id.host_exe = std::string(name);
        mangohud_filter::FilterOptions opts;
        opts.blacklist = get<std::vector<std::string>>("blacklist");
        opts.allowlist = get<std::vector<std::string>>("allowlist");
        opts.allowlist_only = get<bool>("allowlist_only");
        opts.desktop_blacklist = get<bool>("desktop_blacklist");
        return mangohud_filter::evaluate_process_filter(id, opts).disabled;
    }

    void load_yaml(const YAML::Node& root)
    {
        if (!root || !root.IsMap()) {
            SPDLOG_DEBUG("config root must be a map");
            inited = true;
            return;
        }

        for (const auto& [key_sv, spec] : possible_)
        {
            YAML::Node n = root[std::string(key_sv)];
            if (!n)
                continue;

            try {
                auto value = to_value(spec, n);
                if (value)
                    options_[std::string(key_sv)] = std::move(*value);
            } catch (const YAML::BadConversion&) {
                SPDLOG_ERROR("bad conversion for key: {}", key_sv);
            }
        }

        // Accept Classic-compatible alias option names when primary key is absent
        for (const auto& [alias_sv, target_sv] : option_aliases_) {
            if (root[std::string(target_sv)])
                continue;
            YAML::Node n = root[std::string(alias_sv)];
            if (!n)
                continue;
            const auto spec_it = possible_.find(target_sv);
            if (spec_it == possible_.end())
                continue;
            try {
                auto value = to_value(spec_it->second, n);
                if (value)
                    options_[std::string(target_sv)] = std::move(*value);
            } catch (const YAML::BadConversion&) {
                SPDLOG_ERROR("bad conversion for alias key: {}", alias_sv);
            }
        }

        if (const auto aliases_node = root["aliases"]; aliases_node && aliases_node.IsMap()) {
            for (const auto& kv : aliases_node) {
                try {
                    if (kv.first.IsScalar() && kv.second.IsScalar()) {
                        const auto k = kv.first.as<std::string>();
                        const auto v = kv.second.as<std::string>();
                        if (!k.empty())
                            aliases_[k] = v;
                    }
                } catch (const YAML::BadConversion&) {
                    SPDLOG_ERROR("bad conversion in aliases map");
                }
            }
        }
    }

    bool maybe_reload_config() {
        if (config_path.empty())
            return false;

        configSig now;
        read_sig(config_path.c_str(), now);
        if (!inited || sig_changed(prev_sig, now)) {
            prev_sig = now;
            parse_table(config_path);
            return true;
        }

        return false;
    }

    bool force_reload_config() {
        if (config_path.empty())
            return false;
        configSig now;
        read_sig(config_path.c_str(), now);
        prev_sig = now;
        parse_table(config_path);
        return now.exists;
    }

    int bump_reset_token(std::string_view key) {
        std::lock_guard lock(m);
        auto it = options_.find(std::string(key));
        if (it == options_.end())
            return 0;
        if (auto* cur = std::get_if<int>(&it->second)) {
            ++(*cur);
            return *cur;
        }
        return 0;
    }

    std::string cycle_hud_position();
    std::optional<HudPosition> configured_hud_position() const;
    std::vector<std::pair<std::string, std::string>> get_hotkeys() const;

    std::optional<std::string> set_option(std::string_view key, const std::string& text);
    void parse_table(std::string);
    bool parse_table_yaml(HudConfig& hud, YAML::Node doc);

private:
    static inline constexpr std::array default_blacklist = {
        std::string_view{"gamescope"},
    };

    static std::optional<std::vector<std::string>> parse_process_blacklist(const YAML::Node& node)
    {
        if (!node.IsSequence()) {
            SPDLOG_ERROR("blacklist must be a sequence of executable names");
            return std::nullopt;
        }
        std::vector<std::string> names;
        for (const auto& entry : node) {
            std::string name;
            if (!entry.IsScalar() || !YAML::convert<std::string>::decode(entry, name)
                || name.empty() || name.find('\n') != std::string::npos || name.find('\0') != std::string::npos) {
                SPDLOG_ERROR("blacklist entries must be nonempty executable names without newlines or NUL bytes");
                return std::nullopt;
            }
            names.push_back(std::move(name));
        }
        return names;
    }

    enum Type { Int, Double, Bool, String, StringList };
    using Value = std::variant<int, double, bool, std::string, std::vector<std::string>>;
    using ValueMap = std::unordered_map<std::string, Value>;
    std::string config_path;
    ValueMap options_;
    std::unordered_map<std::string, std::string> aliases_;
    configSig prev_sig {};

    struct Spec {
        Type type;
        Value val;
    };

    static inline const std::unordered_map<std::string_view, std::string_view> option_aliases_ = {
        {"toggle_hud", "hotkey_toggle_hud"},
        {"toggle_hud_position", "hotkey_toggle_hud_position"},
        {"toggle_logging", "hotkey_toggle_logging"},
        {"reset_stats", "hotkey_reset_stats"},
        {"reset_sensor_metrics", "hotkey_reset_sensor_metrics"},
        {"reset_fps_metrics", "hotkey_reset_fps_metrics"},
        {"pause_stats", "hotkey_pause_stats"},
        {"reload_cfg", "hotkey_reload_cfg"},
        {"position", "hud_position"},
        {"output_folder", "log_directory"},
    };

    static inline const std::unordered_map<std::string_view, Spec> possible_ = {
        {"allowlist", Spec{StringList, std::vector<std::string>{}}},
        {"allowlist_only", Spec{Bool, false}},
        {"blacklist", Spec{StringList, std::vector<std::string>{}}},
        {"desktop_blacklist", Spec{Bool, true}},
        {"font", Spec{String, std::string("default")}},
        {"font_size", Spec{Int, 24}},
        {"fps_limit", Spec{Double, 0.0}},
        {"hud_position", Spec{String, std::string{}}},
        {"offset_x", Spec{Double, 0.0}},
        {"offset_y", Spec{Double, 0.0}},
        {"margin_x", Spec{Double, 10.0}},
        {"margin_y", Spec{Double, 10.0}},
        {"include_unverified_sensors", Spec{Bool, false}},
        {"include_unverified_in_stats", Spec{Bool, false}},
        {"no_display", Spec{Bool, false}},
        {"output", Spec{String, std::string("app")}},
        {"remember_focus", Spec{Bool, false}},
        {"sensors", Spec{StringList, std::vector<std::string>{}}},
        {"sensor_diagnostics", Spec{Bool, false}},
        {"sensor_stats_paused", Spec{Bool, false}},
        {"sensor_stats_reset_token", Spec{Int, 0}},
        {"sensor_avg_window_ms", Spec{Int, 0}},
        {"benchmark", Spec{Bool, false}},
        {"benchmark_paused", Spec{Bool, false}},
        {"benchmark_reset_token", Spec{Int, 0}},
        {"statistics_reset_token", Spec{Int, 0}},
        {"log_directory", Spec{String, std::string{}}},
        {"log_hardware_csv", Spec{Bool, false}},
        {"log_frame_csv", Spec{Bool, false}},
        {"log_hardware_interval_ms", Spec{Int, 1000}},
        {"log_duration_s", Spec{Int, 0}},
        {"hotkey_toggle_hud", Spec{String, std::string("Shift_R+F12")}},
        {"hotkey_toggle_hud_position", Spec{String, std::string("Shift_R+F11")}},
        {"hotkey_toggle_logging", Spec{String, std::string("Ctrl+Shift+F12")}},
        {"hotkey_reset_stats", Spec{String, std::string("Ctrl+Shift+F11")}},
        {"hotkey_reset_sensor_metrics", Spec{String, std::string{}}},
        {"hotkey_reset_fps_metrics", Spec{String, std::string{}}},
        {"hotkey_pause_stats", Spec{String, std::string("Ctrl+Shift+F10")}},
        {"hotkey_reload_cfg", Spec{String, std::string{}}},
    };

    static std::optional<Value> to_value(const Spec& spec, const YAML::Node& n)
    {
        switch (spec.type)
        {
        case Int: {
            const int value = std::max(0, n.as<int>());
            return value == 0 ? spec.val : Value{value};
        }
        case Double: {
            const double value = n.as<double>();
            if (!std::isfinite(value)) {
                SPDLOG_ERROR("number must be finite");
                return std::nullopt;
            }
            const double normalized = std::max(0.0, value);
            return normalized == 0.0 ? spec.val : Value{normalized};
        }
        case Bool:
            if (n.IsScalar()) {
                const auto& value = n.Scalar();
                if (value == "true" || value == "1")
                    return true;
                if (value == "false" || value == "0")
                    return false;
            }
            SPDLOG_ERROR("boolean must be true, false, 0, or 1");
            return std::nullopt;
        case String:
            return n.as<std::string>();
        case StringList: {
            auto names = parse_process_blacklist(n);
            if (!names)
                return std::nullopt;
            return Value{std::move(*names)};
        }
        }
        SPDLOG_ERROR("unhandled config type: {}", static_cast<int>(spec.type));
        return std::nullopt;
    }

    bool sig_changed(const configSig& a, const configSig& b) {
        return a.exists != b.exists ||
            a.size   != b.size   ||
            a.sec    != b.sec    ||
            a.nsec   != b.nsec;
    }

    bool read_sig(const char* path, configSig& out) {
        struct stat st {};
        if (::stat(path, &st) == 0) {
            out.exists = true;
            out.size = static_cast<std::int64_t>(st.st_size);
            out.sec  = static_cast<std::int64_t>(st.st_mtim.tv_sec);
            out.nsec = static_cast<std::int64_t>(st.st_mtim.tv_nsec);
            return true;
        }

        if (errno == ENOENT || errno == ENOTDIR) {
            out = configSig{};
            return true;
        }

        out = configSig{};
        return false;
    }
};

inline constexpr std::string_view HudYaml = R"YAML(
hud_table:
  rows:
    - [ {text: GPU, color: "2e9762"},
        {value: [GPU, 0, LOAD]},
        {value: [GPU, 0, TEMP]}
    ]

    - [ null,
        {value: [GPU, 0, CORE_CLOCK]},
        {value: [GPU, 0, POWER]}
    ]

    - [ {text: CPU, color: "2e97cb"},
        {value: [CPU, LOAD]},
        {value: [CPU, TEMP]}
    ]

    - [ null,
        {value: [CPU, FREQ]},
        {value: [CPU, POWER]}
    ]

    - [ {text: VRAM, color: "ad64c1"},
        {value: [GPU, 0, VRAM_USED]},
        {value: [GPU, 0, VRAM_CLOCK]}
    ]

    - [ {text: RAM, color: "c26693"},
        {value: [RAM, USED]},
        {value: [RAM, TEMP]}
    ]

    - [ {value: ENGINE_NAME, color: "eb5b5b"},
        {value: FPS},
        {value: FRAMETIME}
    ]

    - [ {graph: FRAMETIMES, colspan: 3}]
)YAML";
