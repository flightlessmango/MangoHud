#include <cstdint>
#include <cstring>
#include <unistd.h>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <spdlog/spdlog.h>
#include <vector>
#include <algorithm>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <sys/mman.h>
#include <dlfcn.h>

#include "wayland_hook.h"
#include "real_dlsym.h"
#include "keybinds.h"

void* wl_handle = NULL;
struct xkb_context *context_xkb = NULL;

struct wayland_display
{
    int ref;
    struct wl_event_queue *queue;
    struct wl_seat *seat;
    struct wl_keyboard *keyboard;
    struct xkb_keymap *keymap_xkb;
    struct xkb_state *state_xkb;
    std::map<void*, wl_surface*> vk_surfaces;
    std::map<xkb_keycode_t, std::vector<KeySym>> wl_pressed_keys;

    wayland_display()
    {
        ref = 1;
        queue = NULL;
        keyboard = NULL;
        keymap_xkb = NULL;
        state_xkb = NULL;
        seat = NULL;
    }

    ~wayland_display()
    {
        wl_pressed_keys.clear();
        vk_surfaces.clear();
        // The seat/keyboard/queue proxies belong to the app-owned wl_display
        // and are destroyed in wayland_data_unref() while that display is still
        // valid. Destroying them here would run after the app has already
        // destroyed its wl_display when this static map is torn down at process
        // exit, causing a use-after-free inside libwayland-client
        // (wl_proxy_destroy on a freed display).
        if (this->keymap_xkb)
            xkb_keymap_unref(this->keymap_xkb);
        if (this->state_xkb)
            xkb_state_unref(this->state_xkb);
    }
};

std::map<struct wl_display *, wayland_display> displays;
static std::shared_mutex displays_mutex;

// fixes wl_array_for_each with C++
#ifdef wl_array_for_each
#undef wl_array_for_each
#define wl_array_for_each(pos, array)					\
for (pos = (decltype(pos)) (array)->data;				\
    (array)->size != 0 &&					\
    (const char *) pos < ((const char *) (array)->data + (array)->size); \
    (pos)++)
#endif

static void seat_handle_capabilities(void *data, struct wl_seat *seat, uint32_t caps);
static void seat_handle_name(void *data, struct wl_seat *seat, const char *name) {}

struct wl_seat_listener seat_listener {
    .capabilities = seat_handle_capabilities,
    .name = seat_handle_name,
};

static void registry_handle_global(void *data, struct wl_registry* registry, uint32_t name, const char *interface, uint32_t version)
{
    if (!data) return;
    struct wayland_display *wayland = (wayland_display *)data;
    if (strcmp(interface, wl_seat_interface.name) == 0 && !wayland->seat)
    {
        wayland->seat = (struct wl_seat*)wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
        wl_seat_add_listener(wayland->seat, &seat_listener, data);
    }
}

static void registry_handle_global_remove(void *data, struct wl_registry *registry, uint32_t name){}

static void wl_keyboard_keymap(void *data, struct wl_keyboard *wl_keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    wayland_display *wayland = (wayland_display *)data;
    char* map_shm = (char*)mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);

    if (!context_xkb)
        context_xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

    if (wayland->keymap_xkb && wayland->state_xkb)
    {
        xkb_keymap_unref(wayland->keymap_xkb);
        xkb_state_unref(wayland->state_xkb);
        wayland->keymap_xkb = NULL;
        wayland->state_xkb = NULL;
    }

    wayland->keymap_xkb = xkb_keymap_new_from_string(
            context_xkb, map_shm, XKB_KEYMAP_FORMAT_TEXT_V1,
            XKB_KEYMAP_COMPILE_NO_FLAGS);

    wayland->state_xkb = xkb_state_new(wayland->keymap_xkb);

    munmap((void*)map_shm, size);
    close(fd);
}

