#include "wayland.h"

#include <chrono>
#include <cerrno>
#include <cstring>
#include <algorithm>
#include <spdlog/spdlog.h>
#include <sys/mman.h>
#include <unistd.h>
#include "mesa/os_time.h"
#include "string_utils.h"

Wayland::~Wayland()
{
    quit.store(true);
    if (thread.joinable())
        thread.join();

    destroy_wayland_objects();
}

void Wayland::release_app_feedback_request()
{
    auto pending = app_feedback_pending.load(std::memory_order_acquire);
    while (pending > 0) {
        if (app_feedback_pending.compare_exchange_weak(pending, pending - 1, std::memory_order_acq_rel))
            return;
    }
}

bool Wayland::request_app_presentation_feedback(const std::shared_ptr<surface_data>& surf_data, wl_globals& globals,
                                                wl_surface* surface, uint32_t max_pending)
{
    if (!surf_data || !surface || !globals.presentation)
        return false;

    auto pending = app_feedback_pending.load(std::memory_order_relaxed);
    while (pending < max_pending &&
           !app_feedback_pending.compare_exchange_weak(pending, pending + 1,
                                                       std::memory_order_acq_rel,
                                                       std::memory_order_relaxed)) {
    }
    if (pending >= max_pending) {
        auto now = os_time_get_nano();
        auto last_log = last_app_feedback_block_log_ns.load(std::memory_order_acquire);
        if (now - last_log > 1000000000ULL &&
            last_app_feedback_block_log_ns.compare_exchange_strong(last_log, now, std::memory_order_acq_rel)) {
            SPDLOG_TRACE("wl presentation feedback: app request blocked pending={} max={} commit_hook={}",
                         pending, max_pending, surf_data->app_feedback_via_commit);
        }
        return false;
    }

    auto* feedback = wp_presentation_feedback(globals.presentation, surface);
    if (!feedback) {
        SPDLOG_DEBUG("wl presentation feedback: failed to create app feedback");
        release_app_feedback_request();
        return false;
    }

    surf_data->flush_pending(true);
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(feedback), globals.queue);
    auto* feedback_data = new presentation_feedback_data{ipc, this};
    if (wp_presentation_feedback_add_listener(feedback, &presentation_feedback_listener, feedback_data) != 0) {
        wp_presentation_feedback_destroy(feedback);
        delete feedback_data;
        SPDLOG_ERROR("wl presentation feedback: failed to add app feedback listener");
        release_app_feedback_request();
        return false;
    }

    return true;
}

std::shared_ptr<surface_data> Wayland::get_surface(wl_proxy* proxy)
{
    if (!proxy)
        return nullptr;

    auto* surface = reinterpret_cast<wl_surface*>(proxy);
    std::shared_lock lock(surf_m);
    if (cached_surface && cached_surface->surface == surface)
        return cached_surface;

    uint32_t id = wl_proxy_get_id(proxy);
    if (cached_surface && cached_surface->surface &&
        wl_proxy_get_id(reinterpret_cast<wl_proxy*>(cached_surface->surface)) == id)
        return cached_surface;

    auto matches = [surface, id](const std::shared_ptr<surface_data>& surf_data) {
        if (!surf_data || !surf_data->surface)
            return false;

        return surf_data->surface == surface ||
               wl_proxy_get_id(reinterpret_cast<wl_proxy*>(surf_data->surface)) == id;
    };

    for (auto& [_, surf_data] : egl_surfaces)
        if (matches(surf_data))
            return surf_data;

    for (auto& [_, surf_data] : surfaces)
        if (matches(surf_data))
            return surf_data;

    return nullptr;
}

