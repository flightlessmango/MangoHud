#pragma once

#include <EGL/egl.h>
#include <wayland-client.h>
#include <vulkan.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include <xkbcommon/xkbcommon.h>

#include "../server/common/helpers.hpp"
#include "../ipc/ipc_client.h"
#include "../wayland/wayland_ctx.h"

class Wayland;

struct shm_buffer {
    wl_buffer* buffer = nullptr;

    IPCClient* ipc = nullptr;
    int idx = -1;
    uint64_t generation = 0;
    unique_fd dmabuf_fd;
    int modifier = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    int offset = 0;
    std::atomic<bool> busy{false};

    ~shm_buffer() {
        if (buffer) {
            wl_buffer_destroy(buffer);
            buffer = nullptr;
        }
    }
};

struct focus_signal_state {
    bool active = false;
    uint64_t time_ns = 0;
};

struct focus_state {
    focus_signal_state keyboard;
    // TODO: wire wl_pointer enter/leave as a focus tie-breaker.
    focus_signal_state pointer;
    focus_signal_state presentation;

    bool focused() const {
        return presentation.active && (keyboard.active || pointer.active);
    }
};

struct seat_focus_snapshot {
    std::string identifier;
    focus_state focus;
};

struct seat_data {
    static constexpr uint64_t presentation_timeout_ns = 1000000000ULL;

    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    wl_event_queue* queue = nullptr;
    wl_display* display = nullptr;
    Wayland* wayland = nullptr;
    uint32_t registry_name = 0;
    std::string seat_name;
    focus_state focus;
    xkb_context* xkb_ctx = nullptr;
    xkb_keymap* xkb_keymap_ = nullptr;
    xkb_state* xkb_state_ = nullptr;
    std::unordered_map<uint32_t, std::vector<uint32_t>> pressed_keys;
    mutable std::mutex state_m;

    ~seat_data() {
        destroy_xkb();
    }

    seat_focus_snapshot update(uint64_t now) {
        std::lock_guard lock(state_m);
        auto& presentation = focus.presentation;
        if (presentation.active &&
            presentation.time_ns != 0 &&
            now - presentation.time_ns > presentation_timeout_ns) {
            presentation.active = false;
        }

        return make_snapshot();
    }

    seat_focus_snapshot set_keyboard(bool active, uint64_t time_ns) {
        std::lock_guard lock(state_m);
        focus.keyboard.active = active;
        focus.keyboard.time_ns = time_ns;
        if (!active)
            pressed_keys.clear();
        return make_snapshot();
    }

    void set_presentation(bool active, uint64_t time_ns) {
        std::lock_guard lock(state_m);
        focus.presentation.active = active;
        focus.presentation.time_ns = time_ns;
    }

    seat_focus_snapshot set_name(const char* name) {
        std::lock_guard lock(state_m);
        seat_name = name ? name : "";
        return make_snapshot();
    }

    std::string identifier() const {
        std::lock_guard lock(state_m);
        return current_identifier();
    }

    seat_focus_snapshot snapshot() const {
        std::lock_guard lock(state_m);
        return make_snapshot();
    }

    void destroy_xkb() {
        if (xkb_state_) {
            xkb_state_unref(xkb_state_);
            xkb_state_ = nullptr;
        }
        if (xkb_keymap_) {
            xkb_keymap_unref(xkb_keymap_);
            xkb_keymap_ = nullptr;
        }
        if (xkb_ctx) {
            xkb_context_unref(xkb_ctx);
            xkb_ctx = nullptr;
        }
    }

    void release_keyboard() {
        {
            std::lock_guard lock(state_m);
            pressed_keys.clear();
            destroy_xkb();
        }
        if (!keyboard)
            return;

        if (wl_keyboard_get_version(keyboard) >= WL_KEYBOARD_RELEASE_SINCE_VERSION)
            wl_keyboard_release(keyboard);
        else
            wl_keyboard_destroy(keyboard);
        keyboard = nullptr;
    }

