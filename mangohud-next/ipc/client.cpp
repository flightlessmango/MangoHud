#include "client.h"
#include "ipc.h"
#include "server.h"
#include "ipc_abi_hash.h"

#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>
#include <utility>

class IPCServer;

static std::string resolve_wayland_display(pid_t pid, const char* display)
{
    if (!display || display[0] != '/')
        return display ? display : "";

    const auto client_path = "/proc/" + std::to_string(pid) + "/root" + display;
    struct stat client_socket{};
    if (stat(client_path.c_str(), &client_socket) != 0 || !S_ISSOCK(client_socket.st_mode))
        return display;

    auto matches = [&](const std::filesystem::path& path) {
        struct stat socket{};
        return stat(path.c_str(), &socket) == 0 &&
               socket.st_dev == client_socket.st_dev && socket.st_ino == client_socket.st_ino;
    };
    if (matches(display))
        return display;

    if (const auto* runtime = std::getenv("XDG_RUNTIME_DIR")) {
        std::error_code error;
        const std::filesystem::directory_iterator end;
        for (std::filesystem::directory_iterator it(runtime, error); !error && it != end; it.increment(error))
            if (matches(it->path()))
                return it->path().string();
    }
    return client_path;
}

static OutputMode configured_output_mode(MangoHudServer* server)
{
    if (!server || !server->config)
        return OutputMode::Inject;

    const auto& output = server->config->get<std::string>("output");
    if (output == "app")
        return OutputMode::App;
    if (output == "layer")
        return OutputMode::Layer;
    if (output == "inject")
        return OutputMode::Inject;

    SPDLOG_ERROR("invalid output mode '{}', expected 'app', 'layer' or 'inject'", output);
    return OutputMode::Inject;
}

void Client::update_active_gpu(int64_t minor)
{
    if (minor == app_render_minor)
        return;

    int idx = -1;
    if (minor >= 0 && server && server->metrics) {
        const auto gpus = server->available_gpus();
        for (size_t i = 0; i < gpus.size(); ++i) {
            if (gpus[i]->render_minor == minor) {
                idx = static_cast<int>(i);
                break;
            }
        }
    }

    SPDLOG_DEBUG("client {} render minor changed from {} to {} (GPU index {})", pid, app_render_minor, minor, idx);
    app_render_minor = minor;
    active_gpu_index.store(idx, std::memory_order_relaxed);
}

Client::Client(pid_t pid_, IPCServer* ipc_, MangoHudServer* server_, sd_bus* bus_)
    : pid(pid_),
      ipc(ipc_),
      server(server_),
      bus(bus_) {}

void Client::setup_handshake(std::string member, sd_bus_slot** slot,
                             sd_bus_message_handler_t callback, std::shared_ptr<Client>& shared) {
    std::string match =
        "type='signal',"
        "path='" + std::string(kObjPath) + "',"
        "interface='" + std::string(kIface) + "',"
        "member='" + member + "'";

    auto* weak = new std::weak_ptr<Client>(shared);
    int r = sd_bus_add_match(bus, slot, match.c_str(), callback, weak);
    if (r < 0) {
        SPDLOG_ERROR("match {} {} ({}) ObjPath: {} Iface: {}", member, r, strerror(-r), kObjPath, kIface);
        delete weak;
        *slot = nullptr;
        return;
    } else {
        sd_bus_slot_set_destroy_callback(*slot, [](void* p) {
            delete static_cast<std::weak_ptr<Client>*>(p);
        });
    }
}

void Client::init(std::shared_ptr<Client>& shared) {
    if (!shared) {
        set_dead();
        return;
    }

    self_weak = shared;

    setup_handshake("on_connect", &handshake_slot, &Client::on_connect, shared);
    setup_handshake("client_state", &client_state_slot, &Client::client_state, shared);
    setup_handshake("frame_samples", &frame_samples_slot, &Client::frame_samples, shared);
    setup_handshake("resolution", &resolution_slot, &Client::resolution, shared);
    setup_handshake("spdlog", &spdlog_slot, &Client::spdlog_msg, shared);
    setup_handshake("frame_ready", &frame_slot, &Client::on_frame, shared);
    setup_handshake("import_failed", &import_failed_slot,
                    &Client::on_import_failed, shared);

    thread = std::thread([this] { dbus_thread(); });
}

