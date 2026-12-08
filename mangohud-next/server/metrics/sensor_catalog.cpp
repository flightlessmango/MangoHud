#include "sensor_catalog.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <locale>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <system_error>
#include <tuple>

#ifdef __linux__
#include <dlfcn.h>
#include "gpu/nvidia/nvml.h"
#endif

namespace hardware_sensors {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

std::vector<fs::path> entries(const fs::path& path)
{
    std::vector<fs::path> result;
    std::error_code error;
    for (fs::directory_iterator it(path, error), end; !error && it != end; it.increment(error))
        result.push_back(it->path());
    std::sort(result.begin(), result.end());
    return result;
}

std::string text(const fs::path& path)
{
    std::ifstream input(path);
    std::string value;
    std::getline(input, value);
    return value;
}

Sample number(const fs::path& path, double scale = 1)
{
    errno = 0;
    const auto close = [](FILE* file) { std::fclose(file); };
    auto input = std::unique_ptr<FILE, decltype(close)>(std::fopen(path.c_str(), "r"), close);
    auto failure = [](int code) {
        auto status = SampleStatus::read_error;
        if (code == EACCES || code == EPERM)
            status = SampleStatus::denied;
        else if (code == ENOENT || code == ENODEV)
            status = SampleStatus::missing;
        else if (code == ENODATA || code == EOPNOTSUPP)
            status = SampleStatus::unsupported;
        else if (code == 0)
            status = SampleStatus::invalid;
        return Sample{status, 0, false, code};
    };
    if (!input)
        return failure(errno);
    char buffer[96];
    errno = 0;
    if (!std::fgets(buffer, sizeof(buffer), input.get()))
        return failure(errno);
    std::string_view raw(buffer);
    auto digits = raw;
    const auto first = digits.find_first_not_of(" \t\r\n");
    const auto last = digits.find_last_not_of(" \t\r\n");
    if (first == std::string_view::npos || (raw.size() == sizeof(buffer) - 1 && raw.back() != '\n'))
        return {SampleStatus::invalid, 0, false, 0, std::string(raw)};
    digits = digits.substr(first, last - first + 1);
    long long value = 0;
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() || !std::isfinite(value * scale))
        return {SampleStatus::invalid, 0, false, 0, std::string(raw)};
    return {SampleStatus::valid, value * scale, false, 0, std::string(digits)};
}

std::string encode(std::string_view value)
{
    std::string result;
    constexpr char hex[] = "0123456789ABCDEF";
    for (unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.') {
            result += ch;
        } else {
            result += '%';
            result += hex[ch >> 4];
            result += hex[ch & 15];
        }
    }
    return result;
}

std::string identity(const fs::path& path, const fs::path& sys)
{
    std::error_code error;
    auto canonical = fs::canonical(path, error);
    if (error)
        return encode(path.filename().string());
    if (canonical.filename().string().starts_with("hwmon")) {
        canonical = canonical.parent_path();
        if (canonical.filename() == "hwmon")
            canonical = canonical.parent_path();
    }
    if (canonical.parent_path().filename() == "nvme")
        canonical = canonical.parent_path().parent_path();
    return encode(canonical.lexically_relative(sys).generic_string());
}

void add_number(std::vector<Sensor>& sensors, std::string id, std::string label,
                std::string unit, fs::path path, double scale = 1)
{
    sensors.push_back({std::move(id), std::move(label), std::move(unit),
                       [path, scale] { return number(path, scale); },
                       SensorKind::measurement, path.string(), scale});
}

struct Attribute {
    std::string_view prefix;
    const char* unit;
    double scale;
};

constexpr Attribute hwmon_attributes[] = {
    {"temp", "°C", .001}, {"in", "V", .001}, {"curr", "A", .001},
    {"power", "W", .000001}, {"energy", "J", .000001}, {"fan", "RPM", 1},
    {"pwm", "", 1}, {"freq", "MHz", .000001}, {"humidity", "%", .001},
    {"intrusion", "", 1},
};

