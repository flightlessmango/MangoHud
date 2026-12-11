#include "lisuan.hpp"
#include <chrono>
#include <string>

Lisuan::Lisuan(
    const std::string& drm_node, const std::string& pci_dev,
    uint16_t vendor_id, uint16_t device_id
) : GPU(drm_node, pci_dev, vendor_id, device_id, "gpu-lisuan") {
    hwmon.base_dir = "/sys/kernel/debug/dri/" + pci_dev;
    hwmon.setup(sensors);
}

int Lisuan::get_load() {
    return engine_usages["3D"];
}

float Lisuan::get_vram_used() {
    return vram_used;
}

float Lisuan::get_memory_total() {
    return vram_total;
}

int Lisuan::get_temperature() {
    return temperature;
}

float Lisuan::get_power_usage() {
    return power_usage;
}

int Lisuan::get_fan_speed() {
    return fan_speed;
}

float Lisuan::get_process_vram_used(pid_t pid) {
    return process_memory_usages[pid] / 1024.f;
}

void Lisuan::pre_poll_overrides() {
    auto now = std::chrono::steady_clock::now();

    if (now - last_hwmon_poll < 1s) {
        return;
    }

    last_hwmon_poll = now;

    hwmon.poll_sensors();

    parse_usage();
    parse_fan();
    parse_power_usage();
    parse_temperature();
    parse_memory_usage();
    parse_process_memory_usages();
}

void Lisuan::parse_usage() {
    const std::string& text = hwmon.get_sensor_value_text("usage");

    size_t bracket_start = 0;

    while (true) {
        bracket_start = text.find(" [", bracket_start);

        if (bracket_start == std::string::npos) {
            break;
        }

        bracket_start += 2;

        size_t bracket_end = text.find("] - ", bracket_start);
        size_t value_start = bracket_end + 4;
        size_t value_end = text.find("%", value_start);

        std::string engine = text.substr(bracket_start, bracket_end - bracket_start);
        std::string value = text.substr(value_start, value_end - value_start);

        SPDLOG_TRACE("engine = '{}' value = '{}'", engine, value);

        try {
            engine_usages[engine] = std::stoull(value);
        } catch (const std::exception& e) {
            SPDLOG_WARN("Failed to query engine usage: engine='{}' value='{}'", engine, value);
        }
    }
}

void Lisuan::parse_fan() {
    const std::string& text = hwmon.get_sensor_value_text("fan_speed");

    size_t idx = text.find("fan speed: ");

    if (idx == std::string::npos) {
        return;
    }

    try {
        fan_speed = std::stoull(text.substr(idx + 11));
    } catch (const std::exception& e) {
        SPDLOG_WARN("Failed to convert fan speed to number: text='{}'", text);
    }
}

void Lisuan::parse_power_usage() {
    const std::string& text = hwmon.get_sensor_value_text("power,temp");

    size_t idx = text.find("\nPower:");

    if (idx == std::string::npos) {
        return;
    }

    try {
        power_usage = std::stoi(text.substr(idx + 7));
    } catch (const std::exception& e) {
        SPDLOG_WARN("Failed to convert power usage to number: text='{}'", text);
    }
}

void Lisuan::parse_temperature() {
    const std::string& text = hwmon.get_sensor_value_text("power,temp");

    size_t idx = text.find("\nAvg Temp:");

    if (idx == std::string::npos) {
        return;
    }

    try {
        temperature = std::stoi(text.substr(idx + 10));
    } catch (const std::exception& e) {
        SPDLOG_WARN("Failed to convert temperature to number: text='{}'", text);
    }
}

void Lisuan::parse_memory_usage() {
    const std::string& text = hwmon.get_sensor_value_text("memory");

    size_t idx = text.find("Invisual vram memory:");

    if (idx == std::string::npos) {
        return;
    }

    try {
        vram_total = std::stoi(text.substr(idx + 28)) / 1024.f;
    } catch (const std::exception& e) {
        SPDLOG_WARN("Failed to convert total vram to number: text='{}'", text);
    }

    idx = text.find("MB, used", idx);

    if (idx == std::string::npos) {
        return;
    }

    try {
        vram_used = std::stoi(text.substr(idx + 8)) / 1024.f;
    } catch (const std::exception& e) {
        SPDLOG_WARN("Failed to convert vram usage to number: text='{}'", text);
    }
}

void Lisuan::parse_process_memory_usages() {
    const std::string& text = hwmon.get_sensor_value_text("memory");

    size_t idx = 0;

    process_memory_usages.clear();

    while (true) {
        idx = text.find("\nPID ", idx);

        if (idx == std::string::npos) {
            break;
        }

        idx += 5;

        pid_t pid = 0;

        try {
            pid = std::stoull(text.substr(idx));
        } catch (const std::exception& e) {
            SPDLOG_WARN("Failed to convert pid to number: text='{}'", text);
            continue;
        }

        idx = text.find("memory used: vram", idx);

        if (idx == std::string::npos) {
            continue;
        }

        int usage = 0;

        try {
            usage = std::stoull(text.substr(idx + 17));
        } catch (const std::exception& e) {
            SPDLOG_WARN("Failed to convert vram usage to number: pid='{}' text='{}'", pid, text);
            continue;
        }

        if (usage == 0) {
            continue;
        }

        if (process_memory_usages.contains(pid)) {
            process_memory_usages[pid] += usage;
        } else {
            process_memory_usages[pid] = usage;
        }
    }

    for (const auto& e : process_memory_usages) {
        SPDLOG_TRACE("pid = {} usage = {}", e.first, e.second);
    }
}
