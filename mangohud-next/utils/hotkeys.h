#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mangohud_hotkeys {

enum class HotkeyAction : uint8_t {
    ToggleHud = 0,
    ToggleHudPosition,
    ToggleLogging,
    ResetStats,
    ResetSensorMetrics,
    ResetFpsMetrics,
    PauseStats,
    ReloadCfg,
    Count,
};

struct ActionMeta {
    HotkeyAction action;
    const char* name;
    const char* config_key;
    const char* default_binding;
};

const std::array<ActionMeta, static_cast<size_t>(HotkeyAction::Count)>& all_actions();
const char* action_name(HotkeyAction action);
std::optional<HotkeyAction> parse_action_name(std::string_view name);

struct KeyRequirement {
    std::vector<uint32_t> accepted_keysyms;
};

struct HotkeyBinding {
    HotkeyAction action = HotkeyAction::ToggleHud;
    std::string spec;
    std::vector<KeyRequirement> keys;

    bool matches(const std::vector<uint32_t>& pressed_keysyms) const;
};

std::optional<KeyRequirement> parse_key_token(std::string_view token);
std::vector<KeyRequirement> parse_hotkey_spec(std::string_view spec);

class HotkeyTracker {
public:
    void set_bindings(const std::vector<std::pair<std::string, std::string>>& bindings);
    bool has_bindings() const { return !bindings_.empty(); }
    const std::vector<HotkeyBinding>& bindings() const { return bindings_; }

    std::vector<HotkeyAction> update_pressed(
        const std::vector<uint32_t>& pressed_keysyms,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    void clear_pressed();

private:
    static constexpr size_t kActionCount = static_cast<size_t>(HotkeyAction::Count);
    std::vector<HotkeyBinding> bindings_;
    std::array<bool, kActionCount> active_{};
    std::array<std::chrono::steady_clock::time_point, kActionCount> last_triggered_{};
};

}  // namespace mangohud_hotkeys