void add_hwmon(std::vector<Sensor>& sensors, const fs::path& sys)
{
    for (const auto& link : entries(sys / "class/hwmon")) {
        std::error_code error;
        const auto device = fs::canonical(link, error);
        if (error)
            continue;
        const auto driver = text(device / "name");
        if (driver.empty())
            continue;
        const auto base = "hwmon/" + encode(driver) + "/" + identity(device, sys) + "/";
        const auto attributes = entries(device);
        for (const auto& path : attributes) {
            const auto name = path.filename().string();
            const auto separator = name.find('_');
            const auto prefix_end = name.find_first_of("0123456789");
            if (separator == std::string::npos) {
                if (name.starts_with("pwm") && name.size() > 3 &&
                    name.find_first_not_of("0123456789", 3) == std::string::npos) {
                    const auto idx = name.substr(3);
                    const auto amdgpu_enable = device / ("fan" + idx + "_enable");
                    const auto pwm_max_path = device / (name + "_max");
                    auto read_pwm = [path, driver, amdgpu_enable]() {
                        if (driver == "amdgpu") {
                            const auto enable = number(amdgpu_enable);
                            if (enable.status == SampleStatus::valid && enable.value == 0)
                                return Sample{SampleStatus::unsupported};
                        }
                        return number(path, 1);
                    };
                    sensors.push_back({base + name, driver + " " + name, "",
                        read_pwm, SensorKind::control, path.string()});
                    sensors.push_back({base + name + "_percent", driver + " " + name + " duty", "%",
                        [read_pwm, pwm_max_path]() {
                            auto sample = read_pwm();
                            if (sample.status != SampleStatus::valid)
                                return sample;
                            double denom = 255.0;
                            const auto max_sample = number(pwm_max_path, 1);
                            if (max_sample.status == SampleStatus::valid && max_sample.value > 0)
                                denom = max_sample.value;
                            sample.value = std::clamp(100.0 * sample.value / denom, 0.0, 100.0);
                            return sample;
                        }, SensorKind::measurement, path.string()});
                }
                continue;
            }
            if (prefix_end >= separator ||
                name.find_first_not_of("0123456789", prefix_end) != separator)
                continue;
            const auto channel = name.substr(0, separator);
            const auto suffix = name.substr(separator + 1);
            const auto prefix = std::string_view(name).substr(0, prefix_end);
            const auto attr = std::find_if(std::begin(hwmon_attributes), std::end(hwmon_attributes),
                [prefix](const Attribute& candidate) { return candidate.prefix == prefix; });
            if (attr == std::end(hwmon_attributes))
                continue;
            const bool pwm_temp_point = prefix == "pwm" &&
                suffix.starts_with("auto_point") && suffix.ends_with("_temp");
            const bool pwm_pwm_point = prefix == "pwm" &&
                suffix.starts_with("auto_point") && suffix.ends_with("_pwm");
            const bool measurement = suffix == "input" || suffix == "average";
            const bool historical = suffix == "lowest" || suffix == "highest" ||
                (prefix == "power" && (suffix == "input_highest" || suffix == "input_lowest" ||
                                       suffix == "average_highest" || suffix == "average_lowest"));
            const bool limit = suffix == "min" || suffix == "max" || suffix == "crit" ||
                suffix == "lcrit" || suffix == "emergency" || suffix == "lemergency" ||
                suffix == "rated_min" || suffix == "rated_max" ||
                pwm_temp_point || pwm_pwm_point ||
                (prefix == "power" && (suffix == "cap" || suffix == "cap_hyst" ||
                                       suffix == "cap_max" || suffix == "cap_min" ||
                                       suffix == "average_min" || suffix == "average_max")) ||
                (prefix == "temp" && (suffix == "min_hyst" || suffix == "max_hyst" ||
                                      suffix == "crit_hyst" || suffix == "lcrit_hyst" ||
                                      suffix == "emergency_hyst" || suffix == "offset")) ||
                (prefix == "fan" && suffix == "target");
            const bool indicator = suffix == "alarm" || suffix.ends_with("_alarm") || suffix == "fault";
            const bool control = suffix == "enable" || suffix == "offset" || suffix == "target" ||
                suffix == "type" || suffix == "average_interval" ||
                (prefix == "pwm" && (suffix == "mode" || suffix == "auto_channels_temp" || suffix == "freq"));
            const auto kind = indicator ? SensorKind::indicator : control ? SensorKind::control :
                measurement ? SensorKind::measurement : suffix.starts_with("crit") ||
                suffix.starts_with("lcrit") || suffix.find("emergency") != std::string::npos
                ? SensorKind::critical : (limit || historical) ? SensorKind::limit : SensorKind::unknown;
            // Keep recognized control/indicator types read-only. Unknown device
            // attributes are represented by their path without interpreting a unit.
            if (suffix == "label" || suffix == "reset_history" || suffix.ends_with("beep"))
                continue;
            const bool typed = kind == SensorKind::measurement || kind == SensorKind::limit ||
                kind == SensorKind::critical || suffix == "offset" || suffix == "target";
            const char* unit_str = pwm_temp_point ? "°C" :
                (prefix == "pwm" && suffix == "freq") ? "Hz" :
                typed ? attr->unit : "";
            const double attr_scale = pwm_temp_point ? .001 :
                (prefix == "pwm" && suffix == "freq") ? 1.0 :
                typed ? attr->scale : 1.0;
            auto label = text(device / (channel + "_label"));
            const bool board_input_unverified =
                (driver == "it8628" || driver.starts_with("it87")) &&
                measurement && (prefix == "in" || prefix == "temp") && label.empty();
            if (label.empty())
                label = channel;
            if (suffix != "input")
                label += " " + suffix;
            std::vector<fs::path> alarms;
            if (measurement && prefix != "intrusion") {
                constexpr std::string_view alarm_suffixes[] = {
                    "_alarm", "_min_alarm", "_max_alarm", "_lcrit_alarm", "_crit_alarm", "_emergency_alarm",
                };
                for (const auto suffix : alarm_suffixes) {
                    const auto alarm = device / (channel + std::string(suffix));
                    if (std::binary_search(attributes.begin(), attributes.end(), alarm))
                        alarms.push_back(alarm);
                }
            }
            sensors.push_back({base + name, driver + " " + label, unit_str,
                [path, fault = device / (channel + "_fault"), alarms, measurement, kind, board_input_unverified,
                 driver, suffix, prefix = std::string(prefix), scale = attr_scale] {
                    auto sample = number(path, scale);
                    if (sample.status == SampleStatus::read_error && sample.error == EINVAL &&
                        driver == "amdgpu" && prefix == "fan" &&
                        (suffix == "input" || suffix == "target")) {
                        const auto enable = number(path.parent_path() / (path.filename().string().substr(0, path.filename().string().find('_')) + "_enable"));
                        if (enable.status == SampleStatus::valid && enable.value == 0)
                            sample.status = SampleStatus::unsupported;
                    }
                    if (sample.status != SampleStatus::valid)
                        return sample;
                    if (measurement && number(fault).value == 1)
                        sample.status = SampleStatus::fault;
                    else if (driver == "nvme" && prefix == "temp" &&
                             (suffix == "min" || suffix == "max") &&
                             (sample.raw == "-273150" || sample.raw == "65261850"))
                        sample.status = SampleStatus::sentinel;
                    else if (kind == SensorKind::unknown || board_input_unverified ||
                             (measurement && prefix == "fan" && sample.value < 0) ||
                             (measurement && prefix == "humidity" && (sample.value < 0 || sample.value > 100)) ||
                             (driver == "amdgpu" && prefix == "temp" && suffix == "crit_hyst" && sample.raw == "-273150"))
                        sample.status = SampleStatus::unverified;
                    for (const auto& alarm : alarms)
                        sample.alarm |= number(alarm).value == 1;
                    return sample;
                }, kind, path.string(), attr_scale});
        }
    }
}

using MemoryValues = std::map<std::string, double>;
MemoryValues memory_values(const fs::path& path)
{
    std::ifstream input(path);
    MemoryValues values;
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream row(line);
        row.imbue(std::locale::classic());
        std::string name;
        double value;
        if (row >> name >> value)
            values.emplace(std::move(name), value);
    }
    return values;
}

void add_memory(std::vector<Sensor>& sensors, const fs::path& sys, const fs::path& proc)
{
    struct MemoryReader {
        std::mutex mtx;
        Clock::time_point last{};
        MemoryValues values;
    };
    auto cache = std::make_shared<MemoryReader>();
    for (const auto& [id, label, first, subtract] : {
        std::tuple{"ram/total", "RAM total", "MemTotal:", ""},
        std::tuple{"ram/available", "RAM available", "MemAvailable:", ""},
        std::tuple{"ram/used", "RAM used", "MemTotal:", "MemAvailable:"},
        std::tuple{"swap/total", "Swap total", "SwapTotal:", ""},
        std::tuple{"swap/free", "Swap free", "SwapFree:", ""},
        std::tuple{"swap/used", "Swap used", "SwapTotal:", "SwapFree:"},
    }) {
        sensors.push_back({id, label, "GiB", [cache, path = proc / "meminfo", first, subtract] {
            std::lock_guard<std::mutex> lock(cache->mtx);
            auto now = Clock::now();
            if (now - cache->last >= std::chrono::milliseconds(100)) {
                cache->values = memory_values(path);
                cache->last = now;
            }
            const auto primary = cache->values.find(first);
            const auto secondary = cache->values.find(subtract);
            if (primary == cache->values.end() || (*subtract && secondary == cache->values.end()))
                return Sample{SampleStatus::missing};
            return Sample{SampleStatus::valid,
                (primary->second - (*subtract ? secondary->second : 0)) / 1048576};
        }});
    }
    for (const auto& device : entries(sys / "block")) {
        const auto name = device.filename().string();
        if (!name.starts_with("zram"))
            continue;
        constexpr const char* labels[] = {"original data", "compressed data", "memory used"};
        for (unsigned index = 0; index < std::size(labels); ++index) {
            sensors.push_back({"zram/" + name + "/" + std::to_string(index), name + " " + labels[index],
                "GiB", [path = device / "mm_stat", index] {
                    std::ifstream input(path);
                    unsigned long long bytes = 0;
                    for (unsigned field = 0; field <= index; ++field) {
                        if (!(input >> bytes))
                            return Sample{input.is_open() ? SampleStatus::invalid : SampleStatus::missing};
                    }
                    return Sample{SampleStatus::valid, bytes / 1073741824.0};
                }});
        }
        sensors.push_back({"zram/" + name + "/swap-used", name + " swap used", "GiB",
            [path = proc / "swaps", name] {
                std::ifstream input(path);
                if (!input)
                    return Sample{SampleStatus::missing};
                std::string line;
                std::getline(input, line);
                while (std::getline(input, line)) {
                    std::istringstream row(line);
                    std::string device, type;
                    unsigned long long size, used;
                    if (row >> device >> type >> size >> used && fs::path(device).filename() == name)
                        return Sample{SampleStatus::valid, used / 1048576.0};
                }
                return Sample{SampleStatus::unsupported};
            }});
    }
}

