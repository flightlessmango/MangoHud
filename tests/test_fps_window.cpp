#include "fps_metrics.h"
#include <atomic>
#include <cassert>
#include <cmath>
#include <limits>
#include <thread>

int main() {
    std::vector<float> frames(1000, 10.f);
    frames[0] = 100.f;
    frames[1] = 50.f;
    frames[2] = 20.f;
    frames.push_back(0);
    frames.push_back(-1);
    frames.push_back(100001);
    frames.push_back(std::numeric_limits<float>::infinity());
    frames.push_back(std::numeric_limits<float>::quiet_NaN());
    fpsMetrics all({"avg","0.01","0.001","min","max","ft_min","ft_max","0.01junk","NaN","1"}, frames);
    const auto stats = all.copy_metrics();
    assert(stats.size() == 7);
    assert(std::abs(stats[0].value - 1000000.0 / 10140.0) < .001);
    assert(stats[1].value == 100 && stats[2].value == 10);
    assert(stats[3].value == 10 && stats[4].value == 100);
    assert(stats[5].value == 10 && stats[6].value == 100 && stats[6].milliseconds);
    fpsMetrics partial({"avg","0.01","0.001","min"}, {10, 20});
    const auto short_stats = partial.copy_metrics();
    assert(std::isfinite(short_stats[0].value));
    assert(std::isnan(short_stats[1].value) && std::isnan(short_stats[2].value));
    assert(short_stats[3].value == 50);

    // Verify rolling capacity cap (max_size = 10000) and outlier rejection
    std::vector<float> large(10050, 16.0f);
    large[0] = 200.0f; // evicted if updated dynamically
    fpsMetrics windowed({"avg", "min", "max", "0.01"}, {});
    for (float ms : large)
        windowed.update(ms);
    windowed.update(0.0f);
    windowed.update(-5.0f);
    windowed.update(100000.1f);
    windowed.update_thread();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    const auto wstats = windowed.copy_metrics();
    assert(wstats.size() == 4);
    if (std::isfinite(wstats[0].value)) {
        assert(std::abs(wstats[0].value - 62.5f) < 0.05f);
        assert(std::abs(wstats[1].value - 62.5f) < 0.05f);
        assert(std::abs(wstats[2].value - 62.5f) < 0.05f);
    }

    // Threaded concurrent update / copy_metrics / reset_metrics stress test
    fpsMetrics live({"avg", "0.01", "min", "max"});
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load()) {
            const auto snap = live.copy_metrics();
            assert(snap.size() == 4);
            std::this_thread::yield();
        }
    });
    for (unsigned i = 0; i < 200; ++i) {
        live.update(10.0f + static_cast<float>(i % 5));
        if (i % 10 == 0)
            live.update_thread();
        if (i % 50 == 49)
            live.reset_metrics();
    }
    stop.store(true);
    reader.join();
    live.reset_metrics();
    assert(std::isnan(live.copy_metrics().front().value));

    // Verify FT_AVG/FRAMETIME_AVG calculation and pause freeze behavior
    fpsMetrics ft_avg({"AVG", "FT_AVG", "FRAMETIME_AVG"}, {10.0f, 30.0f});
    const auto ft_stats = ft_avg.copy_metrics();
    assert(ft_stats.size() == 3);
    assert(std::abs(ft_stats[0].value - 50.0f) < 0.01f);
    assert(std::abs(ft_stats[1].value - 20.0f) < 0.01f && ft_stats[1].milliseconds);
    assert(std::abs(ft_stats[2].value - 20.0f) < 0.01f && ft_stats[2].milliseconds);

    ft_avg.set_paused(true);
    assert(ft_avg.is_paused());
    ft_avg.update(100.0f);
    ft_avg.update_thread();
    const auto ft_paused = ft_avg.copy_metrics();
    assert(std::abs(ft_paused[1].value - 20.0f) < 0.01f);
    ft_avg.set_paused(false);
    assert(!ft_avg.is_paused());

    // Verify get_summary() lifecycle (uninitialized -> valid -> reset)
    fpsMetrics summary_test({"avg", "min", "max", "0.01", "0.001"});
    const auto s0 = summary_test.get_summary();
    assert(s0.count == 0);
    assert(std::isnan(s0.ft_min) && std::isnan(s0.ft_max) && std::isnan(s0.ft_avg));
    assert(std::isnan(s0.fps_min) && std::isnan(s0.fps_max) && std::isnan(s0.fps_avg));

    fpsMetrics summary_populated({"avg", "min", "max", "0.01", "0.001"}, {10.0f, 30.0f});
    const auto s1 = summary_populated.get_summary();
    assert(s1.count == 2);
    assert(std::abs(s1.ft_min - 10.0f) < 0.01f);
    assert(std::abs(s1.ft_max - 30.0f) < 0.01f);
    assert(std::abs(s1.ft_avg - 20.0f) < 0.01f);
    assert(std::abs(s1.fps_min - (1000.0f / 30.0f)) < 0.05f);
    assert(std::abs(s1.fps_max - 100.0f) < 0.05f);
    assert(std::abs(s1.fps_avg - 50.0f) < 0.05f);

    summary_populated.reset_metrics();
    const auto s2 = summary_populated.get_summary();
    assert(s2.count == 0);
    assert(std::isnan(s2.fps_min) && std::isnan(s2.ft_min));

    // Extreme slow valid frames must NOT be suppressed or rounded down to 0
    fpsMetrics slow_frames({"avg", "min", "max", "ft_max"}, {16.0f, 3000.0f, 99999.0f});
    const auto slow_stats = slow_frames.copy_metrics();
    assert(slow_stats.size() == 4);
    assert(std::isfinite(slow_stats[1].value) && slow_stats[1].value > 0.0f);
    assert(std::abs(slow_stats[1].value - (1000.0f / 99999.0f)) < 1e-4f);
    assert(std::abs(slow_stats[3].value - 99999.0f) < 0.01f);

    // Threshold boundaries: 99 frames -> 1% Low NaN; 100 frames -> finite; 999 -> 0.1% Low NaN; 1000 -> finite
    std::vector<float> f99(99, 10.0f);
    f99[0] = 50.0f;
    fpsMetrics low99({"0.01", "0.001"}, f99);
    assert(std::isnan(low99.copy_metrics()[0].value));
    assert(std::isnan(low99.copy_metrics()[1].value));

    std::vector<float> f100(100, 10.0f);
    f100[0] = 50.0f;
    fpsMetrics low100({"0.01", "0.001"}, f100);
    assert(std::abs(low100.copy_metrics()[0].value - 20.0f) < 0.01f);
    assert(std::isnan(low100.copy_metrics()[1].value));

    std::vector<float> f999(999, 10.0f);
    f999[0] = 80.0f;
    fpsMetrics low999({"0.01", "0.001"}, f999);
    assert(std::isfinite(low999.copy_metrics()[0].value));
    assert(std::isnan(low999.copy_metrics()[1].value));

    std::vector<float> f1000(1000, 10.0f);
    f1000[0] = 80.0f;
    fpsMetrics low1000({"0.01", "0.001"}, f1000);
    assert(std::abs(low1000.copy_metrics()[1].value - 12.5f) < 0.01f);
}
