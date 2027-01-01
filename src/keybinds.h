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

#include <algorithm>
#include <vector>

#ifndef KeySym
typedef unsigned long KeySym;
#endif

#if defined(HAVE_X11) || defined(HAVE_WAYLAND)
#include <xkbcommon/xkbcommon.h>

static inline const std::vector<KeySym>& modifier_keysyms()
{
    static const std::vector<KeySym> mods = {
        XKB_KEY_Shift_L, XKB_KEY_Shift_R,
        XKB_KEY_Control_L, XKB_KEY_Control_R,
        XKB_KEY_Alt_L, XKB_KEY_Alt_R,
        XKB_KEY_Meta_L, XKB_KEY_Meta_R,
        XKB_KEY_Super_L, XKB_KEY_Super_R,
        XKB_KEY_Hyper_L, XKB_KEY_Hyper_R,
        XKB_KEY_ISO_Level3_Shift, XKB_KEY_ISO_Level5_Shift,
        XKB_KEY_Mode_switch
    };
    return mods;
}

static inline bool is_modifier_keysym(KeySym ks)
{
    const auto& mods = modifier_keysyms();
    return std::find(mods.begin(), mods.end(), ks) != mods.end();
}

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

        auto libx11 = get_libx11();
        if (keymap)
            memcpy(keys_return, keymap, sizeof(keys_return));
        else
            libx11->XQueryKeymap(get_xdisplay(), keys_return);

        auto is_pressed = [&](KeySym ks) {
            KeyCode kc = libx11->XKeysymToKeycode(get_xdisplay(), ks);
            return kc && !!(keys_return[kc >> 3] & (1 << (kc & 7)));
        };

        bool all_pressed = true;
        for (KeySym ks : keys) {
            if (!is_pressed(ks)) {
                all_pressed = false;
                break;
            }
        }

        if (all_pressed) {
            // Reject matches with extra modifiers held, so e.g. a plain F12
            // binding does not also fire on Shift+F12.
            bool extra_modifier = false;
            for (KeySym mod : modifier_keysyms()) {
                KeyCode mod_kc = libx11->XKeysymToKeycode(get_xdisplay(), mod);
                if (!mod_kc || !(keys_return[mod_kc >> 3] & (1 << (mod_kc & 7))))
                    continue;

                bool bound = false;
                for (KeySym ks : keys) {
                    if (is_modifier_keysym(ks) &&
                        libx11->XKeysymToKeycode(get_xdisplay(), ks) == mod_kc) {
                        bound = true;
                        break;
                    }
                }
                if (!bound) {
                    extra_modifier = true;
                    break;
                }
            }
            if (!extra_modifier)
                return true;
        }
    }
    #endif

    return false;
}
#elif defined(_WIN32)
#include <windows.h>
static inline bool keys_are_pressed(const std::vector<KeySym>& keys, const char* keymap = nullptr) {
    if (keys.empty())
        return false;

    for (KeySym ks : keys) {
        if (!(GetAsyncKeyState(ks) & 0x8000))
            return false;
    }

    static const KeySym modifiers[] = {
        VK_LSHIFT, VK_RSHIFT,
        VK_LCONTROL, VK_RCONTROL,
        VK_LMENU, VK_RMENU,
        VK_LWIN, VK_RWIN
    };
    for (KeySym mod : modifiers) {
        if (!(GetAsyncKeyState(mod) & 0x8000))
            continue;
        if (std::find(keys.begin(), keys.end(), mod) == keys.end())
            return false;
    }

    return true;
}
#endif

#endif //MANGOHUD_KEYBINDS_H