void add_rapl(std::vector<Sensor>& sensors, const fs::path& sys)
{
    for (const auto& device : entries(sys / "class/powercap")) {
        const auto name = text(device / "name");
        if (name.empty())
            continue;
        const auto base = "powercap/" + identity(device, sys) + "/";
        const auto energy = device / "energy_uj";
        const auto power = device / "power_uw";
        if (fs::exists(energy))
            add_number(sensors, base + "energy", name + " energy", "J", energy, .000001);
        if (fs::exists(power)) {
            add_number(sensors, base + "power", name + " power", "W", power, .000001);
        } else if (fs::exists(energy)) {
            sensors.push_back({base + "power", name + " power", "W",
                [energy, range = number(device / "max_energy_range_uj"),
                 previous = Sample{SampleStatus::missing}, last = Clock::time_point{}]() mutable {
                    const auto current = number(energy);
                    const auto now = Clock::now();
                    const auto old = previous;
                    const auto seconds = std::chrono::duration<double>(now - last).count();
                    previous = current;
                    last = now;
                    if (current.status != SampleStatus::valid)
                        return current;
                    if (old.status != SampleStatus::valid || seconds <= 0 || seconds > 30)
                        return Sample{SampleStatus::warming_up};
                    double delta = current.value - old.value;
                    if (delta < 0 && range.status == SampleStatus::valid &&
                        old.value > range.value * .75 && current.value < range.value * .25)
                        delta += range.value;
                    if (delta < 0)
                        return Sample{SampleStatus::warming_up};
                    return Sample{SampleStatus::valid, delta / 1000000 / seconds};
                }, SensorKind::measurement, energy.string(), .000001});
        }
    }
}

struct ProcCpuTimes {
    unsigned long long active = 0;
    unsigned long long total = 0;
};

using ProcCpuMap = std::map<std::string, ProcCpuTimes>;

ProcCpuMap read_proc_stat(const fs::path& path)
{
    ProcCpuMap result;
    std::ifstream input(path);
    std::string line;
    while (std::getline(input, line)) {
        if (!line.starts_with("cpu"))
            continue;
        std::istringstream row(line);
        row.imbue(std::locale::classic());
        std::string key;
        unsigned long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0,
                           irq = 0, softirq = 0, steal = 0;
        if (!(row >> key >> user >> nice >> sys >> idle))
            continue;
        row >> iowait >> irq >> softirq >> steal;
        const auto active = user + nice + sys + irq + softirq + steal;
        const auto total = active + idle + iowait;
        result.emplace(std::move(key), ProcCpuTimes{active, total});
    }
    return result;
}