bool Wayland::request_commit_presentation_feedback(wl_proxy* surface_proxy)
{
    if (app_feedback_pending.load(std::memory_order_relaxed) >= max_commit_app_feedback_pending)
        return false;

    auto surf_data = get_surface(surface_proxy);
    if (!surf_data || !surf_data->app_feedback_via_commit)
        return false;

    auto* globals = ctx.get_global(surf_data->display);
    if (!globals)
        return false;

    bool requested = request_app_presentation_feedback(surf_data, *globals,
                                                      reinterpret_cast<wl_surface*>(surface_proxy));
    if (requested) {
        SPDLOG_TRACE("wl presentation feedback: app requested on commit id={}",
                     wl_proxy_get_id(surface_proxy));
    }

    return requested;
}

bool Wayland::ensure_overlay_data(const std::shared_ptr<surface_data>& surf_data)
{
    if (!surf_data || !surf_data->display || !surf_data->surface)
        return false;

    auto* globals = ctx.get_global(surf_data->display);
    if (!globals)
        return false;

    if (!globals->compositor || !globals->subcompositor || !globals->dmabuf)
        return false;

    {
        std::shared_lock lock(surf_data->m);
        if (surf_data->overlay_surf)
            return true;
    }

    std::unique_lock lock(surf_data->m);
    if (surf_data->overlay_surf)
        return true;

    surf_data->queue = globals->queue;

    if (!surf_data->overlay_surf) {
        surf_data->overlay_surf = wl_compositor_create_surface(globals->compositor);
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(surf_data->overlay_surf), globals->queue);

        wl_region* input_region = wl_compositor_create_region(globals->compositor);
        wl_surface_set_input_region(surf_data->overlay_surf, input_region);
        wl_region_destroy(input_region);

        surf_data->sub_surf = wl_subcompositor_get_subsurface(globals->subcompositor,
                                                              surf_data->overlay_surf,
                                                              surf_data->surface);
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(surf_data->sub_surf), globals->queue);

        if (globals->viewporter)
            surf_data->viewport = wp_viewporter_get_viewport(globals->viewporter, surf_data->overlay_surf);
        if (surf_data->viewport)
            wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(surf_data->viewport), globals->queue);

        if (globals->fractional_scale_manager) {
            surf_data->fractional_scale =
                wp_fractional_scale_manager_v1_get_fractional_scale(
                    globals->fractional_scale_manager, surf_data->overlay_surf);
            wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(surf_data->fractional_scale), globals->queue);
            wp_fractional_scale_v1_add_listener(
                surf_data->fractional_scale, &fractional_scale_listener, surf_data.get());
        }

        wl_subsurface_set_position(surf_data->sub_surf, 0, 0);
        wl_subsurface_place_above(surf_data->sub_surf, surf_data->surface);
        wl_subsurface_set_sync(surf_data->sub_surf);
        surf_data->flush_pending(true);
        SPDLOG_DEBUG("wl overlay created: parent=0x{:x}, overlay=0x{:x}, subsurface=0x{:x}",
                     (uint64_t)surf_data->surface, (uint64_t)surf_data->overlay_surf,
                     (uint64_t)surf_data->sub_surf);
    }

    return true;
}

void Wayland::on_global(void* data, wl_globals& global, wl_registry* registry,
                        uint32_t name, const char* interface, uint32_t version)
{
    if (strcmp(interface, wl_seat_interface.name) != 0)
        return;

    auto* wayland = static_cast<Wayland*>(data);
    if (!wayland)
        return;

    auto seat = std::make_unique<seat_data>();
    seat->seat = reinterpret_cast<wl_seat*>(
        wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 5u)));
    if (!seat->seat)
        return;

    seat->queue = global.queue;
    seat->display = global.display;
    seat->wayland = wayland;
    seat->registry_name = name;
    wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(seat->seat), global.queue);
    if (wl_seat_add_listener(seat->seat, &seat_listener, seat.get()) != 0) {
        seat->destroy();
        return;
    }

    std::lock_guard lock(wayland->seats_m);
    wayland->seats.push_back(std::move(seat));
}

void Wayland::on_global_remove(void* data, wl_globals& global, uint32_t name)
{
    auto* wayland = static_cast<Wayland*>(data);
    if (wayland)
        wayland->remove_seat(name, global.display);
}

