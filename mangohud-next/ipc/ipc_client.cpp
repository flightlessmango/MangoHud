#include "ipc.h"
#include "ipc_client.h"
#include "../client/layer.h"
#include "ipc_abi_hash.h"

#include <chrono>
#include <cstdlib>
#include <spdlog/cfg/env.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <ranges>
#include "file_utils.h"
#include "process_filter.h"

IPCClient::IPCClient(Backend api_) : api(api_){
    auto console = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
    auto spdlog_sink = std::make_shared<spdlogSink>(this);
    logger = std::make_shared<spdlog::logger>("MANGOHUD", spdlog::sinks_init_list{console, spdlog_sink});
    spdlog::set_default_logger(logger);
#ifdef DEBUG
    spdlog::set_level(spdlog::level::level_enum::debug);
#else
    spdlog::set_level(spdlog::level::level_enum::info);
#endif
    spdlog::cfg::load_env_levels();
    if (const char* level = std::getenv("MANGOHUD_LOG_LEVEL"))
        spdlog::cfg::helpers::load_levels(level);
    SPDLOG_DEBUG("init dbus client");
    // Gamescope always sets GAMESCOPE_WAYLAND_DISPLAY for its nested compositor;
    // WAYLAND_DISPLAY is set only with --expose-wayland.
    const char* display = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
    gamescopeSession = display && *display;
    if (!display || !*display)
        display = std::getenv("WAYLAND_DISPLAY");
    if (display && *display)
        waylandDisplay = display;
}

void IPCClient::set_client_info(ClientInfo info) {
    std::lock_guard lock(client_info_mtx);
    client_info = std::move(info);
}

IPCClient::ClientInfo IPCClient::get_client_info() const {
    std::lock_guard lock(client_info_mtx);
    return client_info;
}

void IPCClient::start(int image_count) {
    if (thread.joinable())
        return;

    quit.store(false);
    buffer_size = image_count;
    thread = std::thread([this] { bus_thread(); });
}

int IPCClient::on_config(sd_bus_message* m, void* userdata, sd_bus_error*) {
    SPDLOG_DEBUG("got config");
    auto* self = static_cast<IPCClient*>(userdata);
    double fps_limit = 0;
    int layer_output = 0;
    int inject_output = 0;
    uint32_t hud_pos = 0;
    int r = sd_bus_message_read(m, "dbbu", &fps_limit, &layer_output, &inject_output, &hud_pos);
    if (r <= 0) {
        SPDLOG_ERROR("config parse: {} ({})", r, strerror(-r));
        return 0;
    }

    std::vector<std::pair<std::string, std::string>> bindings;
    r = sd_bus_message_enter_container(m, 'a', "(ss)");
    if (r >= 0) {
        for (;;) {
            const char* action = nullptr;
            const char* spec = nullptr;
            r = sd_bus_message_read(m, "(ss)", &action, &spec);
            if (r <= 0)
                break;
            if (action && spec)
                bindings.emplace_back(action, spec);
        }
        sd_bus_message_exit_container(m);
    }

    self->inject_output_.store(inject_output != 0, std::memory_order_release);
    self->layer_output_.store(layer_output != 0, std::memory_order_release);
    if (hud_pos < static_cast<uint32_t>(HudPosition::Count))
        self->hud_position_.store(hud_pos, std::memory_order_release);
    {
        std::lock_guard lock(self->m);
        self->fps_limit = fps_limit;
    }
    {
        std::lock_guard lock(self->hotkey_mtx);
        self->hotkey_tracker_.set_bindings(bindings);
        self->has_hotkeys_.store(self->hotkey_tracker_.has_bindings(), std::memory_order_release);
    }

    return 0;
}

void IPCClient::clear_hotkeys_state() {
    std::lock_guard lock(hotkey_mtx);
    hotkey_tracker_.clear_pressed();
}