void add_system(std::vector<Sensor>& sensors, const fs::path& sys, const fs::path& proc)
{
    for (const auto& zone : entries(sys / "class/thermal")) {
        const auto name = text(zone / "type");
        if (!zone.filename().string().starts_with("thermal_zone") || name.empty())
            continue;
        add_number(sensors, "thermal/" + encode(name) + "/" + identity(zone, sys),
                   name + " " + zone.filename().string(), "°C", zone / "temp", .001);
    }
    std::vector<fs::path> cpu_freq_paths;
    for (const auto& cpu : entries(sys / "devices/system/cpu")) {
        const auto name = cpu.filename().string();
        if (name.size() <= 3 || !name.starts_with("cpu") ||
            name.find_first_not_of("0123456789", 3) != std::string::npos)
            continue;
        auto frequency = cpu / "cpufreq/scaling_cur_freq";
        if (!fs::exists(frequency))
            frequency = cpu / "cpufreq/cpuinfo_cur_freq";
        if (fs::exists(frequency)) {
            cpu_freq_paths.push_back(frequency);
            add_number(sensors, "cpu/" + name + "/frequency", name + " frequency", "MHz", frequency, .001);
        }
    }
    if (!cpu_freq_paths.empty()) {
        sensors.push_back({"cpu/avg/frequency", "CPU avg frequency", "MHz",
            [cpu_freq_paths]() {
                double sum = 0;
                unsigned count = 0;
                Sample last_failure{SampleStatus::missing};
                for (const auto& path : cpu_freq_paths) {
                    const auto s = number(path, .001);
                    if (s.status == SampleStatus::valid) {
                        sum += s.value;
                        ++count;
                    } else {
                        last_failure = s;
                    }
                }
                if (count == 0)
                    return last_failure;
                return Sample{SampleStatus::valid, sum / count};
            }, SensorKind::measurement, (sys / "devices/system/cpu").string()});
    }
    const auto stat_path = proc / "stat";
    const auto initial_stat = read_proc_stat(stat_path);
    if (!initial_stat.empty()) {
        struct StatCache {
            std::mutex mtx;
            Clock::time_point last{};
            ProcCpuMap data;
        };
        auto stat_cache = std::make_shared<StatCache>();
        stat_cache->data = initial_stat;
        for (const auto& [key, _] : initial_stat) {
            const bool is_total = key == "cpu";
            const std::string id = is_total ? "cpu/total/load" : "cpu/" + key + "/load";
            const std::string label = is_total ? "CPU total load" : key + " load";
            sensors.push_back({id, label, "%",
                [stat_cache, stat_path, key, has_prev = false,
                 prev_active = 0ULL, prev_total = 0ULL]() mutable {
                    ProcCpuMap snapshot;
                    {
                        std::lock_guard lock(stat_cache->mtx);
                        const auto now = Clock::now();
                        if (now - stat_cache->last >= std::chrono::milliseconds(1)) {
                            stat_cache->data = read_proc_stat(stat_path);
                            stat_cache->last = now;
                        }
                        snapshot = stat_cache->data;
                    }
                    const auto it = snapshot.find(key);
                    if (it == snapshot.end())
                        return Sample{SampleStatus::missing};
                    if (!has_prev) {
                        prev_active = it->second.active;
                        prev_total = it->second.total;
                        has_prev = true;
                        return Sample{SampleStatus::warming_up};
                    }
                    if (it->second.total < prev_total || it->second.active < prev_active) {
                        prev_active = it->second.active;
                        prev_total = it->second.total;
                        return Sample{SampleStatus::warming_up};
                    }
                    const auto d_total = it->second.total - prev_total;
                    const auto d_active = it->second.active - prev_active;
                    if (d_total == 0)
                        return Sample{SampleStatus::warming_up};
                    prev_active = it->second.active;
                    prev_total = it->second.total;
                    const double load = std::clamp(100.0 * static_cast<double>(d_active) / static_cast<double>(d_total), 0.0, 100.0);
                    return Sample{SampleStatus::valid, load};
                }, SensorKind::measurement, stat_path.string()});
        }
    }
    for (const auto& iface_dir : entries(sys / "class/net")) {
        const auto iface = iface_dir.filename().string();
        if (iface.empty() || iface == "lo")
            continue;
        const auto base = "net/" + encode(iface) + "/";
        const auto operstate_path = iface_dir / "operstate";
        if (fs::exists(operstate_path)) {
            sensors.push_back({base + "operstate", iface + " link", "",
                [operstate_path]() {
                    std::ifstream input(operstate_path);
                    if (!input)
                        return Sample{SampleStatus::missing};
                    std::string state;
                    std::getline(input, state);
                    return Sample{SampleStatus::valid, state == "up" ? 1.0 : 0.0, state != "up", 0, state};
                }, SensorKind::indicator, operstate_path.string()});
        }
        const auto rx_path = iface_dir / "statistics/rx_bytes";
        const auto tx_path = iface_dir / "statistics/tx_bytes";
        if (fs::exists(rx_path)) {
            add_number(sensors, base + "rx_total", iface + " RX total", "MiB", rx_path, 1.0 / 1048576.0);
            sensors.push_back({base + "rx_rate", iface + " RX rate", "KB/s",
                [rx_path, previous = Sample{SampleStatus::missing}, last = Clock::time_point{}]() mutable {
                    const auto current = number(rx_path);
                    const auto now = Clock::now();
                    const auto old = previous;
                    const auto seconds = std::chrono::duration<double>(now - last).count();
                    previous = current;
                    last = now;
                    if (current.status != SampleStatus::valid)
                        return current;
                    if (old.status != SampleStatus::valid || seconds <= 0 || seconds > 30)
                        return Sample{SampleStatus::warming_up};
                    const double delta = current.value - old.value;
                    if (delta < 0)
                        return Sample{SampleStatus::warming_up};
                    return Sample{SampleStatus::valid, delta / 1000.0 / seconds};
                }, SensorKind::measurement, rx_path.string()});
        }
        if (fs::exists(tx_path)) {
            add_number(sensors, base + "tx_total", iface + " TX total", "MiB", tx_path, 1.0 / 1048576.0);
            sensors.push_back({base + "tx_rate", iface + " TX rate", "KB/s",
                [tx_path, previous = Sample{SampleStatus::missing}, last = Clock::time_point{}]() mutable {
                    const auto current = number(tx_path);
                    const auto now = Clock::now();
                    const auto old = previous;
                    const auto seconds = std::chrono::duration<double>(now - last).count();
                    previous = current;
                    last = now;
                    if (current.status != SampleStatus::valid)
                        return current;
                    if (old.status != SampleStatus::valid || seconds <= 0 || seconds > 30)
                        return Sample{SampleStatus::warming_up};
                    const double delta = current.value - old.value;
                    if (delta < 0)
                        return Sample{SampleStatus::warming_up};
                    return Sample{SampleStatus::valid, delta / 1000.0 / seconds};
                }, SensorKind::measurement, tx_path.string()});
        }
    }
    for (const auto& device : entries(sys / "class/power_supply")) {
        if (text(device / "type") != "Battery")
            continue;
        const auto name = device.filename().string();
        const auto base = "battery/" + encode(name) + "/";
        for (const auto& [file, unit, scale] : {
            std::tuple{"capacity", "%", 1.0}, std::tuple{"voltage_now", "V", .000001},
            std::tuple{"current_now", "A", .000001}, std::tuple{"power_now", "W", .000001},
            std::tuple{"energy_now", "Wh", .000001}, std::tuple{"energy_full", "Wh", .000001},
            std::tuple{"charge_now", "Ah", .000001}, std::tuple{"charge_full", "Ah", .000001},
            std::tuple{"temp", "°C", .1}, std::tuple{"cycle_count", "", 1.0},
        }) {
            if (fs::exists(device / file))
                add_number(sensors, base + file, name + " " + file, unit, device / file, scale);
        }
        const bool direct_power = fs::exists(device / "power_now");
        const bool can_derive_power = fs::exists(device / "voltage_now") &&
            fs::exists(device / "current_now");
        if (!direct_power && !can_derive_power)
            continue;
        const auto read_power = [device, direct_power, can_derive_power] {
            auto direct = number(device / "power_now", .000001);
            if ((direct_power && direct.status == SampleStatus::valid) || !can_derive_power)
                return direct;
            const auto voltage = number(device / "voltage_now", .000001);
            const auto current = number(device / "current_now", .000001);
            if (voltage.status != SampleStatus::valid)
                return voltage;
            if (current.status != SampleStatus::valid)
                return current;
            return Sample{SampleStatus::valid, voltage.value * current.value};
        };
        if (!direct_power)
            sensors.push_back({base + "power_now", name + " power (derived)", "W", read_power});
        if (fs::exists(device / "status")) {
            sensors.push_back({base + "net-power", name + " charging/discharging power", "W",
                [read_power, device] {
                    auto sample = read_power();
                    if (sample.status != SampleStatus::valid)
                        return sample;
                    const auto status = text(device / "status");
                    if (status == "Charging")
                        return Sample{SampleStatus::valid, std::abs(sample.value)};
                    if (status == "Discharging")
                        return Sample{SampleStatus::valid, -std::abs(sample.value)};
                    if (sample.value == 0 && (status == "Full" || status == "Not charging"))
                        return sample;
                    return Sample{SampleStatus::unsupported};
                }});
        }
    }
    for (const auto& card : entries(sys / "class/drm")) {
        const auto device = card / "device";
        const auto vendor = text(device / "vendor");
        if (vendor != "0x1002" && vendor != "0x8086")
            continue;
        const std::string driver = vendor == "0x1002" ? "AMD" : "Intel";
        const auto base = "gpu/" + identity(device, sys) + "/";
        for (const auto& [file, unit, scale] : {
            std::tuple{"gpu_busy_percent", "%", 1.0}, std::tuple{"mem_busy_percent", "%", 1.0},
            std::tuple{"mem_info_vram_used", "MiB", 1.0 / 1048576},
            std::tuple{"mem_info_vram_total", "MiB", 1.0 / 1048576},
            std::tuple{"mem_info_gtt_used", "MiB", 1.0 / 1048576},
            std::tuple{"mem_info_gtt_total", "MiB", 1.0 / 1048576},
            std::tuple{"mem_info_vis_vram_used", "MiB", 1.0 / 1048576},
            std::tuple{"mem_info_vis_vram_total", "MiB", 1.0 / 1048576},
        }) {
            if (fs::exists(device / file))
                add_number(sensors, base + file, driver + " " + file, unit, device / file, scale);
        }
        if (fs::exists(device / "mem_info_vram_used") && fs::exists(device / "mem_info_vram_total")) {
            sensors.push_back({base + "vram_usage_percent", driver + " VRAM usage", "%",
                [used_path = device / "mem_info_vram_used", total_path = device / "mem_info_vram_total"]() {
                    const auto used = number(used_path);
                    if (used.status != SampleStatus::valid)
                        return used;
                    const auto total = number(total_path);
                    if (total.status != SampleStatus::valid)
                        return total;
                    if (total.value <= 0)
                        return Sample{SampleStatus::invalid};
                    return Sample{SampleStatus::valid, std::clamp(100.0 * used.value / total.value, 0.0, 100.0)};
                }, SensorKind::measurement, (device / "mem_info_vram_used").string()});
        }
        for (const auto& frequency : {"gt_act_freq_mhz", "gt_cur_freq_mhz"}) {
            if (fs::exists(card / frequency))
                add_number(sensors, base + frequency, driver + " " + frequency, "MHz", card / frequency);
        }
        for (const auto& tile : entries(device)) {
            if (!tile.filename().string().starts_with("tile"))
                continue;
            for (const auto& gt : entries(tile)) {
                if (!gt.filename().string().starts_with("gt"))
                    continue;
                for (const auto& frequency : {"act_freq", "cur_freq"}) {
                    const auto path = gt / "freq0" / frequency;
                    if (fs::exists(path))
                        add_number(sensors, base + tile.filename().string() + "/" +
                                   gt.filename().string() + "/" + frequency,
                                   driver + " " + gt.filename().string() + " " + frequency, "MHz", path);
                }
            }
        }
        for (const auto& clock : {"pp_dpm_sclk", "pp_dpm_mclk"}) {
            if (!fs::exists(device / clock))
                continue;
            sensors.push_back({base + clock, driver + " " + clock, "MHz", [path = device / clock] {
                std::ifstream input(path);
                std::string line;
                while (std::getline(input, line)) {
                    if (line.find('*') == std::string::npos)
                        continue;
                    const auto colon = line.find(':');
                    if (colon == std::string::npos)
                        break;
                    std::istringstream row(line.substr(colon + 1));
                    double frequency;
                    if (row >> frequency)
                        return Sample{SampleStatus::valid, frequency};
                }
                return Sample{input.is_open() ? SampleStatus::invalid : SampleStatus::missing};
            }});
        }
    }
}