void Wayland::on_seat_capabilities(void* data, wl_seat* wl_seat, uint32_t capabilities)
{
    auto* seat = static_cast<seat_data*>(data);
    if (!seat || !wl_seat)
        return;

    if (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) {
        if (seat->keyboard)
            return;

        seat->keyboard = wl_seat_get_keyboard(wl_seat);
        if (!seat->keyboard)
            return;

        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(seat->keyboard), seat->queue);
        if (wl_keyboard_add_listener(seat->keyboard, &keyboard_listener, seat) != 0)
            seat->release_keyboard();
    } else if (seat->keyboard) {
        auto snapshot = seat->set_keyboard(false, os_time_get_nano());
        SPDLOG_DEBUG("wl focus signal: keyboard=false keyboard_entered={} pointer_entered={} presentation={} focused={} seat={}",
                     snapshot.focus.keyboard.active,
                     snapshot.focus.pointer.active,
                     snapshot.focus.presentation.active,
                     snapshot.focus.focused(),
                     snapshot.identifier);
        seat->release_keyboard();
    }
}

void Wayland::on_seat_name(void* data, wl_seat*, const char* name)
{
    auto* seat = static_cast<seat_data*>(data);
    if (!seat || !name)
        return;

    auto snapshot = seat->set_name(name);

    SPDLOG_DEBUG("wl seat name: registry_name={} seat={}", seat->registry_name, snapshot.identifier);
}

static std::vector<uint32_t> collect_keysyms(const seat_data& seat, uint32_t keycode) {
    std::vector<uint32_t> out;
    if (!seat.xkb_state_)
        return out;
    const xkb_keysym_t* syms = nullptr;
    const int n = xkb_state_key_get_syms(seat.xkb_state_, keycode, &syms);
    for (int i = 0; i < n; ++i) {
        if (syms[i] != XKB_KEY_NoSymbol &&
            std::find(out.begin(), out.end(), syms[i]) == out.end())
            out.push_back(syms[i]);
    }
    if (seat.xkb_keymap_) {
        const xkb_layout_index_t layout = xkb_state_key_get_layout(seat.xkb_state_, keycode);
        for (xkb_level_index_t level = 0; level <= 1; ++level) {
            const xkb_keysym_t* lsyms = nullptr;
            const int ln = xkb_keymap_key_get_syms_by_level(seat.xkb_keymap_, keycode, layout, level, &lsyms);
            for (int i = 0; i < ln; ++i) {
                if (lsyms[i] != XKB_KEY_NoSymbol &&
                    std::find(out.begin(), out.end(), lsyms[i]) == out.end())
                    out.push_back(lsyms[i]);
            }
        }
    }
    return out;
}

void Wayland::sync_hotkeys() {
    if (!ipc || !ipc->has_hotkeys())
        return;

    std::vector<uint32_t> all_syms;
    {
        std::lock_guard lock(seats_m);
        for (const auto& seat : seats) {
            std::lock_guard s_lock(seat->state_m);
            if (!seat->focus.keyboard.active)
                continue;
            for (const auto& [_, syms] : seat->pressed_keys) {
                for (uint32_t sym : syms) {
                    if (std::find(all_syms.begin(), all_syms.end(), sym) == all_syms.end())
                        all_syms.push_back(sym);
                }
            }
        }
    }
    ipc->update_hotkeys(all_syms);
}