void IPCClient::update_hotkeys(const std::vector<uint32_t>& pressed_keysyms) {
    if (!connected.load(std::memory_order_acquire) || !has_hotkeys_.load(std::memory_order_acquire))
        return;

    std::vector<mangohud_hotkeys::HotkeyAction> triggered;
    {
        std::lock_guard lock(hotkey_mtx);
        triggered = hotkey_tracker_.update_pressed(pressed_keysyms);
    }
    for (const auto action : triggered) {
        std::string name = mangohud_hotkeys::action_name(action);
        if (name.empty())
            continue;
        post([this, name = std::move(name)] {
            if (!bus)
                return;
            int r = sd_bus_emit_signal(bus, kObjPath, kIface, "hotkey_action", "s", name.c_str());
            if (r < 0) {
                SPDLOG_DEBUG("hotkey_action signal failed: {} ({})", r, strerror(-r));
                bus_failed = true;
            }
        });
    }
}

int IPCClient::on_incompatible(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* self = static_cast<IPCClient*>(userdata);
    incompatible.store(true);
    SPDLOG_ERROR("IPC ABI mismatch. Restart game/client and server.");
    self->connected.store(false);
    self->quit.store(true);
    self->bus_failed = true;
    return 0;
}

int IPCClient::on_bus_disconnected(sd_bus_message* m, void* userdata, sd_bus_error*) {
    (void)m;

    auto* self = static_cast<IPCClient*>(userdata);
    SPDLOG_DEBUG("IPC server disconnected");
    self->connected.store(false);
    self->bus_failed = true;
    return 0;
}

int IPCClient::on_dmabuf(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* self = static_cast<IPCClient*>(userdata);
    SPDLOG_DEBUG("got dmabuf");
    Fdinfo fdinfo{};

    int r = sd_bus_message_read(
        m,
        "ttuuutttuu",
        &fdinfo.generation,
        &fdinfo.modifier,
        &fdinfo.dmabuf_offset,
        &fdinfo.stride,
        &fdinfo.fourcc,
        &fdinfo.plane_size,
        &fdinfo.opaque_size,
        &fdinfo.opaque_offset,
        &fdinfo.w,
        &fdinfo.h
    );

    if (r < 0) {
        SPDLOG_DEBUG("sd_bus_message_read header {} ({})", r, strerror(-r));
        return r;
    }

    r = sd_bus_message_enter_container(m, 'a', "(hh)");
    if (r < 0) {
        SPDLOG_DEBUG("sd_bus_message_enter_container array {} ({})", r, strerror(-r));
        return r;
    }

    for (;;) {
        int gbm_fd = -1;
        int opaque_fd = -1;

        r = sd_bus_message_read(m, "(hh)", &gbm_fd, &opaque_fd);
        if (r < 0) {
            SPDLOG_DEBUG("sd_bus_message_read (hh) {} ({})", r, strerror(-r));
            sd_bus_message_exit_container(m);
            return r;
        }
        if (r == 0) {
            break;
        }

        unique_fd d = unique_fd::dup(gbm_fd);
        unique_fd o = unique_fd::dup(opaque_fd);
        if (!d || !o) {
            SPDLOG_ERROR("on_dmabuf dup failed");
            return 0;
        }

        fdinfo.dmabuf_buffer.push_back(std::move(d));
        fdinfo.opaque_buffer.push_back(std::move(o));
    }

    r = sd_bus_message_exit_container(m);
    if (r < 0) {
        SPDLOG_ERROR("sd_bus_message_exit_container array {} ({})", r, strerror(-r));
        return r;
    }

    {
        std::scoped_lock lock(self->m, self->sync_mtx);
        const auto generation = fdinfo.generation;
        self->fdinfo = std::move(fdinfo);
        self->frame_queue.clear();
        self->last_hud_frame = {};
        self->import_generation.store(generation, std::memory_order_release);
        SPDLOG_DEBUG("Received HUD pool: generation={}", generation);
    }

    return 0;
}