static void wl_update_key(wayland_display *wayland, xkb_keycode_t keycode, bool pressed)
{
    if (!pressed)
    {
        wayland->wl_pressed_keys.erase(keycode);
        return;
    }

    // Every level, not just the current one: with Shift held, 6 reads as asciicircum.
    // Kept per keycode so a release drops exactly what its press added.
    std::vector<KeySym> &syms = wayland->wl_pressed_keys[keycode];
    syms.clear();
    xkb_layout_index_t layout = xkb_state_key_get_layout(wayland->state_xkb, keycode);
    xkb_level_index_t levels = xkb_keymap_num_levels_for_key(wayland->keymap_xkb, keycode, layout);

    for (xkb_level_index_t level = 0; level < levels; level++)
    {
        const xkb_keysym_t *level_syms;
        int count = xkb_keymap_key_get_syms_by_level(wayland->keymap_xkb, keycode, layout, level, &level_syms);
        syms.insert(syms.end(), level_syms, level_syms + count);
    }
}

static void wl_keyboard_enter(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial, struct wl_surface *surface, struct wl_array *keys)
{
    if (!data) return;

    wayland_display *wayland = (wayland_display *)data;

    if (!wayland->state_xkb) return;

    uint32_t *key;
    wl_array_for_each(key, keys)
        wl_update_key(wayland, *key + 8, true);
}

static void wl_keyboard_leave(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial, struct wl_surface *surface)
{
    wayland_display *wayland = (wayland_display *)data;
    wayland->wl_pressed_keys.clear();
}

static void wl_keyboard_key(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
    if (!data) return;

    wayland_display *wayland = (wayland_display *)data;

    if (!wayland->state_xkb) return;

    wl_update_key(wayland, key + 8, state);
}

static void wl_keyboard_modifiers(void *data, struct wl_keyboard *wl_keyboard, uint32_t serial,
                                  uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group)
{
    if (!data) return;

    wayland_display *wayland = (wayland_display *)data;

    if (!wayland->state_xkb) return;

    xkb_state_update_mask(wayland->state_xkb, depressed, latched, locked, 0, 0, group);
}

static void wl_keyboard_repeat_info(void *data, struct wl_keyboard *wl_keyboard, int32_t rate, int32_t delay){}

struct wl_registry_listener registry_listener {
    .global = registry_handle_global,
    .global_remove = registry_handle_global_remove
};

struct wl_keyboard_listener keyboard_listener {
    .keymap = wl_keyboard_keymap,
    .enter = wl_keyboard_enter,
    .leave = wl_keyboard_leave,
    .key = wl_keyboard_key,
    .modifiers = wl_keyboard_modifiers,
    .repeat_info = wl_keyboard_repeat_info
};

static void seat_handle_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    if (!data) return;
    wayland_display *wayland = (wayland_display *)data;

    if (caps & WL_SEAT_CAPABILITY_KEYBOARD)
    {
        if (!wayland->keyboard)
        {
            wayland->keyboard = wl_seat_get_keyboard(seat);
            wl_keyboard_add_listener(wayland->keyboard, &keyboard_listener, data);
        }
    }
}

void update_wl_queue()
{
    std::unique_lock<std::shared_mutex> lock(displays_mutex);
    for (const auto& display : displays)
        wl_display_dispatch_queue_pending(display.first, display.second.queue);
}

overlay_transfer_function wayland_surface_color(void* vk_surface, HDR::State& hdr_status)
{
    hdr_status = HDR::State::Unknown;
    std::shared_lock<std::shared_mutex> lock(displays_mutex);
    wl_surface* surface = nullptr;
    for (const auto& display : displays) {
        auto it = display.second.vk_surfaces.find(vk_surface);
        if (it != display.second.vk_surfaces.end()) {
            surface = it->second;
            break;
        }
    }
    if (!surface)
        return NONE;
#if defined(HAVE_WAYLAND_COLOR_TRACKING) && defined(MANGOHUD_VULKAN_COLOR_TRACKING)
    int status;
    const auto transfer = mangohud_wayland_surface_color(surface, &status);
    hdr_status = static_cast<HDR::State>(status);
    return static_cast<overlay_transfer_function>(transfer);
#else
    return NONE;
#endif
}