#ifdef __linux__
struct Nvml {
    void* library = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    bool initialized = false;

    template<typename Function>
    Function load(const char* symbol) const
    {
        return library ? reinterpret_cast<Function>(dlsym(library, symbol)) : nullptr;
    }

    Nvml()
    {
        auto init = load<decltype(&nvmlInit_v2)>("nvmlInit_v2");
        initialized = init && init() == NVML_SUCCESS;
    }

    ~Nvml()
    {
        auto shutdown = load<decltype(&nvmlShutdown)>("nvmlShutdown");
        if (initialized && shutdown)
            shutdown();
        if (library)
            dlclose(library);
    }
};

SampleStatus nvml_status(nvmlReturn_t result)
{
    if (result == NVML_SUCCESS)
        return SampleStatus::valid;
    if (result == NVML_ERROR_NOT_SUPPORTED || result == NVML_ERROR_FUNCTION_NOT_FOUND)
        return SampleStatus::unsupported;
    if (result == NVML_ERROR_NO_PERMISSION)
        return SampleStatus::denied;
    if (result == NVML_ERROR_GPU_IS_LOST)
        return SampleStatus::missing;
    return SampleStatus::invalid;
}

template<typename Value, typename Read, typename Extract>
void add_nvml_value(std::vector<Sensor>& sensors, std::string id, std::string label,
                    std::string unit, Read read, Extract extract)
{
    sensors.push_back({std::move(id), std::move(label), std::move(unit), [read, extract] {
        Value value{};
        const auto status = nvml_status(read(&value));
        return Sample{status, status == SampleStatus::valid ? static_cast<double>(extract(value)) : 0};
    }});
}

void add_nvidia(std::vector<Sensor>& sensors)
{
    static const auto api = std::make_shared<Nvml>();
    if (!api->initialized)
        return;
    auto count_fn = api->load<decltype(&nvmlDeviceGetCount_v2)>("nvmlDeviceGetCount_v2");
    auto handle_fn = api->load<decltype(&nvmlDeviceGetHandleByIndex_v2)>("nvmlDeviceGetHandleByIndex_v2");
    auto uuid_fn = api->load<decltype(&nvmlDeviceGetUUID)>("nvmlDeviceGetUUID");
    unsigned count = 0;
    if (!count_fn || !handle_fn || !uuid_fn || count_fn(&count) != NVML_SUCCESS)
        return;
    for (unsigned index = 0; index < count; ++index) {
        nvmlDevice_t device;
        char uuid[96]{};
        if (handle_fn(index, &device) != NVML_SUCCESS ||
            uuid_fn(device, uuid, sizeof(uuid)) != NVML_SUCCESS)
            continue;
        const std::string base = "nvml/" + encode(uuid) + "/";
        const std::string prefix = "NVIDIA " + std::to_string(index) + " ";
        using UIntRead = nvmlReturn_t (*)(nvmlDevice_t, unsigned*);
        for (const auto& [symbol, key, label, unit, scale] : {
            std::tuple{"nvmlDeviceGetPowerUsage", "power", "power", "W", .001},
            std::tuple{"nvmlDeviceGetEnforcedPowerLimit", "power-limit", "power limit", "W", .001},
            std::tuple{"nvmlDeviceGetFanSpeed", "fan", "fan speed", "%", 1.0},
            std::tuple{"nvmlDeviceGetCurrPcieLinkGeneration", "pcie-gen", "PCIe generation", "", 1.0},
            std::tuple{"nvmlDeviceGetCurrPcieLinkWidth", "pcie-width", "PCIe width", "lanes", 1.0},
            std::tuple{"nvmlDeviceGetMaxPcieLinkGeneration", "pcie-max-gen", "max PCIe generation", "", 1.0},
            std::tuple{"nvmlDeviceGetMaxPcieLinkWidth", "pcie-max-width", "max PCIe width", "lanes", 1.0},
        }) {
            if (auto fn = api->load<UIntRead>(symbol))
                add_nvml_value<unsigned>(sensors, base + key, prefix + label, unit,
                    [fn, device](auto value) { return fn(device, value); },
                    [scale](auto value) { return value * scale; });
        }
        if (auto fn = api->load<decltype(&nvmlDeviceGetTemperature)>("nvmlDeviceGetTemperature"))
            add_nvml_value<unsigned>(sensors, base + "temperature", prefix + "temperature", "°C",
                [fn, device](auto value) { return fn(device, NVML_TEMPERATURE_GPU, value); },
                [](auto value) { return value; });
        if (auto fn = api->load<decltype(&nvmlDeviceGetPerformanceState)>("nvmlDeviceGetPerformanceState"))
            add_nvml_value<nvmlPstates_t>(sensors, base + "pstate", prefix + "performance state", "",
                [fn, device](auto value) { return fn(device, value); },
                [](auto value) { return static_cast<int>(value); });
        if (auto fn = api->load<decltype(&nvmlDeviceGetClockInfo)>("nvmlDeviceGetClockInfo")) {
            for (const auto& [type, name] : {std::pair{NVML_CLOCK_GRAPHICS, "graphics"},
                                           std::pair{NVML_CLOCK_MEM, "memory"},
                                           std::pair{NVML_CLOCK_SM, "SM"},
                                           std::pair{NVML_CLOCK_VIDEO, "video"}})
                add_nvml_value<unsigned>(sensors, base + "clock-" + name, prefix + name + " clock", "MHz",
                    [fn, device, type](auto value) { return fn(device, type, value); },
                    [](auto value) { return value; });
        }
        if (auto fn = api->load<decltype(&nvmlDeviceGetPcieThroughput)>("nvmlDeviceGetPcieThroughput")) {
            for (const auto& [type, name] : {std::pair{NVML_PCIE_UTIL_RX_BYTES, "RX"},
                                           std::pair{NVML_PCIE_UTIL_TX_BYTES, "TX"}})
                add_nvml_value<unsigned>(sensors, base + "pcie-" + name, prefix + "PCIe " + name, "KB/s",
                    [fn, device, type](auto value) { return fn(device, type, value); },
                    [](auto value) { return value; });
        }
        if (auto fn = api->load<decltype(&nvmlDeviceGetUtilizationRates)>("nvmlDeviceGetUtilizationRates")) {
            for (const auto& [field, name] : {std::pair{&nvmlUtilization_t::gpu, "GPU"},
                                            std::pair{&nvmlUtilization_t::memory, "memory"}})
                add_nvml_value<nvmlUtilization_t>(sensors, base + "usage-" + name,
                    prefix + name + " usage", "%",
                    [fn, device](auto value) { return fn(device, value); },
                    [field](auto value) { return value.*field; });
        }
        if (auto fn = api->load<decltype(&nvmlDeviceGetMemoryInfo)>("nvmlDeviceGetMemoryInfo")) {
            for (const auto& [field, name] : {std::pair{&nvmlMemory_t::total, "total"},
                                            std::pair{&nvmlMemory_t::used, "used"},
                                            std::pair{&nvmlMemory_t::free, "free"}})
                add_nvml_value<nvmlMemory_t>(sensors, base + "vram-" + name, prefix + "VRAM " + name, "MiB",
                    [fn, device](auto value) { return fn(device, value); },
                    [field](auto value) { return (value.*field) / 1048576.0; });
        }
    }
}
#endif

