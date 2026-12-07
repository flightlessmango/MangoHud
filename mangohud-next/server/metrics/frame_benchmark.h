#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numeric>
#include <optional>
#include <vector>

class FrameBenchmark {
public:
    struct Result {
        uint64_t count = 0;
        double total_ms = 0, min_ms = 0, max_ms = 0;
        std::optional<double> low_1, low_01;
    };

    // Skip gaps rather than treating an inferred average as an observed frame.
    std::optional<double> observe(uint64_t seq, uint64_t ns) {
        if (previous && seq <= previous->seq && ns <= previous->ns)
            return std::nullopt;
        const auto old = previous;
        previous = Stamp{seq, ns};
        if (!old || old->seq == UINT64_MAX || seq != old->seq + 1 ||
            ns <= old->ns || ns - old->ns > 500'000'000)
            return std::nullopt;
        const double ms = (ns - old->ns) / 1e6;
        if (result.count == 0)
            result.min_ms = result.max_ms = ms;
        result.min_ms = std::min(result.min_ms, ms);
        result.max_ms = std::max(result.max_ms, ms);
        result.total_ms += ms;
        ++result.count;
        if (samples.size() < max_samples)
            samples.push_back(static_cast<float>(ms));
        return ms;
    }

    void baseline(uint64_t seq, uint64_t ns) { previous = Stamp{seq, ns}; }

    void reset() {
        previous.reset();
        result = Result{};
        samples.clear();
        next_lows = {};
    }

    bool already_seen(uint64_t seq, uint64_t ns) const {
        return previous && seq <= previous->seq && ns <= previous->ns;
    }

    const Result& snapshot() {
        using Clock = std::chrono::steady_clock;
        const auto now = Clock::now();
        if (now < next_lows)
            return result;
        next_lows = now + std::chrono::seconds(1);
        result.low_1.reset();
        result.low_01.reset();
        if (result.count != samples.size() || samples.size() < 100)
            return result;
        auto work = samples;
        const size_t n = (work.size() + 99) / 100;
        std::partial_sort(work.begin(), work.begin() + n, work.end(), std::greater<float>{});
        auto low = [&](size_t count) -> std::optional<double> {
            const double sum = std::accumulate(work.begin(), work.begin() + count, 0.0);
            if (!(sum > 0.0) || !std::isfinite(sum))
                return std::nullopt;
            const double fps = count * 1000.0 / sum;
            return std::isfinite(fps) ? std::optional<double>{fps} : std::nullopt;
        };
        result.low_1 = low(n);
        if (work.size() >= 1000)
            result.low_01 = low((work.size() + 999) / 1000);
        return result;
    }

private:
    struct Stamp { uint64_t seq, ns; };
    static constexpr size_t max_samples = 1'000'000;
    std::optional<Stamp> previous;
    Result result;
    std::vector<float> samples;
    std::chrono::steady_clock::time_point next_lows{};
};