void IPCClient::disconnect_bus() {
    if (dmabuf_slot) {
        sd_bus_slot_unref(dmabuf_slot);
        dmabuf_slot = nullptr;
    }
    if (config_slot) {
        sd_bus_slot_unref(config_slot);
        config_slot = nullptr;
    }
    if (frame_slot) {
        sd_bus_slot_unref(frame_slot);
        frame_slot = nullptr;
    }
    if (incompatible_slot) {
        sd_bus_slot_unref(incompatible_slot);
        incompatible_slot = nullptr;
    }
    if (disconnected_slot) {
        sd_bus_slot_unref(disconnected_slot);
        disconnected_slot = nullptr;
    }

    if (bus) {
        sd_bus_flush_close_unref(bus);
        bus = nullptr;
    }
}

bool IPCClient::connect_bus() {
    disconnect_bus();
    int fd = request_fd_from_server();
    if (fd < 0)
        return false;

    sd_bus *b = nullptr;
    int r = sd_bus_new(&b);
    if (r < 0) {
        SPDLOG_ERROR("sd_bus_new: {} ({})", r, strerror(-r));
        return false;
    }

    r = sd_bus_set_fd(b, fd, fd);
    if (r < 0) {
        SPDLOG_ERROR("sd_bus_set_fd: {} ({})", r, strerror(-r));
        sd_bus_unref(b);
        return false;
    }

    r = sd_bus_start(b);
    if (r < 0) {
        SPDLOG_ERROR("sd_bus_start: {} ({})", r, strerror(-r));
        sd_bus_unref(b);
        return false;
    }

    std::string match_dmabuf =
        "type='signal',"
        "path='" + std::string(kObjPath) + "',"
        "interface='" + std::string(kIface) + "',"
        "member='dmabuf'";

    r = sd_bus_add_match(b, &dmabuf_slot, match_dmabuf.c_str(), &IPCClient::on_dmabuf, this);
    if (r < 0) {
        SPDLOG_ERROR("match dmabuf: {} ({})", r, strerror(-r));
        sd_bus_unref(b);
        return false;
    }

    std::string match_config =
        "type='signal',"
        "path='" + std::string(kObjPath) + "',"
        "interface='" + std::string(kIface) + "',"
        "member='config'";

    r = sd_bus_add_match(b, &config_slot, match_config.c_str(), &IPCClient::on_config, this);
    if (r < 0) {
        SPDLOG_ERROR("match config: {} ({})", r, strerror(-r));
        sd_bus_unref(b);
        return false;
    }

    std::string match_frame =
        "type='signal',"
        "path='" + std::string(kObjPath) + "',"
        "interface='" + std::string(kIface) + "',"
        "member='frame_ready'";

    r = sd_bus_add_match(b, &frame_slot, match_frame.c_str(), &IPCClient::on_frame, this);
    if (r < 0) {
        SPDLOG_ERROR("frame config: {} ({})", r, strerror(-r));
        sd_bus_unref(b);
        return false;
    }

    std::string match_incompatible =
        "type='signal',"
        "path='" + std::string(kObjPath) + "',"
        "interface='" + std::string(kIface) + "',"
        "member='incompatible'";

    r = sd_bus_add_match(b, &incompatible_slot, match_incompatible.c_str(), &IPCClient::on_incompatible, this);
    if (r < 0) {
        SPDLOG_ERROR("match incompatible: {} ({})", r, strerror(-r));
        sd_bus_unref(b);
        return false;
    }

    std::string match_disconnected =
        "type='signal',"
        "sender='org.freedesktop.DBus.Local',"
        "path='/org/freedesktop/DBus/Local',"
        "interface='org.freedesktop.DBus.Local',"
        "member='Disconnected'";

    r = sd_bus_add_match(b, &disconnected_slot, match_disconnected.c_str(), &IPCClient::on_bus_disconnected, this);
    if (r < 0) {
        SPDLOG_ERROR("match disconnected: {} ({})", r, strerror(-r));
        sd_bus_unref(b);
        return false;
    }

    bus_failed = false;
    bus = b;
    return true;
}