struct Cache {
    std::mutex worker;
    std::mutex published;
    std::vector<Sensor> sensors;
    std::map<std::string, std::pair<Sensor, Sample>, std::less<>> samples;
    std::map<std::string, std::vector<double>, std::less<>> histories;
    Clock::time_point discovery{};
    Clock::time_point sampled{};
    Clock::time_point stats_started{};
    Clock::time_point pause_started{};
    Clock::duration paused_total{};
    Clock::time_point pub_stats_started{};
    Clock::time_point pub_pause_started{};
    Clock::duration pub_paused_total{};
    bool pub_paused = false;
    bool needs_discovery = false;
    bool diagnostics = false;
    bool allow_unverified = false;
    bool stats_include_unverified = false;
    bool paused = false;
    std::atomic<uint64_t> revision{1};
    struct Reading {
        Sample current{SampleStatus::missing};
        Sample displayed{SampleStatus::missing};
        Clock::time_point next_sample{};
        Clock::time_point next_display{};
        std::optional<double> min_val;
        std::optional<double> max_val;
        double weighted_sum = 0;
        double total_sec = 0;
        double unweighted_sum = 0;
        uint64_t sample_count = 0;
        bool has_prev_valid = false;
        double prev_value = 0;
        Clock::time_point prev_time{};
        std::deque<std::pair<Clock::time_point, double>> window_samples;
        std::deque<double> sparkline;

        void reset_stats() {
            min_val.reset();
            max_val.reset();
            weighted_sum = 0;
            total_sec = 0;
            unweighted_sum = 0;
            sample_count = 0;
            has_prev_valid = false;
            prev_value = 0;
            prev_time = Clock::time_point{};
            window_samples.clear();
            sparkline.clear();
            current.minimum.reset();
            current.maximum.reset();
            current.average.reset();
            current.sample_count = 0;
            displayed.minimum.reset();
            displayed.maximum.reset();
            displayed.average.reset();
            displayed.sample_count = 0;
            next_sample = Clock::time_point{};
            next_display = Clock::time_point{};
        }
    };
    std::map<std::string, Reading, std::less<>> readings;
    std::vector<std::string> selections;
};

Cache& cache()
{
    static Cache instance;
    return instance;
}

}

std::vector<Sensor> discover(const fs::path& sys, const fs::path& proc, bool use_nvml)
{
    std::vector<Sensor> sensors;
    add_hwmon(sensors, sys);
    add_system(sensors, sys, proc);
    add_memory(sensors, sys, proc);
    add_rapl(sensors, sys);
    for (const auto& device : entries(sys / "class/block")) {
        std::error_code ec;
        if (fs::exists(device / "partition", ec) || ec)
            continue;
        const auto path = device / "stat";
        if (!fs::exists(path, ec) || ec)
            continue;
        const auto name = device.filename().string();
        for (const bool write : {false, true}) {
            const std::string direction = write ? "write" : "read";
            sensors.push_back({"disk/" + encode(name) + "/" + direction + "_rate",
                name + " " + direction + " rate", "MiB/s",
                [path, write, previous = std::optional<uint64_t>{}, last = Clock::time_point{}]() mutable {
                    errno = 0;
                    std::ifstream input(path);
                    if (!input) {
                        const int error = errno;
                        previous.reset();
                        const auto status = error == EACCES || error == EPERM ? SampleStatus::denied
                            : error == ENOENT || error == ENODEV ? SampleStatus::missing
                            : SampleStatus::read_error;
                        return Sample{status, 0, false, error};
                    }
                    uint64_t sectors = 0;
                    for (int field = 0; field <= (write ? 6 : 2); ++field) {
                        std::string token;
                        if (!(input >> token)) {
                            previous.reset();
                            return Sample{SampleStatus::invalid};
                        }
                        const auto result = std::from_chars(token.data(), token.data() + token.size(), sectors);
                        if (result.ec != std::errc{} || result.ptr != token.data() + token.size()) {
                            previous.reset();
                            return Sample{SampleStatus::invalid};
                        }
                    }
                    const auto now = Clock::now();
                    const auto seconds = std::chrono::duration<double>(now - last).count();
                    const auto old = previous;
                    previous = sectors;
                    last = now;
                    if (!old || sectors < *old || seconds <= 0 || seconds > 30)
                        return Sample{SampleStatus::warming_up};
                    // Linux block statistics count 512-byte sectors independently of disk geometry.
                    return Sample{SampleStatus::valid, (sectors - *old) / 2048.0 / seconds};
                }, SensorKind::measurement, path.string()});
        }
    }
#ifdef __linux__
    if (use_nvml)
        add_nvidia(sensors);
#else
    (void)use_nvml;
#endif
    for (auto& sensor : sensors) {
        if (!sensor.source.empty()) continue;
        if (sensor.id.starts_with("ram/") || sensor.id.starts_with("swap/"))
            sensor.source = (proc / "meminfo").string();
        else if (sensor.id.starts_with("zram/")) {
            const auto separator = sensor.id.find('/', 5);
            if (sensor.id.ends_with("/swap-used"))
                sensor.source = (proc / "swaps").string();
            else
                sensor.source = (sys / "block" / sensor.id.substr(5, separator - 5) / "mm_stat").string();
        } else if (sensor.id.starts_with("nvml/"))
            sensor.source = "NVML";
        else if (sensor.id.starts_with("powercap/"))
            sensor.source = (sys / "class/powercap").string() + " (energy/time derivative)";
        else if (sensor.id.starts_with("gpu/"))
            sensor.source = (sys / "class/drm").string();
        else if (sensor.id.starts_with("battery/"))
            sensor.source = (sys / "class/power_supply").string();
        else if (sensor.id.starts_with("net/"))
            sensor.source = (sys / "class/net").string();
    }
    std::stable_sort(sensors.begin(), sensors.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    // Multiple class links can point at the same physical endpoint.
    sensors.erase(std::unique(sensors.begin(), sensors.end(),
                              [](const auto& a, const auto& b) { return a.id == b.id; }), sensors.end());
    return sensors;
}

Selection parse_selection(std::string_view text)
{
    const auto split = text.find('|');
    Selection selection{text.substr(0, split)};
    if (split == std::string_view::npos)
        return selection;
    auto fields = text.substr(split + 1);
    if (fields.starts_with("@")) {
        fields.remove_prefix(1);
    } else {
        const auto options = fields.find("|@");
        selection.label = fields.substr(0, options);
        if (options == std::string_view::npos)
            return selection;
        fields.remove_prefix(options + 2);
    }
    while (!fields.empty()) {
        const auto delimiter = fields.find(';');
        const auto field = fields.substr(0, delimiter);
        fields.remove_prefix(delimiter == std::string_view::npos ? fields.size() : delimiter + 1);
        const auto separator = field.find('=');
        if (separator == std::string_view::npos)
            continue;
        const auto key = field.substr(0, separator);
        const auto value = field.substr(separator + 1);
        unsigned number = 0;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), number);
        const bool numeric = parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size();
        if (key == "unit") selection.unit = value;
        else if (key == "group") selection.group = value;
        else if (key == "precision" && numeric) selection.precision = std::min(number, 6u);
        else if (key == "poll" && numeric) selection.sample_ms = std::clamp(number, 250u, 30000u);
        else if (key == "display" && numeric) selection.display_ms = std::clamp(number, 250u, 30000u);
        else if (key == "range") selection.extrema = value == "1";
        else if (key == "cur" && (value == "0" || value == "1")) selection.show_cur = (value == "1");
        else if (key == "min" && (value == "0" || value == "1")) selection.show_min = (value == "1");
        else if (key == "max" && (value == "0" || value == "1")) selection.show_max = (value == "1");
        else if (key == "avg" && (value == "0" || value == "1")) selection.show_avg = (value == "1");
        else if (key == "window" && numeric) selection.avg_window_ms = std::min(number, 3600000u);
        else if (key == "graph") selection.graph = value == "1";
        else if (key == "order") {
            int ord = 0;
            const auto p_ord = std::from_chars(value.data(), value.data() + value.size(), ord);
            if (p_ord.ec == std::errc{} && p_ord.ptr == value.data() + value.size())
                selection.order = ord;
        } else if (key == "color") {
            auto hex = value;
            if (hex.starts_with("#"))
                hex.remove_prefix(1);
            if (hex.size() == 6) {
                unsigned rgb = 0;
                const auto p_hex = std::from_chars(hex.data(), hex.data() + hex.size(), rgb, 16);
                if (p_hex.ec == std::errc{} && p_hex.ptr == hex.data() + hex.size())
                    selection.color = rgb;
            }
        }
    }
    return selection;
}

