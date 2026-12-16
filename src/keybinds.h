#pragma once
#ifndef MANGOHUD_KEYBINDS_H
#define MANGOHUD_KEYBINDS_H

#ifdef HAVE_X11
#include <cstring>
#include "shared_x11.h"
#include "loaders/loader_x11.h"
#endif
#ifdef HAVE_WAYLAND
#include "wayland_hook.h"
#endif

#ifndef KeySym
typedef unsigned long KeySym;
#endif

#include <cstdint>
#include <vector>

static inline uint32_t keybind_modifier_group_mask(KeySym ks)
{
    switch (ks) {
    case 0xFFE1: // Shift_L
    case 0xFFE2: // Shift_R
        return 1u << 0;
    case 0xFFE3: // Control_L
    case 0xFFE4: // Control_R
        return 1u << 1;
    case 0xFFE7: // Meta_L
    case 0xFFE8: // Meta_R
    case 0xFFE9: // Alt_L
    case 0xFFEA: // Alt_R
        return 1u << 2;
    case 0xFFEB: // Super_L
    case 0xFFEC: // Super_R
        return 1u << 3;
    default:
        return 0u;
    }
}

static inline uint32_t keybind_allowed_modifier_mask(const std::vector<KeySym>& keys)
{
    uint32_t mask = 0;
    for (KeySym ks : keys)
        mask |= keybind_modifier_group_mask(ks);
    return mask;
}

#if defined(HAVE_X11) || defined(HAVE_WAYLAND)
static inline bool keys_are_pressed(const std::vector<KeySym>& keys, const char* keymap = nullptr)
{
    if (keys.size() == 0)
        return false;

    #if defined(HAVE_WAYLAND)
    if (wl_handle)
    {
        update_wl_queue();

        if (wayland_has_keys_pressed(keys))
           return true;
    }
    #endif

    #if defined(HAVE_X11)
    if (init_x11())
    {
        char keys_return[32];
        size_t pressed = 0;

        auto libx11 = get_libx11();
        if (keymap)
            memcpy(keys_return, keymap, sizeof(keys_return));
        else
            libx11->XQueryKeymap(get_xdisplay(), keys_return);

        auto is_ks_pressed = [&](KeySym ks) -> bool {
            KeyCode kc = libx11->XKeysymToKeycode(get_xdisplay(), ks);
            return kc != 0 && !!(keys_return[kc >> 3] & (1 << (kc & 7)));
        };

        for (KeySym ks : keys) {
            if (is_ks_pressed(ks))
                pressed++;
        }

        if (pressed == keys.size()) {
            static constexpr KeySym kModifierSyms[] = {
                0xFFE1, 0xFFE2, // Shift
                0xFFE3, 0xFFE4, // Control
                0xFFE7, 0xFFE8, 0xFFE9, 0xFFEA, // Meta / Alt
                0xFFEB, 0xFFEC, // Super
            };
            const uint32_t allowed_mods = keybind_allowed_modifier_mask(keys);
            for (KeySym mod_ks : kModifierSyms) {
                const uint32_t mg = keybind_modifier_group_mask(mod_ks);
                if (mg != 0 && (mg & ~allowed_mods) != 0 && is_ks_pressed(mod_ks))
                    return false;
            }
            return true;
        }
    }
    #endif

    return false;
}
#elif defined(_WIN32)
#include <windows.h>
static inline bool keys_are_pressed(const std::vector<KeySym>& keys, const char* keymap = nullptr) {
    size_t pressed = 0;

    for (KeySym ks : keys) {
        if (GetAsyncKeyState(ks) & 0x8000)
            pressed++;
    }

    if (pressed > 0 && pressed == keys.size()) {
        return true;
    }

    return false;
}
#endif

#endif //MANGOHUD_KEYBINDS_H