int Client::on_bus_disconnected(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)m;
    (void)ret_error;

    auto *self = static_cast<Client *>(userdata);
    SPDLOG_DEBUG("Client disconnected: {}", self->pid);
    self->set_dead();
    self->stop.store(true);
    return 0;
}

void Client::dbus_thread() {
    pthread_setname_np(pthread_self(), ("c_dbus " + std::to_string(pid)).substr(0, 15).c_str());

    while (!stop.load() && active.load()) {
        int r;
        do {
            r = sd_bus_process(bus, nullptr);
        } while (r > 0 && !stop.load() && active.load());
        if (r < 0) {
            SPDLOG_DEBUG("client bus processing failed: {} ({})", r, strerror(-r));
            break;
        }
        if (stop.load() || !active.load())
            break;
        process_work();
        if (stop.load() || !active.load())
            break;
        r = work_signal.wait(bus, 10000);
        if (r < 0 && r != -EINTR) {
            SPDLOG_DEBUG("client bus wait failed: {} ({})", r, strerror(-r));
            break;
        }
    }
    set_dead();

    SPDLOG_DEBUG("dbus thread exited");
}

int Client::on_connect(sd_bus_message* m, void* userdata, sd_bus_error* ret_error) {
    auto* w = static_cast<std::weak_ptr<Client>*>(userdata);
    auto self = w->lock();
    if (!self)
        return 0;

    uint64_t peer_hash = 0;

    int r = sd_bus_message_read(m, "t", &peer_hash);
    if (r < 0) {
        SPDLOG_ERROR(
            "on_connect: expected IPC ABI hash first, got malformed/old message: {} ({}). Restart game/client and server.",
            r,
            strerror(-r)
        );
        self->set_dead();
        return 0;
    }

    if (peer_hash != MANGOHUD_IPC_ABI_HASH) {
        uint64_t local_hash = MANGOHUD_IPC_ABI_HASH;
        SPDLOG_ERROR(
            "IPC ABI mismatch: peer=0x{:016x}, local=0x{:016x}. Restart game/client and server.",
            peer_hash,
            local_hash
        );

        int sr = sd_bus_emit_signal(
            self->bus,
            kObjPath,
            kIface,
            "incompatible",
            ""
        );
        if (sr < 0)
            SPDLOG_DEBUG("failed to emit incompatible signal {} ({})", sr, strerror(-sr));
        else
            sd_bus_flush(self->bus);

        self->set_dead();
        return 0;
    }

    const char* engine = "";
    const char* vulkan_driver = "";
    const char* wayland_display = "";
    int64_t render_minor = -1;
    int buffer_size = 0;
    int32_t raw_api = 0;
    int gamescope_session = 0;
    int wayland_surface = 0;
    r = sd_bus_message_read(m, "sxiissbb", &engine, &render_minor, &buffer_size, &raw_api,
                            &vulkan_driver, &wayland_display, &gamescope_session, &wayland_surface);
    if (r < 0) {
        SPDLOG_ERROR("on_connect read(sxiissbb) {} ({})", r, strerror(-r));
        self->set_dead();
        return false;
    }
    self->pEngineName = engine;
    self->vulkanDriver = vulkan_driver;
    std::lock_guard lock(self->m);
    self->update_active_gpu(render_minor);
    self->client_wayland_display = resolve_wayland_display(self->pid, wayland_display);
    self->wayland_surface = wayland_surface;
    self->glx = static_cast<Backend>(raw_api) == Backend::GLX;
    if (gamescope_session) {
        self->wayland_display = self->client_wayland_display;
        self->output_modes = {OutputMode::Layer};
    } else {
        const char* server_display = std::getenv("WAYLAND_DISPLAY");
        self->wayland_display = server_display ? server_display : "";
        const auto preferred = configured_output_mode(self->server);
        self->output_modes = {OutputMode::Inject, OutputMode::App, OutputMode::Layer};
        std::erase(self->output_modes, preferred);
        self->output_modes.insert(self->output_modes.begin(), preferred);
    }
    self->next_output = 0;

    if (self->server && self->server->metrics)
        self->server->metrics->add_client_pid(self->pid);
    self->renderer = std::make_unique<Renderer>(self->server, self.get(), buffer_size);
    self->try_next_output();

    return 0;
}

