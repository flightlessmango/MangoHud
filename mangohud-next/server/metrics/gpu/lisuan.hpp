#pragma once

#include <cstdint>
#include <chrono>

#include "gpu.hpp"
#include "hwmon.hpp"

class Lisuan : public GPU, private Hwmon {
public:
    Lisuan(
        const std::string& drm_node, const std::string& pci_dev,
        uint16_t vendor_id, uint16_t device_id
    );

    // System-related functions
    int     get_load()          override;
    float   get_vram_used()     override;
    float   get_memory_total()  override;
    int     get_temperature()   override;
    float   get_power_usage()   override;
    int     get_fan_speed()     override;

    // Process-related functions
    float get_process_vram_used(pid_t pid) override;

protected:
    void pre_poll_overrides() override;

private:
    const std::vector<hwmon_sensor> sensors = {
        { .generic_name = "power,temp"  , .filename = "hw_infos"    , .contains_text = true },
        { .generic_name = "fan_speed"   , .filename = "fan"         , .contains_text = true },
        { .generic_name = "usage"       , .filename = "gpu_usage"   , .contains_text = true },
        { .generic_name = "memory"      , .filename = "mem_usage"   , .contains_text = true }
    };

    std::chrono::time_point<std::chrono::steady_clock> last_hwmon_poll;

    void parse_usage();
    std::map<std::string, uint32_t> engine_usages;

    void parse_fan();
    int fan_speed{};

    void parse_power_usage();
    float power_usage{};

    void parse_temperature();
    int temperature{};

    void parse_memory_usage();
    float vram_used{};
    float vram_total{};

    void parse_process_memory_usages();
    std::map<pid_t, float> process_memory_usages;
};