void Wayland::on_keyboard_keymap(void* data, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size)
{
    auto* seat = static_cast<seat_data*>(data);
    if (fd < 0)
        return;

    if (!seat || format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0) {
        close(fd);
        return;
    }

    char* map_shm = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
    if (map_shm == MAP_FAILED) {
        close(fd);
        return;
    }

    std::lock_guard lock(seat->state_m);
    seat->pressed_keys.clear();
    seat->destroy_xkb();
    seat->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (seat->xkb_ctx) {
        seat->xkb_keymap_ = xkb_keymap_new_from_string(
            seat->xkb_ctx, map_shm, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (seat->xkb_keymap_)
            seat->xkb_state_ = xkb_state_new(seat->xkb_keymap_);
    }

    munmap(map_shm, size);
    close(fd);
}

void Wayland::on_keyboard_enter(void* data, wl_keyboard*, uint32_t serial, wl_surface* surface, wl_array* keys)
{
    auto* seat = static_cast<seat_data*>(data);
    SPDLOG_DEBUG("wl keyboard enter: seat={} serial={} surface=0x{:x}",
                 seat ? seat->identifier() : "unknown", serial, (uint64_t)surface);
    if (seat) {
        auto snapshot = seat->set_keyboard(true, os_time_get_nano());
        if (keys) {
            std::lock_guard lock(seat->state_m);
            seat->pressed_keys.clear();
            const uint32_t* raw_keys = static_cast<const uint32_t*>(keys->data);
            const size_t count = keys->size / sizeof(uint32_t);
            for (size_t i = 0; i < count; ++i) {
                const uint32_t keycode = raw_keys[i] + 8;
                auto syms = collect_keysyms(*seat, keycode);
                if (!syms.empty())
                    seat->pressed_keys[keycode] = std::move(syms);
            }
        }
        SPDLOG_DEBUG("wl focus signal: keyboard=true keyboard_entered={} pointer_entered={} presentation={} focused={} seat={}",
                     snapshot.focus.keyboard.active,
                     snapshot.focus.pointer.active,
                     snapshot.focus.presentation.active,
                     snapshot.focus.focused(),
                     snapshot.identifier);
        if (seat->wayland)
            seat->wayland->sync_hotkeys();
    }
}

void Wayland::on_keyboard_leave(void* data, wl_keyboard*, uint32_t serial, wl_surface* surface)
{
    auto* seat = static_cast<seat_data*>(data);
    SPDLOG_DEBUG("wl keyboard leave: seat={} serial={} surface=0x{:x}",
                 seat ? seat->identifier() : "unknown", serial, (uint64_t)surface);
    if (seat) {
        auto snapshot = seat->set_keyboard(false, os_time_get_nano());
        SPDLOG_DEBUG("wl focus signal: keyboard=false keyboard_entered={} pointer_entered={} presentation={} focused={} seat={}",
                     snapshot.focus.keyboard.active,
                     snapshot.focus.pointer.active,
                     snapshot.focus.presentation.active,
                     snapshot.focus.focused(),
                     snapshot.identifier);
        if (seat->wayland)
            seat->wayland->sync_hotkeys();
    }
}

void Wayland::on_keyboard_key(void* data, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state)
{
    auto* seat = static_cast<seat_data*>(data);
    if (!seat)
        return;

    const uint32_t keycode = key + 8;
    {
        std::lock_guard lock(seat->state_m);
        if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
            auto syms = collect_keysyms(*seat, keycode);
            if (!syms.empty())
                seat->pressed_keys[keycode] = std::move(syms);
        } else {
            seat->pressed_keys.erase(keycode);
        }
    }
    if (seat->wayland)
        seat->wayland->sync_hotkeys();
}

void Wayland::on_keyboard_modifiers(void* data, wl_keyboard*, uint32_t, uint32_t mods_depressed,
                                    uint32_t mods_latched, uint32_t mods_locked, uint32_t group)
{
    auto* seat = static_cast<seat_data*>(data);
    if (!seat)
        return;
    {
        std::lock_guard lock(seat->state_m);
        if (seat->xkb_state_) {
            xkb_state_update_mask(seat->xkb_state_, mods_depressed, mods_latched, mods_locked, 0, 0, group);
            for (auto& [keycode, syms] : seat->pressed_keys)
                syms = collect_keysyms(*seat, keycode);
        }
    }
    if (seat->wayland)
        seat->wayland->sync_hotkeys();
}

