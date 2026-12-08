#pragma once

#include "../../hwmon.hpp"
#include "../cpu.hpp"

class RAPL : public CPUPower, private Hwmon {
private:
    const std::string rapl_path = "/sys/class/powercap/intel-rapl:0";
    const std::vector<hwmon_sensor> sensors = { { "energy", "energy_uj" } };
    struct Counter {
        uint64_t previous = 0;
        uint64_t max_range = 0;
        bool primed = false;
    };
    Counter package_counter;

    // RAPL uncore domain; its scope depends on the hardware.
    HwmonBase uncore;
    Counter uncore_counter;
    bool package_valid = false;
    bool uncore_valid = false;

    void find_uncore();
    float get_power(uint64_t total_usage, Counter& counter, bool& valid_out);

protected:
    void pre_poll_overrides() override;

public:
    RAPL();
    float get_power_usage() override;
    float get_uncore_power_usage() override;
    bool has_power_usage() const override { return package_valid; }
    bool has_uncore_power_usage() const override { return uncore.has_sample("energy") && uncore_valid; }
    virtual ~RAPL() {};
};
