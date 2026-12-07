#include "frame_benchmark.h"

#include <cassert>
#include <cmath>

int main() {
    FrameBenchmark frames;
    uint64_t ns = 1;
    frames.baseline(0, ns);
    for (uint64_t seq = 1; seq <= 1000; ++seq) {
        ns += seq == 1000 ? 50'000'000 : 10'000'000;
        frames.observe(seq, ns);
    }
    const auto summary = frames.snapshot();
    assert(summary.count == 1000);
    assert(summary.total_ms == 10040 && summary.min_ms == 10 && summary.max_ms == 50);
    assert(summary.low_1 && std::abs(*summary.low_1 - 10000.0 / 140.0) < 0.0001);
    assert(summary.low_01 && *summary.low_01 == 20);

    FrameBenchmark gaps;
    gaps.baseline(0, 0);
    gaps.observe(2, 20'000'000);           // Lost sample.
    gaps.observe(3, 30'000'000);
    gaps.baseline(4, 3'000'000'000);      // Resume after pause.
    gaps.observe(5, 3'010'000'000);
    gaps.observe(5, 3'010'000'000);       // Duplicate.
    gaps.observe(6, 9'000'000'000);      // Discontinuity.
    const auto partial = gaps.snapshot();
    assert(partial.count == 2 && partial.total_ms == 20);
    assert(!partial.low_1 && !partial.low_01);
}