void Wayland::on_preferred_scale(void* data, wp_fractional_scale_v1*, uint32_t scale)
{
    auto* surf_data = reinterpret_cast<surface_data*>(data);
    if (!surf_data || scale == 0)
        return;

    surf_data->preferred_scale.store(scale, std::memory_order_release);
    SPDLOG_DEBUG("wl fractional scale changed: preferred_scale={}", scale);
}

void Wayland::on_presentation_feedback_presented(void* data, struct wp_presentation_feedback* feedback,
                                                uint32_t tv_sec_hi, uint32_t tv_sec_lo,
                                                uint32_t tv_nsec, uint32_t refresh,
                                                uint32_t seq_hi, uint32_t seq_lo,
                                                uint32_t flags)
{
    auto* feedback_data = static_cast<presentation_feedback_data*>(data);
    uint64_t tv_sec = (uint64_t(tv_sec_hi) << 32) | tv_sec_lo;
    uint64_t seq = (uint64_t(seq_hi) << 32) | seq_lo;
    uint64_t presented_ns = tv_sec * 1000000000ULL + tv_nsec;
    bool app_sample = false;
    if (feedback_data) {
        app_sample = true;
        uint64_t app_sample_seq = seq;
        if (feedback_data->wayland) {
            std::lock_guard lock(feedback_data->wayland->app_feedback_m);
            app_sample = feedback_data->wayland->last_app_presented_ns != presented_ns ||
                         feedback_data->wayland->last_app_output_seq != seq;
            if (app_sample) {
                feedback_data->wayland->last_app_presented_ns = presented_ns;
                feedback_data->wayland->last_app_output_seq = seq;
                app_sample_seq = feedback_data->wayland->app_seq++;
            }
        }

        if (auto ipc = feedback_data->ipc.lock()) {
            if (refresh > 0)
                ipc->refresh_ns.store(refresh, std::memory_order_relaxed);
            auto sample_seq = refresh > 0 ? presented_ns / refresh : seq;
            ipc->add_to_queue(SampleType::Refresh, sample_seq, presented_ns);
            if (app_sample)
                ipc->add_to_queue(SampleType::App, app_sample_seq, presented_ns);
        }
        if (feedback_data->wayland) {
            feedback_data->wayland->set_presentation_focus(true, os_time_get_nano());
        }
    }

    SPDLOG_TRACE("wl presentation feedback: app presented={}.{:09} refresh={} seq={} flags=0x{:x} app_sample={}",
                 tv_sec, tv_nsec, refresh, seq, flags, app_sample);

    if (feedback_data && feedback_data->wayland)
        feedback_data->wayland->release_app_feedback_request();
    wp_presentation_feedback_destroy(feedback);
    delete feedback_data;
}

void Wayland::on_presentation_feedback_discarded(void* data, struct wp_presentation_feedback* feedback)
{
    auto* feedback_data = static_cast<presentation_feedback_data*>(data);
    if (feedback_data && feedback_data->wayland) {
        auto* wayland = feedback_data->wayland;
        wayland->app_feedback_discarded.fetch_add(1, std::memory_order_relaxed);

        auto now = os_time_get_nano();
        auto last_log = wayland->last_app_feedback_discard_log_ns.load(std::memory_order_acquire);
        if (now - last_log > 1000000000ULL &&
            wayland->last_app_feedback_discard_log_ns.compare_exchange_strong(last_log, now, std::memory_order_acq_rel)) {
            auto discarded = wayland->app_feedback_discarded.exchange(0, std::memory_order_acq_rel);
            SPDLOG_TRACE("wl presentation feedback: app discarded count={}", discarded);
        }

        wayland->release_app_feedback_request();
    }
    wp_presentation_feedback_destroy(feedback);
    delete feedback_data;
}

