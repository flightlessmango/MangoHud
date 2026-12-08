#include "hotkeys.h"

#include <algorithm>
#include <cctype>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace mangohud_hotkeys {

namespace {

std::string trim_lower(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    std::string out(text);
    for (char& ch : out)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

std::string trim_raw(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
        text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
        text.remove_suffix(1);
    return std::string(text);
}

bool contains_any(const std::vector<uint32_t>& haystack, const std::vector<uint32_t>& needles) {
    for (uint32_t needle : needles) {
        if (std::find(haystack.begin(), haystack.end(), needle) != haystack.end())
            return true;
    }
    return false;
}

bool requirement_subset_of(const HotkeyBinding& small_b, const HotkeyBinding& big_b) {
    if (small_b.keys.size() >= big_b.keys.size())
        return false;
    for (const auto& small_req : small_b.keys) {
        bool covered = false;
        for (const auto& big_req : big_b.keys) {
            if (contains_any(big_req.accepted_keysyms, small_req.accepted_keysyms)) {
                covered = true;
                break;
            }
        }
        if (!covered)
            return false;
    }
    return true;
}

}  // namespace

const std::array<ActionMeta, static_cast<size_t>(HotkeyAction::Count)>& all_actions() {
    static const std::array<ActionMeta, static_cast<size_t>(HotkeyAction::Count)> kActions = {{
        {HotkeyAction::ToggleHud, "toggle_hud", "hotkey_toggle_hud", "Shift_R+F12"},
        {HotkeyAction::ToggleHudPosition, "toggle_hud_position", "hotkey_toggle_hud_position", "Shift_R+F11"},
        {HotkeyAction::ToggleLogging, "toggle_logging", "hotkey_toggle_logging", "Ctrl+Shift+F12"},
        {HotkeyAction::ResetStats, "reset_stats", "hotkey_reset_stats", "Ctrl+Shift+F11"},
        {HotkeyAction::ResetSensorMetrics, "reset_sensor_metrics", "hotkey_reset_sensor_metrics", ""},
        {HotkeyAction::ResetFpsMetrics, "reset_fps_metrics", "hotkey_reset_fps_metrics", ""},
        {HotkeyAction::PauseStats, "pause_stats", "hotkey_pause_stats", "Ctrl+Shift+F10"},
        {HotkeyAction::ReloadCfg, "reload_cfg", "hotkey_reload_cfg", ""},
    }};
    return kActions;
}

const char* action_name(HotkeyAction action) {
    const auto idx = static_cast<size_t>(action);
    const auto& actions = all_actions();
    if (idx < actions.size())
        return actions[idx].name;
    return "";
}

std::optional<HotkeyAction> parse_action_name(std::string_view name) {
    const std::string lower = trim_lower(name);
    for (const auto& meta : all_actions()) {
        if (lower == meta.name || lower == meta.config_key)
            return meta.action;
    }
    return std::nullopt;
}

std::optional<KeyRequirement> parse_key_token(std::string_view token) {
    const std::string raw = trim_raw(token);
    if (raw.empty())
        return std::nullopt;
    const std::string lower = trim_lower(raw);
    if (lower == "none" || lower == "disabled" || lower == "off")
        return std::nullopt;

    if (lower == "ctrl" || lower == "control")
        return KeyRequirement{{XKB_KEY_Control_L, XKB_KEY_Control_R}};
    if (lower == "ctrl_l" || lower == "control_l" || lower == "lctrl")
        return KeyRequirement{{XKB_KEY_Control_L}};
    if (lower == "ctrl_r" || lower == "control_r" || lower == "rctrl")
        return KeyRequirement{{XKB_KEY_Control_R}};

    if (lower == "shift")
        return KeyRequirement{{XKB_KEY_Shift_L, XKB_KEY_Shift_R}};
    if (lower == "shift_l" || lower == "lshift")
        return KeyRequirement{{XKB_KEY_Shift_L}};
    if (lower == "shift_r" || lower == "rshift")
        return KeyRequirement{{XKB_KEY_Shift_R}};

    if (lower == "alt" || lower == "mod1")
        return KeyRequirement{{XKB_KEY_Alt_L, XKB_KEY_Alt_R}};
    if (lower == "alt_l" || lower == "lalt")
        return KeyRequirement{{XKB_KEY_Alt_L}};
    if (lower == "alt_r" || lower == "ralt")
        return KeyRequirement{{XKB_KEY_Alt_R}};

    if (lower == "super" || lower == "meta" || lower == "win" || lower == "mod4")
        return KeyRequirement{{XKB_KEY_Super_L, XKB_KEY_Super_R, XKB_KEY_Meta_L, XKB_KEY_Meta_R}};
    if (lower == "super_l")
        return KeyRequirement{{XKB_KEY_Super_L}};
    if (lower == "super_r")
        return KeyRequirement{{XKB_KEY_Super_R}};

    xkb_keysym_t sym = xkb_keysym_from_name(raw.c_str(), XKB_KEYSYM_NO_FLAGS);
    if (sym == XKB_KEY_NoSymbol)
        sym = xkb_keysym_from_name(raw.c_str(), XKB_KEYSYM_CASE_INSENSITIVE);
    if (sym == XKB_KEY_NoSymbol)
        return std::nullopt;

    std::vector<uint32_t> accepted{sym};
    const xkb_keysym_t upper = xkb_keysym_to_upper(sym);
    const xkb_keysym_t lower_sym = xkb_keysym_to_lower(sym);
    if (upper != XKB_KEY_NoSymbol && upper != sym)
        accepted.push_back(upper);
    if (lower_sym != XKB_KEY_NoSymbol && lower_sym != sym && lower_sym != upper)
        accepted.push_back(lower_sym);
    return KeyRequirement{std::move(accepted)};
}

std::vector<KeyRequirement> parse_hotkey_spec(std::string_view spec) {
    const std::string lower = trim_lower(spec);
    if (lower.empty() || lower == "none" || lower == "disabled" || lower == "off")
        return {};

    std::vector<KeyRequirement> keys;
    size_t pos = 0;
    while (pos < spec.size()) {
        const size_t sep = spec.find_first_of("+,", pos);
        const std::string_view part = (sep == std::string_view::npos)
            ? spec.substr(pos)
            : spec.substr(pos, sep - pos);
        if (!trim_raw(part).empty()) {
            auto req = parse_key_token(part);
            if (!req)
                return {};
            keys.push_back(std::move(*req));
        }
        if (sep == std::string_view::npos)
            break;
        pos = sep + 1;
    }
    return keys;
}

bool HotkeyBinding::matches(const std::vector<uint32_t>& pressed_keysyms) const {
    if (keys.empty())
        return false;
    for (const auto& req : keys) {
        if (!contains_any(pressed_keysyms, req.accepted_keysyms))
            return false;
    }
    return true;
}

void HotkeyTracker::set_bindings(const std::vector<std::pair<std::string, std::string>>& bindings) {
    std::vector<HotkeyBinding> parsed;
    for (const auto& [name, spec] : bindings) {
        const auto action = parse_action_name(name);
        if (!action)
            continue;
        auto keys = parse_hotkey_spec(spec);
        if (keys.empty())
            continue;
        parsed.push_back(HotkeyBinding{*action, spec, std::move(keys)});
    }
    bindings_ = std::move(parsed);
    active_.fill(false);
}

void HotkeyTracker::clear_pressed() {
    active_.fill(false);
}

std::vector<HotkeyAction> HotkeyTracker::update_pressed(
    const std::vector<uint32_t>& pressed_keysyms,
    std::chrono::steady_clock::time_point now) {
    std::vector<HotkeyAction> triggered;
    if (bindings_.empty())
        return triggered;

    std::vector<bool> matched(bindings_.size(), false);
    for (size_t i = 0; i < bindings_.size(); ++i)
        matched[i] = bindings_[i].matches(pressed_keysyms);

    std::vector<bool> suppressed(bindings_.size(), false);
    for (size_t i = 0; i < bindings_.size(); ++i) {
        if (!matched[i])
            continue;
        for (size_t j = 0; j < bindings_.size(); ++j) {
            if (i != j && matched[j] && requirement_subset_of(bindings_[i], bindings_[j])) {
                suppressed[i] = true;
                break;
            }
        }
    }

    constexpr auto kDebounce = std::chrono::milliseconds(300);
    for (size_t i = 0; i < bindings_.size(); ++i) {
        const size_t idx = static_cast<size_t>(bindings_[i].action);
        if (!matched[i]) {
            active_[idx] = false;
            continue;
        }
        const bool was_active = active_[idx];
        active_[idx] = true;
        if (suppressed[i] || was_active)
            continue;
        if (last_triggered_[idx] != std::chrono::steady_clock::time_point{} &&
            now - last_triggered_[idx] < kDebounce)
            continue;
        last_triggered_[idx] = now;
        triggered.push_back(bindings_[i].action);
    }
    return triggered;
}

}  // namespace mangohud_hotkeys
