#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <cctype>
#include <deque>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

struct metric_t {
    std::string name;
    float value = std::numeric_limits<float>::quiet_NaN();
    std::string display_name;
    bool milliseconds = false;
    double percentile = 0;
};

struct fps_window_summary {
    size_t count = 0;
    float ft_min = std::numeric_limits<float>::quiet_NaN();
    float ft_max = std::numeric_limits<float>::quiet_NaN();
    float ft_avg = std::numeric_limits<float>::quiet_NaN();
    float fps_min = std::numeric_limits<float>::quiet_NaN();
    float fps_max = std::numeric_limits<float>::quiet_NaN();
    float fps_avg = std::numeric_limits<float>::quiet_NaN();
};

class fpsMetrics {
    static constexpr size_t max_size = 10000;
    std::deque<float> frametimes;
    std::mutex mtx;
    std::condition_variable cv;
    bool pending = false;
    bool terminate = false;
    bool paused = false;
    std::vector<metric_t> metrics;
    fps_window_summary last_summary;
    std::thread thread;

    static bool valid_frame(float ms) {
        return std::isfinite(ms) && ms > 0 && ms <= 100000;
    }

    static std::vector<metric_t> parse(const std::vector<std::string>& values) {
        std::vector<metric_t> result;
        for (auto name : values) {
            for (char& ch : name)
                ch = std::toupper(static_cast<unsigned char>(ch));
            metric_t metric{name};
            if (name == "AVG") metric.display_name = "AVG";
            else if (name == "MIN") metric.display_name = "FPS min";
            else if (name == "MAX") metric.display_name = "FPS max";
            else if (name == "FT_MIN" || name == "FT_MAX" || name == "FT_AVG" || name == "FRAMETIME_AVG") {
                if (name == "FRAMETIME_AVG")
                    metric.name = "FT_AVG";
                if (metric.name == "FT_MIN")
                    metric.display_name = "Frametime min";
                else if (metric.name == "FT_MAX")
                    metric.display_name = "Frametime max";
                else
                    metric.display_name = "Frametime avg";
                metric.milliseconds = true;
            } else {
                const auto parsed = std::from_chars(name.data(), name.data() + name.size(), metric.percentile);
                if (parsed.ec != std::errc{} || parsed.ptr != name.data() + name.size() ||
                    !std::isfinite(metric.percentile) || metric.percentile <= 0 || metric.percentile >= 1)
                    continue;
                std::ostringstream label;
                label << std::setprecision(5) << metric.percentile * 100 << "%";
                if (metric.percentile <= .01) label << " Low";
                metric.display_name = label.str();
            }
            result.push_back(std::move(metric));
        }
        return result;
    }

    void calculate() {
        if (frametimes.empty()) {
            last_summary = fps_window_summary{};
            for (auto& metric : metrics)
                metric.value = std::numeric_limits<float>::quiet_NaN();
            return;
        }
        const auto [fastest, slowest] = std::minmax_element(frametimes.begin(), frametimes.end());
        const double total_ms = std::accumulate(frametimes.begin(), frametimes.end(), 0.0);
        const auto average = 1000.0 * frametimes.size() / total_ms;
        const auto average_ft = total_ms / frametimes.size();
        last_summary.count = frametimes.size();
        last_summary.ft_min = *fastest;
        last_summary.ft_max = *slowest;
        last_summary.ft_avg = static_cast<float>(average_ft);
        last_summary.fps_min = 1000.f / *slowest;
        last_summary.fps_max = 1000.f / *fastest;
        last_summary.fps_avg = static_cast<float>(average);
        std::vector<float> sorted;
        if (std::any_of(metrics.begin(), metrics.end(), [&](const auto& metric) {
            return metric.percentile > 0 && static_cast<size_t>(metric.percentile * frametimes.size()) >= 1;
        })) {
            sorted.assign(frametimes.begin(), frametimes.end());
            std::sort(sorted.begin(), sorted.end(), std::greater<float>());
        }
        for (auto& metric : metrics) {
            if (metric.name == "AVG") metric.value = average;
            else if (metric.name == "MIN") metric.value = 1000.f / *slowest;
            else if (metric.name == "MAX") metric.value = 1000.f / *fastest;
            else if (metric.name == "FT_MIN") metric.value = *fastest;
            else if (metric.name == "FT_MAX") metric.value = *slowest;
            else if (metric.name == "FT_AVG") metric.value = average_ft;
            else {
                // Preserve MangoHud's slow-tail order statistic. A percentile
                // with fewer than one frame in its tail is unavailable.
                const size_t rank = static_cast<size_t>(metric.percentile * frametimes.size());
                if (rank != 0 && !sorted.empty())
                    metric.value = 1000.f / sorted[rank - 1];
                else
                    metric.value = std::numeric_limits<float>::quiet_NaN();
            }
        }
    }

    void work() {
        std::unique_lock lock(mtx);
        for (;;) {
            cv.wait(lock, [this] { return pending; });
            if (terminate)
                return;
            calculate();
            pending = false;
        }
    }

public:
    explicit fpsMetrics(std::vector<std::string> values)
        : metrics(parse(values)), thread(&fpsMetrics::work, this) {
#ifdef __linux__
        pthread_setname_np(thread.native_handle(), "mangohud-fpsmet");
#endif
    }

    fpsMetrics(std::vector<std::string> values, const std::vector<float>& frames)
        : metrics(parse(values)) {
        for (const auto ms : frames)
            if (valid_frame(ms))
                frametimes.push_back(ms);
        calculate();
    }

    void update(float ms) {
        if (!valid_frame(ms))
            return;
        std::lock_guard lock(mtx);
        if (paused)
            return;
        if (frametimes.size() >= max_size)
            frametimes.pop_front();
        frametimes.push_back(ms);
    }

    void update_thread() {
        {
            std::lock_guard lock(mtx);
            if (paused)
                return;
            pending = true;
        }
        cv.notify_one();
    }

    void set_paused(bool value) {
        std::lock_guard lock(mtx);
        paused = value;
    }

    bool is_paused() {
        std::lock_guard lock(mtx);
        return paused;
    }

    void reset_metrics() {
        std::lock_guard lock(mtx);
        frametimes.clear();
        pending = false;
        last_summary = fps_window_summary{};
        for (auto& metric : metrics)
            metric.value = std::numeric_limits<float>::quiet_NaN();
    }

    std::vector<metric_t> copy_metrics() {
        std::lock_guard lock(mtx);
        return metrics;
    }

    fps_window_summary get_summary() {
        std::lock_guard lock(mtx);
        return last_summary;
    }

    ~fpsMetrics() {
        {
            std::lock_guard lock(mtx);
            terminate = true;
            pending = true;
        }
        cv.notify_one();
        if (thread.joinable())
            thread.join();
    }
};

extern std::unique_ptr<fpsMetrics> fpsmetrics;