void Wayland::release_to_server(shm_buffer* buf)
{
    if (!buf->ipc || buf->idx < 0 || !buf->dmabuf_fd)
        return;

    if (!buf->ipc->connected.load(std::memory_order_acquire))
        return;

    auto fd = IPCClient::export_dmabuf_sync_file(buf->dmabuf_fd.get());
    if (!fd)
        return;

    buf->ipc->frame_ready(buf->idx, std::move(fd), buf->generation);
}

void Wayland::buffer_release(void* data, wl_buffer*)
{
    auto* buf = reinterpret_cast<shm_buffer*>(data);
    if (!buf)
        return;

    buf->busy.store(false, std::memory_order_release);
    release_to_server(buf);
}

void Wayland::destroy_wayland_objects()
{
    std::vector<std::shared_ptr<surface_data>> surface_list;
    {
        std::unique_lock lock(surf_m);
        for (auto& [_, surf_data] : surfaces) {
            if (surf_data)
                surface_list.push_back(surf_data);
        }
        surfaces.clear();

        for (auto& [_, surf_data] : egl_surfaces) {
            if (surf_data)
                surface_list.push_back(surf_data);
        }
        egl_surfaces.clear();
        cached_surface.reset();
    }

    active_surface.reset();
    for (auto& surf_data : surface_list)
        surf_data->destroy_wayland_objects();

    {
        std::lock_guard lock(seats_m);
        seats.clear();
    }
}

void Wayland::remove_seat(uint32_t name, wl_display* display)
{
    {
        std::lock_guard lock(seats_m);
        for (auto it = seats.begin(); it != seats.end();) {
            auto& seat = *it;
            if (seat->registry_name == name && seat->display == display) {
                seat->destroy();
                it = seats.erase(it);
            } else {
                ++it;
            }
        }
    }

    update_focus();
}

void Wayland::update_import(const std::shared_ptr<surface_data>& surf_data)
{
    if (!surf_data || !surf_data->display)
        return;

    std::unique_lock lock(surf_data->m);
    auto* globals = ctx.get_global(surf_data->display);
    if (!globals || !globals->dmabuf)
        return;

    Fdinfo next_fdinfo;
    uint64_t generation = 0;
    bool unsupported_transport = false;
    {
        std::lock_guard lock(ipc->m);
        generation = ipc->import_generation.load(std::memory_order_acquire);
        if (generation == imported_generation && !surf_data->buffers.empty())
            return;

        if (ipc->fdinfo.dmabuf_buffer.empty())
            return;

        if (ipc->fdinfo.opaque_size > 0) {
            unsupported_transport = true;
            ipc->fdinfo = {};
        } else {
            next_fdinfo = std::move(ipc->fdinfo);
            ipc->fdinfo = {};
        }
    }

    if (unsupported_transport) {
        SPDLOG_DEBUG("wl dmabuf import rejected opaque-fd transport");
        ipc->clear_frames();
        ipc->send_import_failed();
        return;
    }

    fdinfo = std::move(next_fdinfo);
    if (surf_data->overlay_surf && surf_data->attached) {
        wl_surface_attach(surf_data->overlay_surf, nullptr, 0, 0);
        wl_surface_commit(surf_data->overlay_surf);
        wl_display_flush(surf_data->display);
        wl_display_roundtrip_queue(surf_data->display, globals->queue);
        surf_data->attached = false;
    }
    surf_data->buffers.clear();
    ipc->clear_frames();

    for (auto [idx, dmabuf] : enumerate(fdinfo.dmabuf_buffer)) {
        std::shared_ptr<shm_buffer> buf = std::make_shared<shm_buffer>();
        buf->ipc = ipc.get();
        buf->idx = idx;
        buf->generation = generation;
        buf->dmabuf_fd = unique_fd::adopt(dup(dmabuf.get()));
        buf->width = fdinfo.w;
        buf->height = fdinfo.h;
        buf->stride = fdinfo.stride;
        buf->offset = fdinfo.dmabuf_offset;
        buf->modifier = fdinfo.modifier;
        auto* params = zwp_linux_dmabuf_v1_create_params(globals->dmabuf);
        zwp_linux_buffer_params_v1_add(params, dmabuf.get(), 0, fdinfo.dmabuf_offset,
                                       fdinfo.stride, fdinfo.modifier >> 32,
                                       fdinfo.modifier & 0xffffffff);

        buf->buffer = zwp_linux_buffer_params_v1_create_immed(params, fdinfo.w,
                                                              fdinfo.h,
                                                              fdinfo.fourcc, 0);

        wl_buffer_add_listener(buf->buffer, &Wayland::buffer_listener, buf.get());

        zwp_linux_buffer_params_v1_destroy(params);
        surf_data->buffers.push_back(std::move(buf));
    }

    imported_generation = generation;
    surf_data->flush_pending(true);

    for (auto& buf : surf_data->buffers)
        release_to_server(buf.get());
}