    void destroy() {
        release_keyboard();
        if (seat) {
            if (wl_seat_get_version(seat) >= WL_SEAT_RELEASE_SINCE_VERSION)
                wl_seat_release(seat);
            else
                wl_seat_destroy(seat);
            seat = nullptr;
        }
    }

private:
    std::string current_identifier() const {
        return !seat_name.empty() ? seat_name : std::to_string(registry_name);
    }

    seat_focus_snapshot make_snapshot() const {
        return {current_identifier(), focus};
    }
};

struct surface_data {
    void destroy_wayland_objects() {
        std::unique_lock lock(m);
        buffers.clear();
        if (fractional_scale) {
            wp_fractional_scale_v1_destroy(fractional_scale);
            fractional_scale = nullptr;
        }
        if (viewport) {
            wp_viewport_destroy(viewport);
            viewport = nullptr;
        }
        if (sub_surf) {
            wl_subsurface_destroy(sub_surf);
            sub_surf = nullptr;
        }
        if (overlay_surf) {
            wl_surface_destroy(overlay_surf);
            overlay_surf = nullptr;
        }
        attached = false;
    }

    wl_display* display = nullptr;
    wl_surface* surface = nullptr;
    wl_event_queue* queue = nullptr;
    bool app_feedback_via_commit = false;
    wl_surface* overlay_surf = nullptr;
    wl_subsurface* sub_surf = nullptr;
    wp_viewport* viewport = nullptr;
    wp_fractional_scale_v1* fractional_scale = nullptr;
    std::atomic<uint32_t> preferred_scale{120};
    int32_t last_sub_x = 0;
    int32_t last_sub_y = 0;
    bool attached = false;
    bool flush_pending(bool pending) { return flush_pending_.exchange(pending, std::memory_order_acq_rel); }

    std::vector<std::shared_ptr<shm_buffer>> buffers;

    std::shared_mutex m;

private:
    // Flush initial setup, then only new requests or a previous EAGAIN.
    std::atomic<bool> flush_pending_{true};
};

struct presentation_feedback_data {
    std::weak_ptr<IPCClient> ipc;
    Wayland* wayland = nullptr;
};

class Wayland {
public:
    Wayland(std::shared_ptr<IPCClient> ipc_) :
        ctx({this, Wayland::on_global, Wayland::on_global_remove}),
        ipc(std::move(ipc_)) {
        if (ipc)
            ipc->waylandSurface = true;
    }

    ~Wayland();

    void destroy_wayland_objects();
    bool request_commit_presentation_feedback(wl_proxy* surface_proxy);

    template <typename Surface>
    void add_surface(Surface key, wl_surface* wl_surface, wl_display* display) {
        auto surf_data = std::make_shared<surface_data>();
        surf_data->display = display;
        surf_data->surface = wl_surface;
        surf_data->app_feedback_via_commit = std::is_same_v<Surface, EGLSurface>;
        {
            std::unique_lock lock(surf_m);
            if constexpr (std::is_same_v<Surface, VkSurfaceKHR>) {
                surfaces[key] = surf_data;
            } else {
                static_assert(std::is_same_v<Surface, EGLSurface>);
                egl_surfaces[key] = surf_data;
            }
            update_surface_cache();
        }

        if (ctx.get_global(display) && ipc && !ipc->layer_output() && !ipc->inject_output())
            ensure_overlay_data(surf_data);
    }

    template <typename Surface>
    void destroy_surface(Surface key) {
        std::shared_ptr<surface_data> surf_data;
        {
            std::unique_lock lock(surf_m);
            if constexpr (std::is_same_v<Surface, VkSurfaceKHR>) {
                auto it = surfaces.find(key);
                if (it != surfaces.end()) {
                    surf_data = it->second;
                    surfaces.erase(it);
                }
            } else {
                static_assert(std::is_same_v<Surface, EGLSurface>);
                auto it = egl_surfaces.find(key);
                if (it != egl_surfaces.end()) {
                    surf_data = it->second;
                    egl_surfaces.erase(it);
                }
            }
            update_surface_cache();
        }

        if (surf_data == active_surface) {
            quit.store(true);
            if (thread.joinable())
                thread.join();
            active_surface.reset();
        }

        if (surf_data)
            surf_data->destroy_wayland_objects();
    }