const char* status_text(SampleStatus status)
{
    switch (status) {
    case SampleStatus::valid: return "available";
    case SampleStatus::missing: return "missing";
    case SampleStatus::denied: return "N/A - restricted access";
    case SampleStatus::invalid: return "invalid";
    case SampleStatus::fault: return "sensor fault";
    case SampleStatus::warming_up: return "warming up";
    case SampleStatus::unsupported: return "unsupported";
    case SampleStatus::sentinel: return "N/A - threshold endpoint";
    case SampleStatus::unverified: return "N/A - unverified";
    case SampleStatus::read_error: return "N/A - read error";
    }
    return "invalid";
}

const char* status_code(SampleStatus status)
{
    switch (status) {
    case SampleStatus::valid: return "VALID";
    case SampleStatus::missing: return "UNAVAILABLE";
    case SampleStatus::denied: return "PERMISSION_DENIED";
    case SampleStatus::invalid: return "INVALID_ENCODING";
    case SampleStatus::fault: return "SENSOR_FAULT";
    case SampleStatus::warming_up: return "WARMING_UP";
    case SampleStatus::unsupported: return "UNSUPPORTED";
    case SampleStatus::sentinel: return "PLACEHOLDER_OR_SENTINEL";
    case SampleStatus::unverified: return "UNVERIFIED";
    case SampleStatus::read_error: return "READ_ERROR";
    }
    return "UNVERIFIED";
}

const char* kind_text(SensorKind kind)
{
    switch (kind) {
    case SensorKind::measurement: return "Measurement";
    case SensorKind::limit: return "Limit";
    case SensorKind::critical: return "Critical limit";
    case SensorKind::indicator: return "Status";
    case SensorKind::control: return "Control";
    case SensorKind::unknown: return "Vendor attribute";
    }
    return "Vendor attribute";
}

std::string_view sensor_group(std::string_view id)
{
    if (id.find("/fan") != std::string_view::npos || id.find("/pwm") != std::string_view::npos) return "Fans";
    if (id.starts_with("cpu/") || id.starts_with("hwmon/coretemp/") ||
        id.starts_with("hwmon/k10temp/") || id.starts_with("hwmon/zenpower/") ||
        id.starts_with("thermal/x86_pkg_temp/")) return "CPU";
    if (id.starts_with("gpu/") || id.starts_with("nvml/") || id.starts_with("hwmon/amdgpu/") ||
        id.starts_with("hwmon/i915/") || id.starts_with("hwmon/xe/")) return "GPU";
    if (id.starts_with("ram/") || id.starts_with("swap/") || id.starts_with("zram/")) return "Memory";
    if (id.starts_with("disk/") || id.starts_with("hwmon/nvme/") || id.starts_with("hwmon/drivetemp/")) return "Storage";
    if (id.starts_with("powercap/") || id.starts_with("battery/")) return "Power";
    if (id.starts_with("net/") || id.starts_with("hwmon/iwlwifi") || id.starts_with("hwmon/mt7921")) return "Network";
    if (id.starts_with("thermal/")) return "Temperatures";
    return "Mainboard and other";
}

