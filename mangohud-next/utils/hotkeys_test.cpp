#include "hotkeys.h"

#include <cassert>
#include <xkbcommon/xkbcommon-keysyms.h>

using namespace mangohud_hotkeys;

int main() {
    // 1. Parsing generic and specific modifiers + F-keys
    {
        const auto bind1 = parse_hotkey_spec("Shift_R+F12");
        assert(bind1.size() == 2);
        HotkeyBinding hb1{HotkeyAction::ToggleHud, "Shift_R+F12", bind1};
        assert(hb1.matches({XKB_KEY_Shift_R, XKB_KEY_F12}));
        assert(!hb1.matches({XKB_KEY_Shift_L, XKB_KEY_F12}));

        const auto bind2 = parse_hotkey_spec("Ctrl+Shift+F12");
        assert(bind2.size() == 3);
        HotkeyBinding hb2{HotkeyAction::ToggleLogging, "Ctrl+Shift+F12", bind2};
        assert(hb2.matches({XKB_KEY_Control_L, XKB_KEY_Shift_R, XKB_KEY_F12}));
        assert(hb2.matches({XKB_KEY_Control_R, XKB_KEY_Shift_L, XKB_KEY_F12}));
        assert(!hb2.matches({XKB_KEY_Shift_R, XKB_KEY_F12}));

        assert(parse_hotkey_spec("").empty());
        assert(parse_hotkey_spec("none").empty());
        assert(parse_hotkey_spec("Control_L,Shift_L,F11").size() == 3);
    }

    // 2. Tracker edge detection, subset suppression, and debounce
    {
        HotkeyTracker tracker;
        tracker.set_bindings({
            {"toggle_hud", "Shift_R+F12"},
            {"toggle_logging", "Ctrl+Shift+F12"},
            {"toggle_hud_position", "Shift_R+F11"},
            {"reset_stats", "Ctrl+Shift+F11"},
            {"pause_stats", "Ctrl+Shift+F10"},
        });

        const auto t0 = std::chrono::steady_clock::now();
        // Pressing Ctrl+Shift_R+F12 must trigger ONLY toggle_logging, NOT toggle_hud
        auto trig = tracker.update_pressed({XKB_KEY_Control_L, XKB_KEY_Shift_R, XKB_KEY_F12}, t0);
        assert(trig.size() == 1 && trig[0] == HotkeyAction::ToggleLogging);

        // Holding it longer must NOT re-trigger
        trig = tracker.update_pressed({XKB_KEY_Control_L, XKB_KEY_Shift_R, XKB_KEY_F12},
                                      t0 + std::chrono::milliseconds(500));
        assert(trig.empty());

        // Releasing Ctrl while Shift_R+F12 remains held must NOT fire toggle_hud
        trig = tracker.update_pressed({XKB_KEY_Shift_R, XKB_KEY_F12},
                                      t0 + std::chrono::milliseconds(550));
        assert(trig.empty());

        // Full release then Shift_R+F12 triggers toggle_hud after debounce
        trig = tracker.update_pressed({}, t0 + std::chrono::milliseconds(600));
        assert(trig.empty());
        trig = tracker.update_pressed({XKB_KEY_Shift_R, XKB_KEY_F12},
                                      t0 + std::chrono::milliseconds(650));
        assert(trig.size() == 1 && trig[0] == HotkeyAction::ToggleHud);

        // Quick double-tap inside 300ms debounce is ignored
        tracker.update_pressed({}, t0 + std::chrono::milliseconds(700));
        trig = tracker.update_pressed({XKB_KEY_Shift_R, XKB_KEY_F12},
                                      t0 + std::chrono::milliseconds(750));
        assert(trig.empty());

        // After 300ms debounce, works again
        tracker.update_pressed({}, t0 + std::chrono::milliseconds(1000));
        trig = tracker.update_pressed({XKB_KEY_Shift_R, XKB_KEY_F12},
                                      t0 + std::chrono::milliseconds(1050));
        assert(trig.size() == 1 && trig[0] == HotkeyAction::ToggleHud);
    }

    return 0;
}