    template <typename Surface>
    bool ensure_overlay(Surface surface) {
        if (ipc->inject_output())
            return false;
        if (ipc->layer_output() && thread.joinable())
            return true;
        auto surf_data = get_surface(surface);
        if (ipc->layer_output()) {
            if (!surf_data || !ctx.get_global(surf_data->display))
                return false;
        } else if (!ensure_overlay_data(surf_data)) {
            return false;
        }
        // TODO: expand this to one worker per surface if we support multiple active overlay surfaces.
        if (!thread.joinable()) {
            active_surface = surf_data;
            quit.store(false);
            thread = std::thread([this, surf_data] { run_thread(surf_data); });
        }
        return true;
    }

    template <typename Surface>
    bool request_presentation_feedback(Surface surface) {
        if (app_feedback_pending.load(std::memory_order_relaxed) >= max_sampled_app_feedback_pending)
            return false;

        auto surf_data = get_surface(surface);
        if (!surf_data || surf_data->app_feedback_via_commit)
            return false;

        auto* globals = ctx.get_global(surf_data->display);
        if (!globals)
            return false;

        return request_app_presentation_feedback(surf_data, *globals, surf_data->surface,
                                                 max_sampled_app_feedback_pending);
    }

    template <typename Surface>
    wl_surface* native_surface(Surface key) {
        auto data = get_surface(key);
        return data ? data->surface : nullptr;
    }

private:
    // Updated under surf_m's unique lock; readers share the single-surface fast path.
    void update_surface_cache() {
        cached_surface.reset();
        if (surfaces.size() + egl_surfaces.size() != 1)
            return;

        if (!surfaces.empty()) {
            cached_vk_surface = surfaces.begin()->first;
            cached_surface = surfaces.begin()->second;
        } else {
            cached_egl_surface = egl_surfaces.begin()->first;
            cached_surface = egl_surfaces.begin()->second;
        }
    }

    template <typename Surface>
    std::shared_ptr<surface_data> get_surface(Surface key) {
        std::shared_lock lock(surf_m);
        if constexpr (std::is_same_v<Surface, VkSurfaceKHR>) {
            if (cached_surface && !cached_surface->app_feedback_via_commit && cached_vk_surface == key)
                return cached_surface;
            auto it = surfaces.find(key);
            return it != surfaces.end() ? it->second : nullptr;
        } else {
            static_assert(std::is_same_v<Surface, EGLSurface>);
            if (cached_surface && cached_surface->app_feedback_via_commit && cached_egl_surface == key)
                return cached_surface;
            auto it = egl_surfaces.find(key);
            return it != egl_surfaces.end() ? it->second : nullptr;
        }
    }

    std::shared_ptr<surface_data> get_surface(wl_proxy* proxy);
    void release_app_feedback_request();

    WaylandCtx ctx;
    std::unordered_map<VkSurfaceKHR, std::shared_ptr<surface_data>> surfaces;
    std::unordered_map<EGLSurface, std::shared_ptr<surface_data>> egl_surfaces;
    std::shared_mutex surf_m;
    std::shared_ptr<surface_data> cached_surface;
    VkSurfaceKHR cached_vk_surface = VK_NULL_HANDLE;
    EGLSurface cached_egl_surface = EGL_NO_SURFACE;
    std::vector<std::unique_ptr<seat_data>> seats;
    std::mutex seats_m;
    std::shared_ptr<IPCClient> ipc;
    Fdinfo fdinfo;
    uint64_t imported_generation = 0;

    std::thread thread;
    std::atomic<bool> quit{false};
    inline static constexpr uint32_t max_commit_app_feedback_pending = 8;
    inline static constexpr uint32_t max_sampled_app_feedback_pending = 256;
    std::atomic<uint32_t> app_feedback_pending{0};
    std::atomic<uint64_t> last_app_feedback_block_log_ns{0};
    std::atomic<uint64_t> app_feedback_discarded{0};
    std::atomic<uint64_t> last_app_feedback_discard_log_ns{0};
    std::mutex app_feedback_m;
    uint64_t app_seq = 0;
    uint64_t last_app_presented_ns = 0;
    uint64_t last_app_output_seq = 0;
    std::shared_ptr<surface_data> active_surface;

