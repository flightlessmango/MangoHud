#include "gpu/gpu_metrics.hpp"
#include "memory.hpp"
#include "frame_benchmark.h"
#include "sensor_catalog.h"
#include "statistics_csv.h"
#include "../config.h"
#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>
#include <yaml-cpp/yaml.h>

int main() {
    // 1. average_system_metrics must NOT fabricate missing optional sensors as 0,
    //    while preserving genuine 0 RPM fan readings when GPU_FAN_SPEED bit is set.
    {
        SystemMetricsBuffer buf{};
        buf[0].optional_readings = GPU_LOAD | GPU_TEMP | GPU_FAN_SPEED;
        buf[0].load = 40;
        buf[0].temperature = 55;
        buf[0].fan_speed = 0;
        buf[0].fan_rpm = true;

        buf[1].optional_readings = GPU_LOAD | GPU_TEMP | GPU_FAN_SPEED;
        buf[1].load = 60;
        buf[1].temperature = 57;
        buf[1].fan_speed = 0;
        buf[1].fan_rpm = true;

        const auto avg = average_system_metrics(buf, 2);
        assert((avg.optional_readings & GPU_LOAD) != 0);
        assert(avg.load == 50);
        assert((avg.optional_readings & GPU_TEMP) != 0);
        assert(avg.temperature == 56);
        assert((avg.optional_readings & GPU_FAN_SPEED) != 0);
        assert(avg.fan_speed == 0);
        assert(avg.fan_rpm);
        assert((avg.optional_readings & GPU_MEMORY_TEMP) == 0);
        assert((avg.optional_readings & GPU_JUNCTION_TEMP) == 0);
        assert((avg.optional_readings & GPU_POWER) == 0);
    }

    // 2. cpu_info_t defaults must all have has_* = false
    {
        cpu_info_t cpu{};
        assert(!cpu.has_load);
        assert(!cpu.has_frequency);
        assert(!cpu.has_temp);
        assert(!cpu.has_power);
        assert(!cpu.has_uncore_power);
    }

    // 3. Config parses include_unverified_sensors, include_unverified_in_stats, aliases, wrap, hotkeys, and Classic aliases
    {
        const YAML::Node doc = YAML::Load(R"YAML(
options:
  include_unverified_sensors: true
  include_unverified_in_stats: false
  position: bottom-right
  toggle_hud: "Shift_R+F10"
  output_folder: "~/mangohud-test-logs"
  log_duration_s: 30
  aliases:
    CPU_NAME: "i5-6500"
    "AMD Radeon RX 580 Series": "RX 580"
hud_table:
  rows:
    - [ { value: CPU_NAME, wrap: 12 }, { value: [RAM, TEMP] } ]
)YAML");
        Config cfg;
        cfg.update(doc["options"]);
        assert(cfg.get<bool>("include_unverified_sensors") == true);
        assert(cfg.get<bool>("include_unverified_in_stats") == false);
        assert(cfg.configured_hud_position() == HudPosition::BottomRight);
        assert(cfg.get<std::string>("hotkey_toggle_hud") == "Shift_R+F10");
        assert(cfg.get<std::string>("log_directory") == "~/mangohud-test-logs");
        assert(cfg.get<int>("log_duration_s") == 30);
        assert(cfg.cycle_hud_position() == "bottom-left");
        assert(cfg.configured_hud_position() == HudPosition::BottomLeft);
        assert(cfg.cycle_hud_position() == "top-left");
        assert(cfg.configured_hud_position() == HudPosition::TopLeft);
        assert(cfg.bump_reset_token("sensor_stats_reset_token") == 1);
        assert(cfg.bump_reset_token("benchmark_reset_token") == 1);
        const auto aliases = cfg.get_aliases();
        assert(aliases.at("CPU_NAME") == "i5-6500");
        assert(aliases.at("AMD Radeon RX 580 Series") == "RX 580");
        assert(cfg.parse_table_yaml(*cfg.hud, doc));
        const auto& cell0 = std::get<ValueCell>(*cfg.hud->default_window().table.rows[0][0]);
        assert(cell0.style.wrap == 12);
    }

    // 4. get_ram_snapshot provides valid total/used/swap_used and finite optional temp if present
    {
        const auto ram = get_ram_snapshot();
        assert(ram.has_total && ram.total > 0.f);
        assert(ram.has_used);
        if (ram.temp_c)
            assert(std::isfinite(*ram.temp_c));
    }

    // 5. FrameBenchmark reset + baseline avoids pause-resume spikes and NaN/Inf
    {
        FrameBenchmark bench;
        assert(!bench.observe(1, 1'000'000'000ULL).has_value());
        const auto ft1 = bench.observe(2, 1'016'000'000ULL);
        assert(ft1.has_value() && std::abs(*ft1 - 16.0) < 0.01);
        // Pause simulation: jump 2 seconds forward and baseline instead of observe
        bench.baseline(120, 3'000'000'000ULL);
        const auto ft2 = bench.observe(121, 3'016'000'000ULL);
        assert(ft2.has_value() && std::abs(*ft2 - 16.0) < 0.01);
        const auto& snap = bench.snapshot();
        assert(snap.count == 2);
        assert(std::abs(snap.total_ms - 32.0) < 0.01);
        assert(std::isfinite(snap.min_ms) && std::isfinite(snap.max_ms));
        bench.reset();
        const auto& cleared = bench.snapshot();
        assert(cleared.count == 0);
        assert(cleared.total_ms == 0.0);
        assert(!cleared.low_1.has_value());
        assert(!cleared.low_01.has_value());
    }

    // 6. StatisticsCsv auto-creates nested directories, generates UTC timestamps and summary paths
    {
        namespace fs = std::filesystem;
        const fs::path tmp_dir = fs::temp_directory_path() /
            ("mangohud_next_csv_test_" + std::to_string(static_cast<long long>(::getpid())));
        std::error_code ec;
        fs::remove_all(tmp_dir, ec);

        StatisticsCsv csv;
        assert(csv.open((tmp_dir / "nested/logs").string(),
                        "frames-" + StatisticsCsv::sanitize_prefix_part("vkcube test"),
                        "timestamp_utc,monotonic_ns,elapsed_ms,sequence,frametime_ms,fps\n"));
        assert(csv.is_open());
        assert(fs::exists(csv.path()));
        assert(csv.summary_path().ends_with("_summary.csv"));
        const auto utc = StatisticsCsv::utc_iso_timestamp();
        assert(utc.size() == 24 && utc.back() == 'Z');
        const std::string created_path = csv.path();
        csv.close();
        assert(fs::exists(created_path));

        const std::string default_dir = StatisticsCsv::resolve_log_directory("");
        assert(!default_dir.empty());
        assert(default_dir.ends_with("/MangoHud/logs"));

        fs::remove_all(tmp_dir, ec);
    }

    // 7. Hardware sensor catalog pause freezes active duration and reset clears counters
    {
        hardware_sensors::reset_stats();
        hardware_sensors::set_paused(false);
        hardware_sensors::update({"ram/MemTotal"}, false, 0, false, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        hardware_sensors::update({"ram/MemTotal"}, false, 0, false, false);
        const auto s1 = hardware_sensors::stats_state();
        assert(!s1.paused);
        assert(s1.active_duration_s > 0.0);

        hardware_sensors::set_paused(true);
        const auto paused_s = hardware_sensors::stats_state();
        assert(paused_s.paused);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        const auto paused_s2 = hardware_sensors::stats_state();
        assert(std::abs(paused_s2.active_duration_s - paused_s.active_duration_s) < 0.01);

        hardware_sensors::set_paused(false);
        hardware_sensors::reset_stats();
        const auto after_reset = hardware_sensors::stats_state();
        assert(after_reset.total_samples == 0);
        hardware_sensors::update({}, false, 0, false, false);
    }

    return 0;
}