void Wayland::dispatch_events(const std::shared_ptr<surface_data>& surf_data)
{
    if (!surf_data || !surf_data->display)
        return;

    auto* globals = ctx.get_global(surf_data->display);
    if (!globals || !globals->queue)
        return;

    // Callbacks can queue requests, such as destroying presentation feedback.
    if (wl_display_dispatch_queue_pending(surf_data->display, globals->queue) > 0)
        surf_data->flush_pending(true);

    update_focus();
}

void Wayland::update_focus()
{
    bool is_focused = false;
    bool keyboard_active = false;
    bool pointer_active = false;
    bool presentation_active = false;
    std::vector<std::string> focused_seats;
    uint64_t now = os_time_get_nano();
    {
        std::lock_guard lock(seats_m);
        for (auto& seat : seats) {
            auto snapshot = seat->update(now);
            keyboard_active |= snapshot.focus.keyboard.active;
            pointer_active |= snapshot.focus.pointer.active;
            presentation_active |= snapshot.focus.presentation.active;
            if (snapshot.focus.focused())
                focused_seats.push_back(snapshot.identifier);
        }
    }

    is_focused = !focused_seats.empty();
    if (ipc) {
        if (ipc->set_focused_seats(focused_seats)) {
            SPDLOG_DEBUG("wl focus changed: focused={} seats={} keyboard={} pointer={} presentation={}",
                         is_focused, join_strings(focused_seats, ","),
                         keyboard_active, pointer_active, presentation_active);
        }
    }
}

void Wayland::set_presentation_focus(bool active, uint64_t time_ns)
{
    {
        std::lock_guard lock(seats_m);
        for (auto& seat : seats)
            seat->set_presentation(active, time_ns);
    }

    update_focus();
}

