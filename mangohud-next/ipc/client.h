#pragma once
#include <algorithm>
#include <cmath>
#include "../render/colors.h"
#include <cstdint>
#include <chrono>
#include <mutex>
#include <deque>
#include <string>
#include <memory>
#include <thread>
#include <functional>
#include <queue>
#include <memory>
#include <future>
#include <vector>
#include <utility>
#include "../render/renderer.h"
#include "protocol.h"
#include <poll.h>
#include <sd-bus.h>

constexpr size_t   FT_MAX = 200;
constexpr uint64_t KEEP_NS = 500000000ULL;

enum class SampleType : uint8_t {
    Frame,
    Refresh,
    Hud,
    App,
    Count,
};

enum class OutputMode : uint8_t {
    App,
    Layer,
    Inject,
};

struct Sample {
    SampleType type = SampleType::Frame;
    uint64_t seq;
    uint64_t t_ns;
};

struct SampleStats {
public:
    mutable std::mutex m;
    std::deque<Sample> samples;
    std::vector<float> frametimes = std::vector<float>(FT_MAX, 0.0f);
    uint64_t n_samples = 0;
    uint64_t last_fps_update = 0;
    uint64_t seq_last = 0, t_last = 0;
    uint64_t dropped = 0;
    double previous_fps = 0;
    std::pair<float, float> previous_minmax_frametime{0.0f, 0.0f};
    bool have_prev = false;

    void add_sample(SampleType type, uint64_t seq, uint64_t t_ns) {
        std::lock_guard lock(m);
        if (have_prev) {
            if (seq <= seq_last || t_ns <= t_last)
                return;

            uint64_t dt_ns = t_ns - t_last;
            uint64_t dseq  = seq - seq_last;

            if (dseq > 1)
                dropped += (dseq - 1);

            double ft_ms = (double)dt_ns / (double)dseq / 1e6;
            if (std::isfinite(ft_ms) && ft_ms >= 0.0) {
                frametimes.push_back(static_cast<float>(ft_ms));
                if (frametimes.size() > FT_MAX)
                    frametimes.erase(frametimes.begin());
            }
        } else {
            have_prev = true;
        }

        last_sample_received = std::chrono::steady_clock::now();
        samples.push_back({type, seq, t_ns});
        while (samples.size() > 2 && (t_ns - samples.front().t_ns) > KEEP_NS)
            samples.pop_front();

        t_last = t_ns;
        seq_last = seq;
        n_samples++;
    }

    float avg_fps() {
        std::lock_guard lock(m);
        update_stats();
        return previous_fps;
    }

    float avg_frametime() {
        float fps = avg_fps();
        return fps > 0 ? 1000.f / fps : 0.f;
    }

    uint64_t frame_count() const {
        std::lock_guard lock(m);
        return n_samples ? seq_last + 1 : 0;
    }

    std::pair<float, float> minmax_frametime() {
        std::lock_guard lock(m);
        update_stats();
        return previous_minmax_frametime;
    }

    std::vector<float> frametimes_copy() const {
        std::lock_guard lock(m);
        return frametimes;
    }

private:
    std::chrono::steady_clock::time_point last_sample_received{};

    void update_stats() {
        if (have_prev && std::chrono::steady_clock::now() - last_sample_received >
                         std::chrono::nanoseconds(KEEP_NS)) {
            previous_fps = 0;
            previous_minmax_frametime = {0.0f, 0.0f};
            last_fps_update = 0;
            have_prev = false;
            samples.clear();
            return;
        }
        if (samples.size() < 2) return;

        const auto& b = samples.back();

        if (last_fps_update != 0 &&
            (b.t_ns - last_fps_update) < KEEP_NS) {
            return;
        }

        const auto& a = samples.front();
        uint64_t dseq = b.seq - a.seq;
        uint64_t dt   = b.t_ns - a.t_ns;
        if (dseq == 0 || dt == 0) return;

        const float fps = (float)(1e9 * (double)dseq / (double)dt);
        if (!std::isfinite(fps)) return;
        previous_fps = fps;
        float min = 0.0f, max = 0.0f;
        bool has_minmax = false;
        for (size_t i = 1; i < samples.size(); ++i) {
            const auto& prev = samples[i - 1];
            const auto& current = samples[i];
            if (current.seq <= prev.seq || current.t_ns <= prev.t_ns)
                continue;
            const float ft_ms = (double)(current.t_ns - prev.t_ns) /
                                (double)(current.seq - prev.seq) / 1e6;
            if (!std::isfinite(ft_ms))
                continue;
            if (!has_minmax || ft_ms < min)
                min = ft_ms;
            max = has_minmax ? std::max(max, ft_ms) : ft_ms;
            has_minmax = true;
        }
        if (has_minmax)
            previous_minmax_frametime = {min, max};
        last_fps_update = b.t_ns;
    }
};

