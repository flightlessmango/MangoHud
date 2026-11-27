#pragma once
#include <string>
#include <optional>
#include <variant>
#include <vector>
#include <unordered_set>
#include <inttypes.h>
#include <charconv>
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
#include <cmath>
#include <limits>
#include <mutex>
#include <sys/stat.h>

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

class Config {
public:
    std::mutex m;
    std::shared_ptr<HudConfig> hud;
    std::atomic<bool> hide_hud{false};
    // Set over D-Bus; NaN means no override, so the config file's fps_limit applies.
    std::atomic<double> fps_limit_override{std::numeric_limits<double>::quiet_NaN()};

    double fps_limit() {
        const double override_ = fps_limit_override.load();
        if (!std::isnan(override_))
            return override_;
        std::lock_guard lock(m);
        return get<double>("fps_limit");
    }

    Config() {
        config_path = get_config_dir() + "/MangoHud/MangoHud.yml";
        hud = std::make_shared<HudConfig>();
        for (const auto& [key, spec] : possible_)
            options_.emplace(std::string(key), spec.val);
    }

    bool inited = false;

    void update(YAML::Node doc) {
        std::lock_guard lock(m);
        for (const auto& [key, spec] : possible_)
            options_[std::string(key)] = spec.val;

        load_yaml(doc);
        hide_hud.store(get<bool>("no_display"));
        inited = true;
    }

    template <class T>
    const T& get(std::string_view key) const
    {
        const Value& v = raw(key);
        if (const T* p = std::get_if<T>(&v))
        {
            return *p;
        }

        SPDLOG_ERROR("type mismatch for key: {}", key);
        std::terminate();
    }

    bool is_blacklisted(std::string_view name) const
    {
        const auto& names = get<std::vector<std::string>>("blacklist");
        return std::find(default_blacklist.begin(), default_blacklist.end(), name) != default_blacklist.end()
            || std::find(names.begin(), names.end(), name) != names.end();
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
                auto value = to_value(spec.type, n);
                if (value)
                    options_[std::string(key_sv)] = std::move(*value);
            } catch (const YAML::BadConversion&) {
                SPDLOG_ERROR("bad conversion for key: {}", key_sv);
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
    configSig prev_sig {};

    struct Spec {
        Type type;
        Value val;
    };

    static inline const std::unordered_map<std::string_view, Spec> possible_ = {
        {"blacklist", Spec{StringList, std::vector<std::string>{}}},
        {"font_size", Spec{Int, 24}},
        {"fps_limit", Spec{Double, 0.0}},
        {"no_display", Spec{Bool, false}},
        {"output", Spec{String, std::string("app")}},
        {"remember_focus", Spec{Bool, false}},
    };

    const Value& raw(std::string_view key) const
    {
        auto it = options_.find(std::string(key));
        if (it == options_.end()) {
            SPDLOG_ERROR("missing key: {}", key);
            std::terminate();
        }

        return it->second;
    }

    static std::optional<Value> to_value(Type type, const YAML::Node& n)
    {
        switch (type)
        {
        case Int:
            return n.as<int>();
        case Double:
            return n.as<double>();
        case Bool:
            return n.as<bool>();
        case String:
            return n.as<std::string>();
        case StringList: {
            auto names = parse_process_blacklist(n);
            if (!names)
                return std::nullopt;
            return Value{std::move(*names)};
        }
        }
        SPDLOG_ERROR("unhandled config type: {}", static_cast<int>(type));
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