bool Client::try_next_output()
{
    while (next_output < output_modes.size()) {
        const auto mode = output_modes[next_output++];
        auto render_minor = app_render_minor;
        if (mode == OutputMode::App) {
            if (!wayland_surface) {
                SPDLOG_DEBUG("client {} has no native Wayland surface, skipping app output", pid);
                continue;
            }
            const auto minor = Wayland::render_device(client_wayland_display);
            if (minor >= 0)
                render_minor = minor;
        } else if (mode == OutputMode::Layer) {
            const auto target = ensure_wayland();
            if (!target) {
                SPDLOG_DEBUG("client {} has no usable Wayland output, skipping layer output", pid);
                continue;
            }
            render_minor = target->render_minor;
        }

        SPDLOG_DEBUG("client {} trying {} output on renderD{}", pid,
                     mode == OutputMode::Inject ? "inject" : mode == OutputMode::App ? "app" : "layer",
                     render_minor);
        if (renderer->set_output(mode, render_minor, glx && mode == OutputMode::Inject))
            return true;
    }

    SPDLOG_ERROR("client {} has no usable HUD output", pid);
    return false;
}

void Client::import_failed(uint64_t generation)
{
    auto self = self_weak.lock();
    if (!self)
        return;

    post([self, generation] {
        std::lock_guard lock(self->m);
        if (self->renderer && !self->renderer->method_failed(generation))
            self->try_next_output();
    });
}

int Client::resolution(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* w = static_cast<std::weak_ptr<Client>*>(userdata);
    auto self = w->lock();
    if (!self)
        return 0;

    uint32_t width = 0;
    uint32_t height = 0;
    int r = sd_bus_message_read(m, "uu", &width, &height);
    if (r < 0) {
        SPDLOG_ERROR("resolution: read {} ({})", r, strerror(-r));
        return 0;
    }

    {
        std::lock_guard lock(self->m);
        self->resolutionWidth = width;
        self->resolutionHeight = height;
    }

    return sd_bus_reply_method_return(m, "");
}

void Client::send_dmabuf(const std::vector<BufferSet>& buffers, uint32_t width, uint32_t height,
                         ExportMethod method, uint64_t generation, int64_t render_minor)
{
    if (output_mode == OutputMode::Layer) {
        send_dmabuf_wayland(buffers, width, height, method, generation);
        return;
    }

    send_dmabuf_ipc(buffers, width, height, method, generation, render_minor);
}

void Client::send_dmabuf_wayland(const std::vector<BufferSet>& buffers, uint32_t width, uint32_t height,
                                 ExportMethod method, uint64_t generation)
{
    auto target = wayland;
    if (!target || !target->connected()) {
        SPDLOG_DEBUG("wayland output unavailable display={}", wayland_display);
        import_failed(generation);
        return;
    }

    auto self = self_weak.lock();
    if (!self)
        return;

    target->import_dmabuf(std::move(self), buffers, width, height, method);
}