void IPCClient::run_bus() {
    using Clock = std::chrono::steady_clock;
    auto next_flush = Clock::now();
    while (!quit.load() && !bus_failed) {
        int r;
        do {
            r = sd_bus_process(bus, nullptr);
        } while (r > 0 && !quit.load() && !bus_failed);
        if (r < 0) {
            SPDLOG_DEBUG("sd_bus_process {} ({})", r, strerror(-r));
            break;
        }
        if (quit.load() || bus_failed)
            break;
        const auto now = Clock::now();
        if (now >= next_flush) {
            push_queue();
            next_flush = now + std::chrono::milliseconds(10);
        }
        process_work();
        if (quit.load() || bus_failed)
            break;
        const auto remaining = next_flush - Clock::now();
        const auto timeout = std::max<int64_t>(0,
            std::chrono::ceil<std::chrono::microseconds>(remaining).count());
        r = sd_bus_wait(bus, static_cast<uint64_t>(timeout));
        if (r < 0 && r != -EINTR) {
            if (!quit.load())
                SPDLOG_ERROR("IPC wait failed: {}", strerror(-r));
            break;
        }
    }
}

void IPCClient::bus_thread() {
    pthread_setname_np(pthread_self(), "mangohud_dbus");
    while (!quit.load()) {
        connected.store(false);
        disconnect_bus();

        if (!connect_bus()) {
            for (int i = 0; i < 100 && !quit.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        SPDLOG_DEBUG("IPC connected");
        on_connect();
        run_bus();

        if (!quit.load()) {
            connected.store(false);
            SPDLOG_DEBUG("IPC disconnected, reconnecting");
        }
    }

    disconnect_bus();
    SPDLOG_DEBUG("IPC client thread exit");
}

void IPCClient::stop() {
    quit.store(true);
    if (thread.joinable()) thread.join();
}

bool IPCClient::on_connect() {
    post([this] {
        int r = 0;
        sd_bus_message *msg = nullptr;
        r = sd_bus_message_new_signal(bus, &msg, kObjPath, kIface, "on_connect");
        if (r < 0) {
            SPDLOG_ERROR("sd_bus_message_new_signal {} ({})", r, strerror(-r));
            return false;
        }

        int32_t raw_api = static_cast<int32_t>(api);
        uint64_t abi_hash = MANGOHUD_IPC_ABI_HASH;
        const auto info = get_client_info();

        r = sd_bus_message_append(
            msg,
            "tsxiisssbb",
            abi_hash,
            info.engineName.c_str(),
            info.renderMinor,
            (buffer_size),
            raw_api,
            info.vulkanDriver.c_str(),
            info.gpuName.c_str(),
            waylandDisplay.c_str(),
            static_cast<int>(gamescopeSession),
            static_cast<int>(waylandSurface)
        );

        r = sd_bus_send(bus, msg, nullptr);
        sd_bus_message_unref(msg);

        if (r < 0) {
            SPDLOG_ERROR("sd_bus_send {} ({})", r, strerror(-r));
            return false;
        }

        {
            std::lock_guard lock(sync_mtx);
            for (int i = 0; i < buffer_size; i++)
                frame_queue.push_back({i, unique_fd::adopt(-1)});
        }

        uint32_t width = 0;
        uint32_t height = 0;
        {
            std::lock_guard lock(m);
            width = resolution_width;
            height = resolution_height;
        }

        if (width && height && send_resolution_signal(width, height)) {
            std::lock_guard lock(m);
            sent_resolution_width = width;
            sent_resolution_height = height;
        }

        return true;
    });

    connected.store(true);
    return true;
}

bool IPCClient::send_resolution_signal(uint32_t width, uint32_t height) {
    sd_bus_message* m = nullptr;
    int r = sd_bus_message_new_signal(bus, &m, kObjPath, kIface, "resolution");
    if (r < 0) {
        SPDLOG_ERROR("resolution: new_signal {} ({})", r, strerror(-r));
        return false;
    }

    r = sd_bus_message_append(m, "uu", width, height);
    if (r < 0) {
        SPDLOG_ERROR("resolution: append {} ({})", r, strerror(-r));
        sd_bus_message_unref(m);
        return false;
    }

    r = sd_bus_send(bus, m, nullptr);
    sd_bus_message_unref(m);
    if (r < 0) {
        SPDLOG_ERROR("resolution: send {} ({})", r, strerror(-r));
        return false;
    }

    return true;
}

void IPCClient::send_resolution(uint32_t width, uint32_t height) {
    if (!width || !height)
        return;

    {
        std::lock_guard lock(m);
        resolution_width = width;
        resolution_height = height;

        if (!connected.load() ||
            (sent_resolution_width == width && sent_resolution_height == height)) {
            return;
        }
    }

    post([this, width, height] {
        if (!send_resolution_signal(width, height))
            return;

        std::lock_guard lock(m);
        sent_resolution_width = width;
        sent_resolution_height = height;
    });
}

int IPCClient::push_queue() {
    if (!connected.load())
        return 0;

    // Swap inside posted work so queued sends cannot reuse an in-flight buffer.
    post([this] {
        int count = 0;
        uint64_t dropped = 0;
        {
            std::unique_lock lock(samples_mtx);
            if (samples_count.load(std::memory_order_relaxed) == 0)
                return 0;

            std::swap(samples_active, samples_pending);
            count = samples_count.exchange(0, std::memory_order_relaxed);
            dropped = samples_dropped.exchange(0, std::memory_order_relaxed);
        }

        if (dropped != 0)
            SPDLOG_ERROR("IPC sample queue overflow: dropped {} samples (capacity {})",
                         dropped, samples_pending->size());

        const auto focused_seats = snapshot(this->focused_seats, focused_seats_mtx);
        sd_bus_message* m = nullptr;

        int r = sd_bus_message_new_signal(bus, &m, kObjPath, kIface, "frame_samples");
        if (r < 0) {
            SPDLOG_ERROR("push_queue: new_signal {} ({})", r, strerror(-r));
            return r;
        }

        // TODO: Separate focus and HDR status updates from frame samples to keep frame messages lightweight.
        r = sd_bus_message_append(m, "bi", static_cast<int>(x11_focused.load()),
                                  static_cast<int32_t>(hdr_status.load()));
        if (r < 0) {
            SPDLOG_ERROR("push_queue: append focus and HDR status {} ({})", r, strerror(-r));
            sd_bus_message_unref(m);
            return r;
        }

        r = sd_bus_message_open_container(m, 'a', "s");
        if (r < 0) {
            SPDLOG_ERROR("push_queue: open focused seats {} ({})", r, strerror(-r));
            sd_bus_message_unref(m);
            return r;
        }

        for (const auto& seat : focused_seats) {
            r = sd_bus_message_append(m, "s", seat.c_str());
            if (r < 0) {
                SPDLOG_ERROR("push_queue: append focused seat {} ({})", r, strerror(-r));
                sd_bus_message_unref(m);
                return r;
            }
        }

        r = sd_bus_message_close_container(m);
        if (r < 0) {
            SPDLOG_ERROR("push_queue: close focused seats {} ({})", r, strerror(-r));
            sd_bus_message_unref(m);
            return r;
        }

        r = sd_bus_message_open_container(m, 'a', "(ytt)");
        if (r < 0) {
            SPDLOG_ERROR("push_queue: open_container {} ({})", r, strerror(-r));
            sd_bus_message_unref(m);
            return r;
        }

        for (auto& [type, seq, now] : *samples_pending | std::views::take(count)) {
            r = sd_bus_message_append(m, "(ytt)", (uint8_t)type, (uint64_t)seq, (uint64_t)now);
            if (r < 0) {
                SPDLOG_ERROR("push_queue: append {} ({})", r, strerror(-r));
                sd_bus_message_unref(m);
                return r;
            }
        }

        r = sd_bus_message_close_container(m);
        if (r < 0) {
            SPDLOG_ERROR("push_queue: close_container {} ({})", r, strerror(-r));
            sd_bus_message_unref(m);
            return r;
        }

        r = sd_bus_send(bus, m, nullptr);
        if (r < 0) {
            SPDLOG_ERROR("push_queue: sd_bus_send {} ({})", r, strerror(-r));
            sd_bus_message_unref(m);
            bus_failed = true;
            return r;
        }

        sd_bus_message_unref(m);
        return 0;
    });

    return 0;
}

int IPCClient::request_fd_from_server() {
    sd_bus *bus_ = nullptr;
    int r = sd_bus_open_user(&bus_);
    if (r < 0) {
        SPDLOG_ERROR("sd_bus_open_user {} ({})", r, strerror(-r));
        return r;
    }

    sd_bus_message *m = nullptr;
    sd_bus_message *reply = nullptr;
    r = sd_bus_message_new_method_call(bus_, &m, kBusName, kObjPath, kIface, "request_fd");
    if (r < 0) {
        SPDLOG_ERROR("sd_bus_message_new_method_call: {} ({})", r, strerror(-r));
        return -1;
    }

    r = sd_bus_call(bus_, m, 0, nullptr, &reply);

    if (r < 0) {
        SPDLOG_ERROR("sd_bus_call {} ({})", r, strerror(-r));
        sd_bus_message_unref(reply);
        sd_bus_message_unref(m);
        sd_bus_unref(bus_);
        return -1;
    }

    int fd_msg = -1;
    r = sd_bus_message_read(reply, "h", &fd_msg);
    if (r < 0) {
        SPDLOG_ERROR("sd_bus_message_read {} ({})", r, strerror(-r));
        sd_bus_message_unref(reply);
        sd_bus_message_unref(m);
        sd_bus_unref(bus_);
        return -1;
    }

    int fd_copy = dup(fd_msg);
    if (fd_copy < 0) {
        SPDLOG_ERROR("dup failed {} ({})", errno, strerror(errno));
        sd_bus_message_unref(reply);
        sd_bus_message_unref(m);
        sd_bus_unref(bus_);
        return -1;
    }

    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
    sd_bus_unref(bus_);

    return fd_copy;
}

void IPCClient::send_spdlog(const int level, const char* file, const int line, const std::string& text) {
    if (!bus)
        return;

    post([this, level, file, line, text] {
        int r = 0;
        {
            std::lock_guard<std::mutex> lock(bus_mtx);
            r = sd_bus_emit_signal(
                bus,
                kObjPath,
                kIface,
                "spdlog",
                "isis",
                level,
                file,
                line,
                text.c_str()
            );
        }

        if (r < 0) {
            bus_failed = true;
            return;
        }
    });
}

void IPCClient::send_import_failed() {
    {
        std::lock_guard lock(m);
        fdinfo = {};
        import_generation.fetch_add(1, std::memory_order_release);
    }

    if (!bus)
        return;

    post([this] {
        int r = sd_bus_emit_signal(
            bus,
            kObjPath,
            kIface,
            "import_failed",
            ""
        );
        if (r < 0) {
            SPDLOG_ERROR("send_import_failed {} ({})", r, strerror(-r));
            bus_failed = true;
        }
    });
}

void IPCClient::process_work() {
    auto work = take(work_q, work_mtx);
    while (!work.empty() && !quit.load() && !bus_failed) {
        auto task = std::move(work.front());
        work.pop();
        task();
    }
}

unique_fd IPCClient::export_dmabuf_sync_file(int dmabuf_fd, bool write)
{
    dma_buf_export_sync_file data{};
    data.flags = write ? DMA_BUF_SYNC_WRITE : DMA_BUF_SYNC_READ;
    data.fd = -1;

    if (ioctl(dmabuf_fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &data) != 0) {
        SPDLOG_ERROR("DMA_BUF_IOCTL_EXPORT_SYNC_FILE failed: errno={}", errno);
        return {};
    }
    if (data.fd < 0) {
        SPDLOG_ERROR("DMA_BUF_IOCTL_EXPORT_SYNC_FILE returned invalid fd");
        return {};
    }
    return unique_fd::adopt(data.fd);
}

void IPCClient::frame_ready(int idx, unique_fd fd, uint64_t generation) {
    if (idx < 0 || !fd)
        return;

    post([this, idx, generation, fd = std::move(fd)]() {
        int r = sd_bus_emit_signal(bus, kObjPath, kIface, "frame_ready", "uht",
                                   static_cast<uint32_t>(idx), fd.get(), generation);

        if (r < 0) {
            SPDLOG_ERROR("sd_bus_emit_signal {} ({}) ObjPath: {} Iface: {}",
                         r, strerror(-r), kObjPath, kIface);
            throw std::runtime_error("sd_bus_emit_signal");
        }
    });
}

int IPCClient::on_frame(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* self = static_cast<IPCClient*>(userdata);

    ready_frame frame;
    uint32_t idx = 0;
    int fd = -1;
    int r = sd_bus_message_read(m, "uht", &idx, &fd, &frame.generation);
    if (r <= 0) {
        SPDLOG_ERROR("sd_bus_message_read {} ({})", r, strerror(-r));
        return r;
    }

    frame.idx = static_cast<int>(idx);
    frame.fd = unique_fd::dup(fd);
    {
        std::lock_guard lock(self->sync_mtx);
        if (frame.generation != self->import_generation.load(std::memory_order_acquire)) {
            SPDLOG_DEBUG("Ignoring ready buffer from old pool: generation={} idx={}", frame.generation, idx);
            return 0;
        }
        self->frame_queue.push_back(std::move(frame));
    }
    return 0;
}

bool IPCClient::should_disable()
{
    static const bool disabled = [] {
        const auto identity = mangohud_filter::collect_self_identity();
        const auto local_opts = mangohud_filter::load_yaml_filter_options(
            mangohud_filter::default_yaml_config_path());
        const auto decision = mangohud_filter::evaluate_process_filter(identity, local_opts, true);
        if (decision.disabled) {
            SPDLOG_DEBUG("process '{}' ({}) disabled locally: {}",
                         identity.proc_name, identity.host_exe, decision.reason);
            return true;
        }
        sd_bus* bus = nullptr;
        sd_bus_message* reply = nullptr;
        int excluded = 0;
        uint64_t server_hash = 0;
        int result = sd_bus_open_user(&bus);
        if (result >= 0)
            result = sd_bus_set_method_call_timeout(bus, 100'000);
        if (result >= 0)
            result = sd_bus_call_method(bus, kBusName, kObjPath, kIface,
                                       "preflight", nullptr, &reply,
                                       "s", identity.proc_name.c_str());
        if (result >= 0)
            result = sd_bus_message_read(reply, "bt", &excluded, &server_hash);
        sd_bus_message_unref(reply);
        sd_bus_flush_close_unref(bus);
        if (result <= 0) {
            SPDLOG_ERROR("IPC preflight failed: {} ({}); disabling hud", result,
                         result < 0 ? strerror(-result) : "invalid reply");
            return true;
        }
        if (server_hash != MANGOHUD_IPC_ABI_HASH) {
            incompatible.store(true);
            SPDLOG_ERROR("IPC ABI mismatch: client=0x{:016x}, server=0x{:016x}. Restart game/client and server.",
                         uint64_t(MANGOHUD_IPC_ABI_HASH), server_hash);
            return true;
        }
        if (excluded && !decision.allowlisted) {
            SPDLOG_DEBUG("process '{}' is blacklisted in MangoHud Next", identity.proc_name);
            return true;
        }
        return false;
    }();
    return disabled || is_incompatible();
}
