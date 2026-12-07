#include "gpu/gpu_metrics.hpp"
#include "memory.hpp"
#include "../config.h"
#include <cassert>
#include <cmath>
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

    // 3. Config parses include_unverified_sensors, include_unverified_in_stats, aliases, and wrap
    {
        const YAML::Node doc = YAML::Load(R"YAML(
options:
  include_unverified_sensors: true
  include_unverified_in_stats: false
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

    return 0;
}