void Client::send_dmabuf_ipc(const std::vector<BufferSet>& buffers, uint32_t width, uint32_t height,
                             ExportMethod method, uint64_t generation, int64_t render_minor)
{
    if (buffers.empty()) {
        SPDLOG_ERROR("renderer: failed to export buffers, no buffers available");
        return;
    }

    std::vector<std::pair<unique_fd, unique_fd>> fds;
    fds.reserve(buffers.size());

    const bool use_opaque = method == OPAQUE_VULKAN;
    for (const auto& buf : buffers) {
        unique_fd dmabuf = unique_fd::dup(buf.dmabuf.gbm.fd);
        // Keep sending this for GL release_fence(), even when the visible image
        // is imported from an opaque Vulkan fd. TODO: add a separate non-image
        // GL fence path.
        unique_fd opaque = use_opaque
            ? unique_fd::dup(buf.opaque.fd)
            : unique_fd::dup(buf.dmabuf.gbm.fd);

        if (!dmabuf || !opaque) {
            SPDLOG_ERROR("renderer: failed to dup buffer fd");
            return;
        }

        fds.emplace_back(std::move(dmabuf), std::move(opaque));
    }

    const auto& last = buffers.back();
    const auto modifier = last.dmabuf.gbm.modifier;
    const auto offset = last.dmabuf.gbm.offset;
    const auto stride = last.dmabuf.gbm.stride;
    const auto fourcc = last.dmabuf.gbm.fourcc;
    const auto plane_size = last.dmabuf.gbm.plane_size;
    const auto opaque_size = last.opaque.size;
    const auto opaque_offset = last.opaque.offset;
    const Resolution resolution{width, height};

    auto self = self_weak.lock();
    if (!self)
        return;

    post([self, generation, render_minor, modifier, offset, stride, fourcc, plane_size,
          opaque_size, opaque_offset, resolution, fds = std::move(fds)]() {
        SPDLOG_DEBUG("sending dmabuf");
        sd_bus_message* msg = nullptr;
        int ret = sd_bus_message_new_signal(self->bus, &msg, kObjPath, kIface, "dmabuf");

        if (ret < 0) {
            SPDLOG_DEBUG("failed to set signal {}", ret);
            return ret;
        }

        ret = sd_bus_message_append(
            msg,
            "txtuuutttuu",
            generation,
            render_minor,
            modifier,
            offset,
            stride,
            fourcc,
            plane_size,
            opaque_size,
            opaque_offset,
            resolution.w,
            resolution.h
        );

        if (ret < 0) {
            SPDLOG_DEBUG("failed to append to message {} ({})", ret, strerror(-ret));
            sd_bus_message_unref(msg);
            return ret;
        }

        ret = sd_bus_message_open_container(msg, 'a', "(hh)");
        if (ret < 0) {
            SPDLOG_DEBUG("sd_bus_message_open_container array {} ({})", ret, strerror(-ret));
            sd_bus_message_unref(msg);
            return ret;
        }

        for (const auto& fd_pair : fds) {
            ret = sd_bus_message_open_container(msg, 'r', "hh");
            if (ret < 0) {
                SPDLOG_DEBUG("sd_bus_message_open_container struct {} ({})", ret, strerror(-ret));
                break;
            }

            ret = sd_bus_message_append(
                msg,
                "hh",
                fd_pair.first.get(),
                fd_pair.second.get()
            );

            if (ret < 0) {
                SPDLOG_DEBUG("sd_bus_message_append fds {} ({})", ret, strerror(-ret));
                int cr = sd_bus_message_close_container(msg);
                if (cr < 0) {
                    SPDLOG_DEBUG("sd_bus_message_close_container struct {} ({})", cr, strerror(-cr));
                }
                break;
            }

            ret = sd_bus_message_close_container(msg);
            if (ret < 0) {
                SPDLOG_DEBUG("sd_bus_message_close_container struct {} ({})", ret, strerror(-ret));
                break;
            }
        }

        ret = sd_bus_message_close_container(msg);
        if (ret < 0) {
            sd_bus_message_unref(msg);
            return ret;
        }

        ret = sd_bus_send(self->bus, msg, nullptr);
        sd_bus_message_unref(msg);
        if (ret < 0) {
            self->set_dead();
            SPDLOG_DEBUG("sd_bus_send {} ({})", ret, strerror(-ret));
            return ret;
        }

        return 0;
    });
}

void Client::send_config() {
    const double fps_limit = server->config->get<double>("fps_limit");
    auto self = self_weak.lock();
    if (!self)
        return;

    const auto mode = output_mode.load(std::memory_order_acquire);
    post([self, fps_limit, mode]() {
        sd_bus_message* msg = nullptr;

        int r = sd_bus_message_new_signal(self->bus, &msg, kObjPath, kIface, "config");

        if (r < 0) {
            SPDLOG_DEBUG("failed to set signal {}", r);
            return r;
        }

        r = sd_bus_message_append(msg, "dbb", fps_limit,
                                  static_cast<int>(mode == OutputMode::Layer),
                                  static_cast<int>(mode == OutputMode::Inject));
        SPDLOG_DEBUG("sent fps_limit: {}", fps_limit);

        if (r < 0) {
            SPDLOG_DEBUG("failed to append to message {}", r);
            sd_bus_message_unref(msg);
            return r;
        }

        r = sd_bus_send(self->bus, msg, nullptr);
        sd_bus_message_unref(msg);
        if (r < 0) {
            self->set_dead();
            SPDLOG_DEBUG("failed to send message {}", r);
            return r;
        }
        sd_bus_flush(self->bus);
        return 0;
    });
}

