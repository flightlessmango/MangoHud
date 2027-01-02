#pragma once
#include "work_signal.h"
#include <array>
#include <deque>
#include "imgui.h"
#include <atomic>
#include <chrono>
#include <thread>
#include <string>
#include <utility>
#include <vector>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <future>
#include <spdlog/spdlog.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/pattern_formatter.h>
#include "client.h"
#include "protocol.h"

class spdlogSink;
class Layer;

struct Fdinfo {
    uint64_t generation = 0;
    int64_t render_minor = -1;
    uint64_t modifier = 0;
    uint32_t dmabuf_offset = 0;
    uint32_t stride = 0;
    uint32_t fourcc = 0;
    uint64_t plane_size = 0;

    uint32_t w = 0;
    uint32_t h = 0;

    uint64_t opaque_size = 0;
    uint64_t opaque_offset = 0;

    std::vector<unique_fd> dmabuf_buffer;
    std::vector<unique_fd> opaque_buffer;
    std::vector<unique_fd> semaphores;
};

class IPCClient {
public:
    std::atomic<uint64_t> import_generation{0};
    std::atomic<bool> connected{false};
    std::mutex m;
    Fdinfo fdinfo;
    std::atomic<float> fps_limit{0};
    std::atomic<uint32_t> refresh_ns{7'000'000};
    std::atomic<int64_t> render_minor{-1};
    std::atomic<HDR::State> hdr_status{HDR::State::Unknown};
    struct ClientInfo {
        std::string engineName;
        std::string vulkanDriver;
    };

    void set_client_info(ClientInfo info);
    ClientInfo get_client_info() const;

    std::string waylandDisplay;
    bool inject_output() const { return inject_output_.load(std::memory_order_acquire); }
    bool layer_output() const { return layer_output_.load(std::memory_order_acquire); }
    bool gamescopeSession = false;
    bool waylandSurface = false;
    int buffer_size = 0;

    explicit IPCClient(Backend api_ = Backend::NONE);

    void start(int image_count);

    bool init();
    void stop();

    void add_to_queue(uint64_t now) {
        static std::atomic<uint64_t> seq{0};
        add_to_queue(SampleType::Frame, seq.fetch_add(1, std::memory_order_relaxed), now);
    }

    void add_to_queue(SampleType type, uint64_t seq, uint64_t now) {
        if (is_incompatible())
            return;
        auto& queue = type == SampleType::Frame ? frame_samples : other_samples;
        bool notify;
        {
            std::shared_lock lock(queue.mtx);
            const auto idx = queue.count.fetch_add(1, std::memory_order_relaxed);
            if (idx >= static_cast<int>(queue.active->size())) {
                queue.count.fetch_sub(1, std::memory_order_relaxed);
                queue.dropped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            queue.active->at(idx) = {type, seq, now};
            notify = idx == 0 && queue.idle;
        }
        if (notify)
            work_signal.notify();
    }

    std::atomic<bool> x11_focused{false};
    std::atomic<int32_t> anti_lag_status{-1};

    bool set_focused_seats(const std::vector<std::string>& seats) {
        std::lock_guard lock(focused_seats_mtx);
        if (focused_seats == seats)
            return false;

        focused_seats = seats;
        return true;
    }

    static bool should_disable();
    static bool is_incompatible() { return incompatible.load(); }
    bool on_connect();
    void send_resolution(uint32_t width, uint32_t height);
    void send_spdlog(const int level, const char* file, const int line, const std::string& text);
    void send_import_failed(uint64_t generation);
    void send_semaphores(std::vector<int> sema);
    static unique_fd export_dmabuf_sync_file(int dmabuf_fd, bool write = false);
    void frame_ready(int idx, unique_fd fd, uint64_t generation);
    void clear_frames() {
        std::lock_guard lock(sync_mtx);
        frame_queue.clear();
        last_hud_frame = {};
    }

    int next_frame(uint64_t generation) {
        std::lock_guard lock(sync_mtx);
        if (generation != import_generation.load(std::memory_order_acquire))
            return -1;
        while (!frame_queue.empty() && frame_queue.front().generation != generation)
            frame_queue.pop_front();
        if (frame_queue.empty())
            return -1;

        if (sync_fd_signaled(frame_queue.front().fd.get())) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_hud_frame <
                std::chrono::nanoseconds(refresh_ns.load(std::memory_order_relaxed)))
                return -1;
            int idx = frame_queue.front().idx;
            frame_queue.pop_front();
            last_hud_frame = now;
            return idx;
        }