// Track vk_surface for reference counting
void init_wayland_data(struct wl_display *display, void *vk_surface, struct wl_surface* surface)
{
    if (!display)
        return;

    std::unique_lock<std::shared_mutex> lock(displays_mutex);

    if (!wl_handle)
        wl_handle = real_dlopen("libwayland-client.so.0", RTLD_LAZY);

    // failed to load
    if (!wl_handle)
        return;

    // if we already have the display then just increase its reference count
    // and add its vk_surface
    if (displays.find(display) != displays.end())
    {
        displays[display].ref++;
        if (vk_surface)
            displays[display].vk_surfaces[vk_surface] = surface;
        return;
    }

    // create a new element
    displays[display].ref = 1;
    displays[display].queue = wl_display_create_queue(display);
    if (vk_surface)
        displays[display].vk_surfaces[vk_surface] = surface;
    struct wl_display *display_wrapped = (struct wl_display*)wl_proxy_create_wrapper(display);
    wl_proxy_set_queue((struct wl_proxy*)display_wrapped, displays[display].queue);
    struct wl_registry *registry = wl_display_get_registry(display_wrapped);
    wl_proxy_wrapper_destroy(display_wrapped);
    wl_registry_add_listener(registry, &registry_listener, &displays[display]);
    wl_display_roundtrip_queue(display, displays[display].queue);
    wl_display_roundtrip_queue(display, displays[display].queue);
    wl_registry_destroy(registry);
}

void wayland_data_unref(struct wl_display *display, void *vk_surface)
{
    std::unique_lock<std::shared_mutex> lock(displays_mutex);
    if (displays.find(display) != displays.end())
    {
        displays[display].ref--;
        displays[display].vk_surfaces.erase(vk_surface);
    }
    // use the VkSurface to remove reference count
    else if (vk_surface)
    {
        for (auto& display : displays)
        {
            if (display.second.vk_surfaces.erase(vk_surface))
                display.second.ref--;
        }
    }

    // clear out all displays with 0 ref count
    for (auto it = displays.begin(); it != displays.end(); it++)
    {
        if (it->second.ref == 0)
        {
            // the app is still running here, so the wl_display is alive and
            // safe to destroy the proxies against
            if (it->second.seat)
                wl_seat_destroy(it->second.seat);
            if (it->second.keyboard)
                wl_keyboard_destroy(it->second.keyboard);
            if (it->second.queue)
                wl_event_queue_destroy(it->second.queue);
            it = displays.erase(it);
        }

        if (it == displays.end())
            break;
    }
}

bool has_wayland_display(struct wl_display *display)
{
    std::shared_lock<std::shared_mutex> lock(displays_mutex);
    return displays.find(display) != displays.end();
}

bool wayland_has_keys_pressed(const std::vector<KeySym>& keys)
{
    if (keys.empty())
        return false;

    std::shared_lock<std::shared_mutex> lock(displays_mutex);
    for (const auto& display : displays)
    {
        bool all_pressed = true;
        for (const KeySym& k : keys)
        {
            bool found = false;
            for (const auto& key : display.second.wl_pressed_keys)
                if (std::find(key.second.begin(), key.second.end(), k) != key.second.end())
                {
                    found = true;
                    break;
                }
            if (!found)
            {
                all_pressed = false;
                break;
            }
        }
        if (!all_pressed)
            continue;

        // Reject matches with extra modifiers held, so e.g. a plain F12
        // binding does not also fire on Shift+F12.
        bool extra_modifier = false;
        for (const auto& key : display.second.wl_pressed_keys)
        {
            bool is_mod = false;
            bool bound_mod = false;
            for (KeySym ks : key.second)
            {
                if (!is_modifier_keysym(ks))
                    continue;
                is_mod = true;
                if (std::find(keys.begin(), keys.end(), ks) != keys.end())
                {
                    bound_mod = true;
                    break;
                }
            }
            if (is_mod && !bound_mod)
            {
                extra_modifier = true;
                break;
            }
        }
        if (!extra_modifier)
            return true;
    }

    return false;
}