    static void on_global(void* data, wl_globals& global, wl_registry* registry,
                          uint32_t name, const char* interface, uint32_t version);
    static void on_global_remove(void* data, wl_globals& global, uint32_t name);
    static void on_seat_capabilities(void* data, wl_seat*, uint32_t capabilities);
    static void on_seat_name(void* data, wl_seat*, const char* name);
    static void on_keyboard_keymap(void* data, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size);
    static void on_keyboard_enter(void* data, wl_keyboard*, uint32_t, wl_surface*, wl_array* keys);
    static void on_keyboard_leave(void* data, wl_keyboard*, uint32_t, wl_surface*);
    static void on_keyboard_key(void* data, wl_keyboard*, uint32_t serial, uint32_t time, uint32_t key, uint32_t state);
    static void on_keyboard_modifiers(void* data, wl_keyboard*, uint32_t serial, uint32_t mods_depressed,
                                      uint32_t mods_latched, uint32_t mods_locked, uint32_t group);
    static void on_keyboard_repeat_info(void*, wl_keyboard*, int32_t, int32_t) {}
    static void on_preferred_scale(void* data, wp_fractional_scale_v1*, uint32_t scale);
    static void on_presentation_feedback_sync_output(void*, struct wp_presentation_feedback*, wl_output*) {}
    static void on_presentation_feedback_presented(void* data, struct wp_presentation_feedback* feedback,
                                                   uint32_t tv_sec_hi, uint32_t tv_sec_lo,
                                                   uint32_t tv_nsec, uint32_t refresh,
                                                   uint32_t seq_hi, uint32_t seq_lo,
                                                   uint32_t flags);
    static void on_presentation_feedback_discarded(void* data, struct wp_presentation_feedback* feedback);
    static void release_to_server(shm_buffer* buf);
    static void buffer_release(void* data, wl_buffer* = nullptr);

    inline static const wl_buffer_listener buffer_listener = {
        .release = Wayland::buffer_release,
    };

    inline static const wl_seat_listener seat_listener = {
        .capabilities = Wayland::on_seat_capabilities,
        .name = Wayland::on_seat_name,
    };

    inline static const wl_keyboard_listener keyboard_listener = {
        .keymap = Wayland::on_keyboard_keymap,
        .enter = Wayland::on_keyboard_enter,
        .leave = Wayland::on_keyboard_leave,
        .key = Wayland::on_keyboard_key,
        .modifiers = Wayland::on_keyboard_modifiers,
        .repeat_info = Wayland::on_keyboard_repeat_info,
    };

    inline static const wp_fractional_scale_v1_listener fractional_scale_listener = {
        .preferred_scale = Wayland::on_preferred_scale,
    };

    inline static const wp_presentation_feedback_listener presentation_feedback_listener = {
        .sync_output = Wayland::on_presentation_feedback_sync_output,
        .presented = Wayland::on_presentation_feedback_presented,
        .discarded = Wayland::on_presentation_feedback_discarded,
    };

    bool request_app_presentation_feedback(const std::shared_ptr<surface_data>& surf_data, wl_globals& globals,
                                           wl_surface* surface, uint32_t max_pending = max_commit_app_feedback_pending);
    bool ensure_overlay_data(const std::shared_ptr<surface_data>& surf_data);
    void remove_seat(uint32_t name, wl_display* display);
    void update_import(const std::shared_ptr<surface_data>& surf_data);
    void set_presentation_focus(bool active, uint64_t time_ns);
    void update_focus();
    void sync_hotkeys();
    void dispatch_events(const std::shared_ptr<surface_data>& surf_data);
    std::shared_ptr<shm_buffer> present(const std::shared_ptr<surface_data>& surf_data);
    void detach(const std::shared_ptr<surface_data>& surf_data, bool wait_for_server = true);

    void run_thread(std::shared_ptr<surface_data> surf_data);
};