int Client::client_state(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* w = static_cast<std::weak_ptr<Client>*>(userdata);
    auto self = w->lock();
    if (!self)
        return 0;

    int x11_focused = 0;
    int32_t hdr_status = -1;
    int32_t anti_lag_status = -1;
    int64_t render_minor = -1;
    int r = sd_bus_message_read(m, "biix", &x11_focused, &hdr_status, &anti_lag_status, &render_minor);
    if (r <= 0 || hdr_status < -1 || hdr_status > 1 || anti_lag_status < -1 || anti_lag_status > 1 ||
        render_minor < -1) {
        SPDLOG_ERROR("client_state: invalid client state ({})", r);
        return r < 0 ? r : -EINVAL;
    }
    std::vector<std::string> focused_seats;
    r = sd_bus_message_enter_container(m, 'a', "s");
    if (r <= 0) {
        SPDLOG_ERROR("client_state: enter focused seats {} ({})", r, strerror(-r));
        return r < 0 ? r : -EINVAL;
    }

    for (;;) {
        const char* seat = nullptr;
        r = sd_bus_message_read(m, "s", &seat);
        if (r < 0) {
            SPDLOG_ERROR("client_state: read focused seat {} ({})", r, strerror(-r));
            return r;
        }
        if (r == 0)
            break;
        if (seat)
            focused_seats.emplace_back(seat);
    }

    r = sd_bus_message_exit_container(m);
    if (r < 0) {
        SPDLOG_ERROR("client_state: exit focused seats {} ({})", r, strerror(-r));
        return r;
    }

    std::lock_guard client_lock(self->m);
    self->focused_seats = std::move(focused_seats);
    self->x11_focused = x11_focused;
    self->hdr = HDR{static_cast<HDR::State>(hdr_status)};
    self->anti_lag_status = anti_lag_status;
    self->update_active_gpu(render_minor);
    return 0;
}

int Client::frame_samples(sd_bus_message* m, void* userdata, sd_bus_error* ret_error) {
    auto* w = static_cast<std::weak_ptr<Client>*>(userdata);
    auto self = w->lock();
    if (!self)
        return 0;

    int r = sd_bus_message_enter_container(m, 'a', "(ytt)");
    if (r <= 0) {
        SPDLOG_ERROR("frame_samples: invalid sample array ({})", r);
        return r < 0 ? r : -EINVAL;
    }

    std::lock_guard client_lock(self->m);
    for (;;) {
        uint8_t type_raw = 0;
        uint64_t seq = 0, t_ns = 0;
        r = sd_bus_message_read(m, "(ytt)", &type_raw, &seq, &t_ns);
        if (r < 0) return r;
        if (r == 0) break;
        if (type_raw >= static_cast<uint8_t>(SampleType::Count)) {
            SPDLOG_ERROR("Invalid sample type {}", type_raw);
            return sd_bus_error_setf(ret_error, SD_BUS_ERROR_INVALID_ARGS,
                                     "Invalid sample type %u", type_raw);
        }

        auto type = static_cast<SampleType>(type_raw);
        auto& stats = self->stats_for(type);
        stats.add_sample(type, seq, t_ns);
    }

    return sd_bus_message_exit_container(m);
}

void Client::set_dead() {
    active.store(false);
}

void Client::process_work() {
    auto work = take(work_q, work_mtx);
    while (!work.empty() && active.load() && !stop.load()) {
        auto task = std::move(work.front());
        work.pop();
        task();
    }
}

Client::~Client() {
    sd_bus_slot_unref(handshake_slot);
    sd_bus_slot_unref(client_state_slot);
    sd_bus_slot_unref(frame_samples_slot);
    sd_bus_slot_unref(resolution_slot);
    sd_bus_slot_unref(spdlog_slot);
    sd_bus_slot_unref(frame_slot);
    sd_bus_slot_unref(import_failed_slot);

    if (bus) {
        sd_bus_unref(bus);
        bus = nullptr;
    }


}

void Client::stop_and_join() {
    {
        std::lock_guard lock(m);
        stop.store(true, std::memory_order_release);
    }
    if (thread.joinable()) {
        thread.join();
    }

    std::unique_ptr<Renderer> stopped_renderer;
    {
        std::lock_guard lock(m);
        stopped_renderer = std::move(renderer);
    }
    stopped_renderer.reset();
    wayland.reset();

    std::queue<std::packaged_task<void()>> drain;
    {
        std::lock_guard<std::mutex> lock(work_mtx);
        work_q.swap(drain);
    }
}