void update(const std::vector<std::string>& selections, bool diagnostics,
            unsigned default_avg_window_ms, bool allow_unverified,
            bool stats_include_unverified)
{
    auto& state = cache();
    std::lock_guard worker_guard(state.worker);
    if (selections.empty()) {
        if (!state.selections.empty()) {
            state.selections.clear();
            state.sensors.clear();
            state.readings.clear();
            state.stats_started = Clock::time_point{};
            state.paused_total = {};
            std::lock_guard publish_guard(state.published);
            state.samples.clear();
            state.histories.clear();
            state.pub_stats_started = Clock::time_point{};
            state.pub_paused_total = {};
            state.revision.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    const auto now = Clock::now();
    const bool changed = state.selections != selections ||
                         state.diagnostics != diagnostics ||
                         state.allow_unverified != allow_unverified ||
                         state.stats_include_unverified != stats_include_unverified;
    if (!changed && state.sampled != Clock::time_point{} &&
        now - state.sampled < std::chrono::milliseconds(50))
        return;

    if (changed ||
        (state.needs_discovery && now - state.discovery >= std::chrono::seconds(30))) {
        if (changed)
            state.readings.clear();
        auto sensors = discover("/sys", "/proc", std::any_of(selections.begin(), selections.end(),
            [](const auto& selection) { return selection.starts_with("nvml/"); }));
        state.sensors = std::move(sensors);
        state.discovery = now;
    }
    std::map<std::string, std::pair<Sensor, Sample>, std::less<>> samples;
    std::map<std::string, std::vector<double>, std::less<>> histories;
    state.needs_discovery = false;
    for (const auto& value : selections) {
        const auto selection = parse_selection(value);
        const auto id = std::string(selection.id);
        if (samples.contains(id))
            continue;
        auto sensor = std::lower_bound(state.sensors.begin(), state.sensors.end(), id,
            [](const auto& candidate, const auto& key) { return candidate.id < key; });
        if (sensor == state.sensors.end() || sensor->id != id) {
            state.needs_discovery = true;
            continue;
        }
        if (!diagnostics && sensor->kind != SensorKind::measurement)
            continue;
        auto& reading = state.readings[id];
        if (now >= reading.next_sample) {
            auto next = sensor->read();
            if ((next.status == SampleStatus::valid || next.status == SampleStatus::unverified) &&
                !std::isfinite(next.value)) {
                next.status = SampleStatus::invalid;
                next.value = 0.0;
            }
            const bool accept_unverified = allow_unverified && next.status == SampleStatus::unverified;
            const bool record_stats =
                !state.paused && sensor->kind == SensorKind::measurement &&
                std::isfinite(next.value) &&
                (next.status == SampleStatus::valid ||
                 (stats_include_unverified && accept_unverified));
            if (record_stats) {
                const unsigned window_ms = selection.avg_window_ms > 0
                    ? selection.avg_window_ms : default_avg_window_ms;
                reading.window_samples.emplace_back(now, next.value);
                if (reading.window_samples.size() > 2048)
                    reading.window_samples.pop_front();
                reading.sparkline.push_back(next.value);
                if (reading.sparkline.size() > 64)
                    reading.sparkline.pop_front();
                if (window_ms > 0) {
                    const auto cutoff = now - std::chrono::milliseconds(window_ms);
                    while (reading.window_samples.size() > 1 &&
                           reading.window_samples.front().first < cutoff) {
                        reading.window_samples.pop_front();
                    }
                    double wmin = reading.window_samples.front().second;
                    double wmax = wmin;
                    double wsum = 0;
                    double wsec = 0;
                    double usum = reading.window_samples.front().second;
                    for (size_t i = 1; i < reading.window_samples.size(); ++i) {
                        const auto& p0 = reading.window_samples[i - 1];
                        const auto& p1 = reading.window_samples[i];
                        wmin = std::min(wmin, p1.second);
                        wmax = std::max(wmax, p1.second);
                        usum += p1.second;
                        const double dt = std::chrono::duration<double>(p1.first - p0.first).count();
                        if (dt > 0) {
                            wsum += 0.5 * (p0.second + p1.second) * dt;
                            wsec += dt;
                        }
                    }
                    next.minimum = wmin;
                    next.maximum = wmax;
                    next.average = wsec > 0 ? (wsum / wsec) : (usum / reading.window_samples.size());
                    next.sample_count = reading.window_samples.size();
                } else {
                    reading.min_val = reading.min_val ? std::min(*reading.min_val, next.value) : next.value;
                    reading.max_val = reading.max_val ? std::max(*reading.max_val, next.value) : next.value;
                    reading.unweighted_sum += next.value;
                    reading.sample_count += 1;
                    if (reading.has_prev_valid) {
                        const double dt = std::chrono::duration<double>(now - reading.prev_time).count();
                        if (dt > 0) {
                            reading.weighted_sum += 0.5 * (reading.prev_value + next.value) * dt;
                            reading.total_sec += dt;
                        }
                    }
                    reading.has_prev_valid = true;
                    reading.prev_value = next.value;
                    reading.prev_time = now;
                    next.minimum = reading.min_val;
                    next.maximum = reading.max_val;
                    next.average = reading.total_sec > 0
                        ? (reading.weighted_sum / reading.total_sec)
                        : (reading.unweighted_sum / reading.sample_count);
                    next.sample_count = reading.sample_count;
                }
            } else {
                reading.has_prev_valid = false;
                next.minimum = reading.current.minimum;
                next.maximum = reading.current.maximum;
                next.average = reading.current.average;
                next.sample_count = reading.current.sample_count;
            }
            const auto deadline = next.status == SampleStatus::denied ? 30000u :
                sensor->kind == SensorKind::measurement ? selection.sample_ms :
                std::max(5000u, selection.sample_ms);
            reading.next_sample = now + std::chrono::milliseconds(deadline);
            reading.current = std::move(next);
        }
        if (now >= reading.next_display) {
            reading.displayed = reading.current;
            reading.next_display = now + std::chrono::milliseconds(selection.display_ms);
        }
        state.needs_discovery |= reading.current.status == SampleStatus::missing;
        samples.emplace(id, std::make_pair(Sensor{sensor->id,
            selection.label.empty() ? sensor->label : std::string(selection.label),
            selection.unit.empty() ? sensor->unit : std::string(selection.unit),
            {}, sensor->kind, sensor->source, sensor->scale},
                                          reading.displayed));
        if (!reading.sparkline.empty())
            histories.emplace(id, std::vector<double>(reading.sparkline.begin(), reading.sparkline.end()));
    }
    if (state.stats_started == Clock::time_point{}) {
        state.stats_started = now;
        state.paused_total = {};
        if (state.paused)
            state.pause_started = now;
    }
    state.selections = selections;
    state.diagnostics = diagnostics;
    state.allow_unverified = allow_unverified;
    state.stats_include_unverified = stats_include_unverified;
    state.sampled = now;
    std::lock_guard publish_guard(state.published);
    state.samples = std::move(samples);
    state.histories = std::move(histories);
    state.pub_stats_started = state.stats_started;
    state.pub_pause_started = state.pause_started;
    state.pub_paused_total = state.paused_total;
    state.pub_paused = state.paused;
    state.revision.fetch_add(1, std::memory_order_relaxed);
}

void reset_stats()
{
    auto& state = cache();
    std::lock_guard worker_guard(state.worker);
    const auto now = Clock::now();
    for (auto& [_, reading] : state.readings)
        reading.reset_stats();
    state.sampled = Clock::time_point{};
    state.stats_started = state.selections.empty() ? Clock::time_point{} : now;
    state.paused_total = {};
    if (state.paused && state.stats_started != Clock::time_point{})
        state.pause_started = state.stats_started;
    std::lock_guard publish_guard(state.published);
    for (auto& [_, entry] : state.samples) {
        entry.second.minimum.reset();
        entry.second.maximum.reset();
        entry.second.average.reset();
        entry.second.sample_count = 0;
    }
    state.histories.clear();
    state.pub_stats_started = state.stats_started;
    state.pub_pause_started = state.pause_started;
    state.pub_paused_total = state.paused_total;
    state.pub_paused = state.paused;
    state.revision.fetch_add(1, std::memory_order_relaxed);
}

void set_paused(bool paused)
{
    auto& state = cache();
    std::lock_guard worker_guard(state.worker);
    if (state.paused == paused)
        return;
    const auto now = Clock::now();
    if (paused) {
        state.pause_started = now;
        for (auto& [_, reading] : state.readings)
            reading.has_prev_valid = false;
    } else if (state.pause_started != Clock::time_point{}) {
        const auto pause_dur = now - state.pause_started;
        state.paused_total += pause_dur;
        for (auto& [_, reading] : state.readings) {
            reading.has_prev_valid = false;
            for (auto& ws : reading.window_samples)
                ws.first += pause_dur;
        }
        state.pause_started = Clock::time_point{};
    }
    state.paused = paused;
    {
        std::lock_guard publish_guard(state.published);
        state.pub_pause_started = state.pause_started;
        state.pub_paused_total = state.paused_total;
        state.pub_paused = state.paused;
    }
    state.revision.fetch_add(1, std::memory_order_relaxed);
}

bool is_paused()
{
    auto& state = cache();
    std::lock_guard guard(state.published);
    return state.pub_paused;
}

StatsState stats_state()
{
    auto& state = cache();
    std::lock_guard guard(state.published);
    StatsState out;
    out.paused = state.pub_paused;
    out.active_sensors = state.samples.size();
    for (const auto& [_, entry] : state.samples)
        out.total_samples += entry.second.sample_count;
    if (state.pub_stats_started != Clock::time_point{}) {
        const auto ref = state.pub_paused && state.pub_pause_started != Clock::time_point{}
            ? state.pub_pause_started
            : Clock::now();
        const auto active = (ref - state.pub_stats_started) - state.pub_paused_total;
        out.active_duration_s = std::max(0.0, std::chrono::duration<double>(active).count());
    }
    return out;
}

std::vector<std::pair<Sensor, Sample>> snapshot_samples()
{
    auto& state = cache();
    std::lock_guard guard(state.published);
    std::vector<std::pair<Sensor, Sample>> out;
    out.reserve(state.samples.size());
    for (const auto& [_, entry] : state.samples)
        out.push_back(entry);
    return out;
}

uint64_t publish_revision()
{
    return cache().revision.load(std::memory_order_relaxed);
}

std::vector<double> history(std::string_view id)
{
    auto& state = cache();
    std::lock_guard guard(state.published);
    const auto it = state.histories.find(id);
    if (it == state.histories.end())
        return {};
    return it->second;
}

std::optional<std::pair<Sensor, Sample>> get(std::string_view id)
{
    auto& state = cache();
    std::lock_guard guard(state.published);
    const auto sample = state.samples.find(id);
    if (sample == state.samples.end())
        return std::nullopt;
    return sample->second;
}

}