std::shared_ptr<shm_buffer> Wayland::present(const std::shared_ptr<surface_data>& surf_data)
{
    if (!surf_data || !surf_data->overlay_surf)
        return nullptr;

    std::unique_lock lock(surf_data->m);

    if (surf_data->buffers.empty())
        return nullptr;

    int idx = ipc->next_frame(imported_generation);
    if (idx < 0 || static_cast<size_t>(idx) >= surf_data->buffers.size())
        return nullptr;

    auto slot = surf_data->buffers[idx];
    if (!slot || !slot->buffer)
        return nullptr;

    bool expected = false;
    if (!slot->busy.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        SPDLOG_DEBUG("wl dmabuf slot {} is still busy", idx);
        return nullptr;
    }

    int dst_width = slot->width;
    int dst_height = slot->height;
    uint32_t scale = surf_data->preferred_scale.load(std::memory_order_acquire);
    if (scale == 0)
        scale = 120;
    if (surf_data->viewport) {
        dst_width = std::max(1, static_cast<int>((uint64_t(slot->width) * 120 + scale - 1) / scale));
        dst_height = std::max(1, static_cast<int>((uint64_t(slot->height) * 120 + scale - 1) / scale));
        wp_viewport_set_destination(surf_data->viewport, dst_width, dst_height);
    }
    if (surf_data->sub_surf) {
        const auto [res_w, res_h] = ipc->resolution_dims();
        if (res_w > 0 && res_h > 0) {
            const int logical_w = std::max(1, static_cast<int>((uint64_t(res_w) * 120 + scale - 1) / scale));
            const int logical_h = std::max(1, static_cast<int>((uint64_t(res_h) * 120 + scale - 1) / scale));
            const int max_x = std::max(0, logical_w - dst_width);
            const int max_y = std::max(0, logical_h - dst_height);
            int sub_x = 0;
            int sub_y = 0;
            if (dst_width < logical_w || dst_height < logical_h) {
                switch (ipc->hud_position()) {
                case HudPosition::TopLeft:
                    break;
                case HudPosition::TopCenter:
                    sub_x = max_x / 2; break;
                case HudPosition::TopRight:
                    sub_x = max_x; break;
                case HudPosition::MiddleLeft:
                    sub_y = max_y / 2; break;
                case HudPosition::MiddleRight:
                    sub_x = max_x; sub_y = max_y / 2; break;
                case HudPosition::BottomLeft:
                    sub_y = max_y; break;
                case HudPosition::BottomCenter:
                    sub_x = max_x / 2; sub_y = max_y; break;
                case HudPosition::BottomRight:
                    sub_x = max_x; sub_y = max_y; break;
                case HudPosition::Count:
                    break;
                }
            }
            if (sub_x != surf_data->last_sub_x || sub_y != surf_data->last_sub_y) {
                wl_subsurface_set_position(surf_data->sub_surf, sub_x, sub_y);
                surf_data->last_sub_x = sub_x;
                surf_data->last_sub_y = sub_y;
            }
        }
    }
    wl_surface_attach(surf_data->overlay_surf, slot->buffer, 0, 0);
    wl_surface_damage(surf_data->overlay_surf, 0, 0, slot->width, slot->height);
    wl_surface_damage_buffer(surf_data->overlay_surf, 0, 0, slot->width, slot->height);
    wl_surface_commit(surf_data->overlay_surf);
    surf_data->flush_pending(true);
    surf_data->attached = true;

    return slot;
}

void Wayland::detach(const std::shared_ptr<surface_data>& surf_data, bool wait_for_server)
{
    if (!surf_data)
        return;

    std::unique_lock lock(surf_data->m);
    ipc->clear_frames();
    for (auto& buf : surf_data->buffers) {
        if (buf)
            buf->busy.store(false, std::memory_order_release);
    }

    if (!surf_data->overlay_surf || !surf_data->attached)
        return;

    wl_surface_attach(surf_data->overlay_surf, nullptr, 0, 0);
    wl_surface_commit(surf_data->overlay_surf);
    wl_display_flush(surf_data->display);
    if (wait_for_server) {
        auto* globals = ctx.get_global(surf_data->display);
        if (globals && globals->queue)
            wl_display_roundtrip_queue(surf_data->display, globals->queue);
    }
    surf_data->attached = false;
}

void Wayland::run_thread(std::shared_ptr<surface_data> surf_data)
{
    while (!quit.load()) {
        dispatch_events(surf_data);
        if (!ipc->connected.load(std::memory_order_acquire)) {
            detach(surf_data);
        } else {
            if (!ipc->layer_output() && !ipc->inject_output() && ensure_overlay_data(surf_data)) {
                update_import(surf_data);
                present(surf_data);
            }
        }

        if (surf_data && surf_data->display && surf_data->flush_pending(false)) {
            if (wl_display_flush(surf_data->display) < 0 && errno == EAGAIN)
                surf_data->flush_pending(true);
        }

        if (quit.load())
            break;

        std::chrono::nanoseconds sleep = std::chrono::milliseconds(100);
        if (ipc->connected.load(std::memory_order_acquire))
            sleep = std::chrono::nanoseconds(ipc->refresh_ns.load(std::memory_order_relaxed));
        std::this_thread::sleep_for(sleep);
    }
}
