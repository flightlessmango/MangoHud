#include "sensor_catalog.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <locale>
#include <string>
#include <thread>
#include <tuple>

namespace {
std::string field(std::string value)
{
    for (auto& ch : value)
        if (ch == '\t' || ch == '\r' || ch == '\n')
            ch = ' ';
    return value;
}
}

int main(int argc, char** argv)
{
    bool details = false;
    bool include_unverified = false;
    unsigned sample_ms = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--details") {
            details = true;
        } else if (arg == "--include-unverified") {
            include_unverified = true;
        } else if (arg.starts_with("--sample-ms=")) {
            const auto val = arg.substr(12);
            unsigned parsed_ms = 0;
            const auto parsed = std::from_chars(val.data(), val.data() + val.size(), parsed_ms);
            if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size())
                sample_ms = std::min(parsed_ms, 5000u);
        }
    }
    using namespace hardware_sensors;
    std::cout.imbue(std::locale::classic());
    std::cout << "mangohud-sensors\t" << (details ? 2 : 1) << '\n' << std::setprecision(9);
    auto sensors = discover();
    if (details) {
        std::stable_sort(sensors.begin(), sensors.end(), [](const auto& left, const auto& right) {
            return std::tuple(sensor_group(left.id), left.kind, left.label) <
                   std::tuple(sensor_group(right.id), right.kind, right.label);
        });
    }
    if (sample_ms > 0) {
        for (const auto& sensor : sensors)
            (void)sensor.read();
        std::this_thread::sleep_for(std::chrono::milliseconds(sample_ms));
    }
    for (const auto& sensor : sensors) {
        const auto sample = sensor.read();
        std::cout << sensor.id << '\t' << field(sensor.label) << '\t' << sensor.unit << '\t'
                  << status_text(sample.status) << '\t';
        if (sample.status == SampleStatus::valid ||
            (include_unverified && sample.status == SampleStatus::unverified))
            std::cout << sample.value;
        std::cout << '\t' << (sample.alarm ? "alarm" : "");
        if (details) {
            std::cout << '\t' << kind_text(sensor.kind) << '\t' << sensor_group(sensor.id)
                      << '\t' << status_code(sample.status) << '\t' << field(sample.raw)
                      << '\t' << field(sensor.source) << '\t' << sample.error
                      << '\t' << sensor.scale;
        }
        std::cout << '\n';
    }
}