class IPCServer;
class MangoHudServer;
class Wayland;

class Client {
public:
    pid_t pid;
    std::mutex m;
    std::vector<SampleStats> samples{static_cast<size_t>(SampleType::Count)};
    std::string name;
    std::string pEngineName;
    std::string vulkanDriver;
    std::string gpuName;
    uint32_t resolutionWidth = 0;
    uint32_t resolutionHeight = 0;
    HDR hdr;
    std::vector<std::string> focused_seats;
    bool x11_focused = false;
    std::string wayland_display;
    OutputMode output_mode = OutputMode::App;
    std::unique_ptr<Renderer> renderer;
    std::shared_ptr<Wayland> wayland;
    IPCServer* ipc;
    MangoHudServer* server;
    sd_bus* bus;
    sd_bus_slot* slot;
    std::atomic<bool> active {true};
    std::atomic<uint64_t> buffer_generation{0};
    std::atomic<uint64_t> hud_seq{0};
    std::atomic<bool> stop {false};

    Client(pid_t pid_, IPCServer* ipc_, MangoHudServer* server_, sd_bus* bus_);

    bool focused() const {
        return x11_focused || !focused_seats.empty();
    }

    SampleStats& stats_for(SampleType type) {
        auto idx = static_cast<size_t>(type);
        if (idx >= samples.size())
            idx = static_cast<size_t>(SampleType::Frame);
        return samples[idx];
    }

    void init(std::shared_ptr<Client>& shared);
    void send_dmabuf(const std::vector<BufferSet>& buffers, uint32_t width, uint32_t height,
                     ExportMethod method, uint64_t generation);
    void send_config();
    static int on_connect(sd_bus_message* m, void* userdata, sd_bus_error* ret_error);
    void set_dead();
    void frame_ready(int idx, unique_fd fd, std::shared_ptr<Renderer::Resources> resources);
    void stop_and_join();

    ~Client();

private:
    std::thread thread;
    sd_bus_slot* handshake_slot = nullptr;
    sd_bus_slot* frame_samples_slot = nullptr;
    sd_bus_slot* resolution_slot = nullptr;
    sd_bus_slot* spdlog_slot = nullptr;
    sd_bus_slot* frame_slot = nullptr;
    sd_bus_slot* import_failed_slot = nullptr;
    sd_bus_slot* hotkey_action_slot = nullptr;
    std::mutex work_mtx;
    std::queue<std::packaged_task<void()>> work_q;
    std::shared_ptr<spdlog::logger> logger;
    std::weak_ptr<Client> self_weak;

    void dbus_thread();
    void send_dmabuf_ipc(const std::vector<BufferSet>& buffers, uint32_t width, uint32_t height,
                         ExportMethod method, uint64_t generation);
    void send_dmabuf_wayland(const std::vector<BufferSet>& buffers, uint32_t width, uint32_t height,
                             ExportMethod method);
    std::shared_ptr<Wayland> ensure_wayland();
    void setup_handshake(std::string member, sd_bus_slot** slot,
                         sd_bus_message_handler_t callback, std::shared_ptr<Client>& shared);

    static int frame_samples(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int resolution(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int spdlog_msg(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int on_frame(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int on_import_failed(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int on_hotkey_action(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int on_bus_disconnected(sd_bus_message *m, void *userdata, sd_bus_error *ret_error);
    void process_work();
    template <class F>
    void post(F&& fn) {
        {
            std::lock_guard<std::mutex> lock(work_mtx);
            work_q.emplace(std::forward<F>(fn));
        }

    }
    void wait_on_fences();
};