int Client::spdlog_msg(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* w = static_cast<std::weak_ptr<Client>*>(userdata);
    auto self = w->lock();
    if (!self)
        return 0;

    int level;
    const char* f = "";
    int line;
    const char* t = "";
    int r = sd_bus_message_read(m, "isis", &level, &f, &line, &t);
    std::string file = f;
    std::string text = t;

    if (r < 0)
        return r;

    if (!self->logger) {
        auto sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
        //TODO this should probably be a unique name in the future
        auto name = std::string("\x1b[38;2;173;100;193m") + "MANGOHUD" + "\x1b[0m" +
                    " " +
                    "\x1b[38;2;46;151;98m" + std::string("CLIENT") + "\x1b[0m";
        self->logger = std::make_shared<spdlog::logger>(name, sink);
        self->logger->set_level(spdlog::get_level());
        self->logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%n] [%^%l%$] [%s:%#] %v");
    }

    spdlog::source_loc loc{file.c_str(), line, ""};
    auto lvl = static_cast<spdlog::level::level_enum>(level);
    self->logger->log(loc, lvl, "{}", text);
    return 0;
}

void Client::frame_ready(int idx, unique_fd fd, std::shared_ptr<Renderer::Resources> resources) {
    if (idx < 0)
        return;

    auto self = self_weak.lock();
    if (!self)
        return;

    if (output_mode == OutputMode::Layer) {
        auto target = wayland;
        if (!target || !target->connected()) {
            SPDLOG_DEBUG("wayland output unavailable display={}", wayland_display);
            import_failed(resources->generation);
            return;
        }

        target->frame_ready(std::move(self), idx, std::move(fd), std::move(resources));
        stats_for(SampleType::Hud).add_sample(SampleType::Hud,
                                            hud_seq.fetch_add(1, std::memory_order_relaxed),
                                            os_time_get_nano());
        return;
    }

    post([self, idx, resources = std::move(resources), fd = std::move(fd)]() {
        int r = sd_bus_emit_signal(self->bus, kObjPath, kIface, "frame_ready", "uht",
                                   static_cast<uint32_t>(idx), fd.get(), resources->generation);
        if (r < 0) {
            SPDLOG_ERROR("sd_bus_emit_signal {} ({})", r, strerror(-r));
            return r;
        }

        self->stats_for(SampleType::Hud).add_sample(SampleType::Hud,
                                                    self->hud_seq.fetch_add(1, std::memory_order_relaxed),
                                                    os_time_get_nano());
        return 0;
    });
}

std::shared_ptr<Wayland> Client::ensure_wayland()
{
    if (wayland && wayland->connected())
        return wayland;

    if (!server || wayland_display.empty())
        return nullptr;

    wayland = server->wayland(wayland_display);
    return wayland;
}

int Client::on_frame(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* w = static_cast<std::weak_ptr<Client>*>(userdata);
    auto self = w->lock();
    if (!self)
        return 0;

    uint32_t idx = 0;
    int fd = -1;
    uint64_t generation = 0;
    int r = sd_bus_message_read(m, "uht", &idx, &fd, &generation);
    if (r <= 0) {
        SPDLOG_ERROR("sd_bus_call_method {} ({})", r, strerror(-r));
        return r;
    }

    if (self->renderer) {
        auto resources = self->renderer->get_resources();
        if (!resources || resources->generation != generation) {
            SPDLOG_DEBUG("Ignoring released buffer from old pool: generation={} idx={}", generation, idx);
            return 0;
        }
        self->renderer->frame_ready(static_cast<int>(idx), unique_fd::dup(fd), std::move(resources));
    }
    return 0;
}

int Client::on_import_failed(sd_bus_message* m, void* userdata, sd_bus_error*) {
    auto* w = static_cast<std::weak_ptr<Client>*>(userdata);
    auto self = w->lock();
    if (!self)
        return 0;

    uint64_t generation = 0;
    const int r = sd_bus_message_read(m, "t", &generation);
    if (r <= 0)
        return r;
    self->import_failed(generation);
    return 0;
}