        return -1;
    }

    ~IPCClient() {
        stop();
    }

private:
    mutable std::mutex client_info_mtx;
    ClientInfo client_info;
    std::atomic<bool> layer_output_{true};
    std::atomic<bool> inject_output_{false};
    Backend api = Backend::NONE;

    inline static std::atomic<bool> incompatible{false};
    std::atomic<bool> quit{false};
    std::atomic<bool> started{false};
    std::mutex thread_mtx;
    std::thread thread;
    using SampleBuffer = std::array<Sample, 10'000>;
    struct SampleQueue {
        SampleBuffer* active;
        std::atomic<int> count{0};
        std::atomic<uint64_t> dropped{0};
        std::shared_mutex mtx{};
        bool idle = true;
        std::chrono::steady_clock::time_point next_send{};
    };
    SampleBuffer samples[3];
    SampleQueue frame_samples{&samples[0]};
    SampleQueue other_samples{&samples[1]};
    SampleBuffer* samples_pending = &samples[2];

    struct ClientState {
        bool x11_focused;
        HDR::State hdr_status;
        int32_t anti_lag_status;
        int64_t render_minor;
        std::vector<std::string> focused_seats;

        bool operator==(const ClientState&) const = default;
    };

    std::mutex focused_seats_mtx;
    std::vector<std::string> focused_seats;

    ClientState snapshot_state();
    bool send_client_state(const ClientState& state);

    std::mutex sync_mtx;
    std::chrono::steady_clock::time_point last_hud_frame{};

    std::mutex bus_mtx;
    sd_bus* bus = nullptr;
    sd_bus_slot* dmabuf_slot = nullptr;
    sd_bus_slot* fence_slot = nullptr;
    sd_bus_slot* config_slot = nullptr;
    sd_bus_slot* frame_slot = nullptr;
    sd_bus_slot* incompatible_slot = nullptr;
    sd_bus_slot* disconnected_slot = nullptr;
    int socket_fd = -1;
    std::shared_ptr<spdlog::logger> logger;
    std::deque<ready_frame> frame_queue;
    WorkSignal work_signal;
    std::mutex work_mtx;
    std::queue<std::packaged_task<void()>> work_q;
    bool bus_failed = false;
    uint32_t resolution_width = 0;
    uint32_t resolution_height = 0;
    uint32_t sent_resolution_width = 0;
    uint32_t sent_resolution_height = 0;

    static int on_dmabuf(sd_bus_message* m, void* userdata, sd_bus_error* ret_error);
    static int on_config(sd_bus_message* m, void* userdata, sd_bus_error* ret_error);
    static int on_frame(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int on_incompatible(sd_bus_message* m, void* userdata, sd_bus_error*);
    static int on_bus_disconnected(sd_bus_message* m, void* userdata, sd_bus_error*);
    void bus_thread();
    static int on_server_owner_changed(sd_bus_message* m, void* userdata, sd_bus_error*);
    bool connect_bus();
    void disconnect_bus();
    void run_bus();
    int push_queue(SampleQueue& queue);
    bool send_resolution_signal(uint32_t width, uint32_t height);
    int request_fd_from_server();
    void process_work();
    template <class F>
    void post(F&& fn) {
        {
            std::lock_guard<std::mutex> lock(work_mtx);
            work_q.emplace(std::forward<F>(fn));
        }
        work_signal.notify();
    }
};

class spdlogSink final : public spdlog::sinks::base_sink<std::mutex>  {
public:
    spdlogSink(IPCClient* dbus_) : dbus(dbus_),
               formatter(std::make_unique<spdlog::pattern_formatter>()){};

protected:
    IPCClient* dbus;
    std::unique_ptr<spdlog::formatter> formatter;

    void sink_it_(const spdlog::details::log_msg& msg) override
    {
        std::string text(msg.payload.data(), msg.payload.size());

        const char* file = msg.source.filename ? msg.source.filename : "";
        int line = msg.source.line;
        int level = static_cast<int>(msg.level);

        dbus->send_spdlog(level, file, line, text);
    }

    void flush_() override {}
};
