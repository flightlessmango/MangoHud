#include "sensor_catalog.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace fs = std::filesystem;
using namespace hardware_sensors;

namespace {

struct Fixture {
    fs::path root;

    Fixture()
    {
        auto pattern = (fs::current_path() / "sensor-fixture-XXXXXX").string();
        if (!mkdtemp(pattern.data()))
            std::abort();
        root = pattern;
    }

    ~Fixture() { fs::remove_all(root); }

    void write(const fs::path& path, const char* value)
    {
        fs::create_directories((root / path).parent_path());
        std::ofstream(root / path) << value << '\n';
    }

    std::vector<Sensor> scan() const { return discover(root / "sys", root / "proc", false); }
};

const Sensor& lookup(const std::vector<Sensor>& sensors, const std::string& id)
{
    auto found = std::find_if(sensors.begin(), sensors.end(), [&](const auto& sensor) { return sensor.id == id; });
    if (found == sensors.end())
        std::abort();
    return *found;
}

void expect(const Sample& sample, SampleStatus status, double value = 0)
{
    if (sample.status != status || std::abs(sample.value - value) > 0.00001)
        std::abort();
}

}

int main()
{
    const auto display = parse_selection("sensor/1|Custom label|@precision=1;unit=F;poll=1000;display=5000;group=CPU;range=1;cur=1;min=1;max=1;avg=1;window=4000;color=2E97CB;graph=1;order=-2");
    if (display.id != "sensor/1" || display.label != "Custom label" || display.precision != 1 ||
        display.unit != "F" || display.sample_ms != 1000 || display.display_ms != 5000 ||
        display.group != "CPU" || !display.extrema ||
        display.show_cur != true || display.show_min != true ||
        display.show_max != true || display.show_avg != true ||
        display.avg_window_ms != 4000 || display.color != 0x2E97CBu ||
        !display.graph || display.order != -2)
        return 1;
    const auto defaults = parse_selection("sensor/2|@poll=0;display=999999;precision=bad");
    if (!defaults.label.empty() || defaults.sample_ms != 250 || defaults.display_ms != 30000 ||
        defaults.precision != 2 || defaults.extrema ||
        defaults.show_cur.has_value() || defaults.avg_window_ms != 0 ||
        defaults.color.has_value() || defaults.graph || defaults.order != 0)
        return 1;
    Fixture fixture;
    const auto physical = fs::path("sys/devices/pci0000:00/0000:0b:00.0/nvme/nvme0");
    auto device = physical / "hwmon1";
    fixture.write(device / "name", "nvme");
    fixture.write(device / "temp1_label", "Composite");
    fixture.write(device / "temp1_input", "0");
    fixture.write(device / "temp1_fault", "0");
    fixture.write(device / "temp1_min", "-273150");
    fixture.write(device / "temp1_max", "65261850");
    fixture.write(device / "temp1_crit", "100000");
    fixture.write(device / "temp1_vendor", "52");
    fixture.write(device / "temp1_enable", "1");
    fixture.write(device / "temp1_crit_alarm", "1");
    fixture.write(device / "fan1_input", "0");
    fixture.write(device / "power1_average", "2500000");
    fixture.write(device / "in0_input", "1200");
    fixture.write(device / "freq1_input", "300000000");
    fs::create_directories(fixture.root / "sys/class/hwmon");
    fs::create_directory_symlink(fixture.root / device, fixture.root / "sys/class/hwmon/hwmon1");

    const fs::path mainboard = "sys/devices/platform/it87.2624/hwmon/hwmon4";
    fixture.write(mainboard / "name", "it8628");
    fixture.write(mainboard / "temp2_input", "-55000");
    fixture.write(mainboard / "fan4_input", "0");
    fixture.write(mainboard / "pwm1", "128");
    fixture.write(mainboard / "pwm1_enable", "2");
    fixture.write(mainboard / "pwm1_auto_channels_temp", "1");
    fixture.write(mainboard / "pwm1_auto_point1_temp", "45000");
    fixture.write(mainboard / "in7_input", "3360");
    fixture.write(mainboard / "in7_label", "3VSB");
    fs::create_directory_symlink(fixture.root / mainboard, fixture.root / "sys/class/hwmon/hwmon4");

    const fs::path gpu_hwmon = "sys/devices/pci0000:00/0000:01:00.0/hwmon/hwmon2";
    fixture.write(gpu_hwmon / "name", "amdgpu");
    fixture.write(gpu_hwmon / "fan1_enable", "0");
    fixture.write(gpu_hwmon / "pwm1", "0");
    fixture.write(gpu_hwmon / "temp1_crit_hyst", "-273150");
    fs::create_directory_symlink(fixture.root / gpu_hwmon, fixture.root / "sys/class/hwmon/hwmon2");

    const fs::path gpu_drm = "sys/devices/pci0000:00/0000:01:00.0";
    fixture.write(gpu_drm / "vendor", "0x1002");
    fixture.write(gpu_drm / "mem_info_vram_used", "2147483648");
    fixture.write(gpu_drm / "mem_info_vram_total", "8589934592");
    fixture.write(gpu_drm / "mem_info_gtt_used", "134217728");
    fs::create_directories(fixture.root / "sys/class/drm/card0");
    fs::create_directory_symlink(fixture.root / gpu_drm, fixture.root / "sys/class/drm/card0/device");

    fixture.write("proc/meminfo", "MemTotal: 8388608 kB\nMemAvailable: 3145728 kB\nSwapTotal: 1048576 kB\nSwapFree: 1048576 kB");
    fixture.write("proc/swaps", "Filename Type Size Used Priority\n/dev/zram0 partition 1048576 131072 100");
    fixture.write("proc/stat", "cpu  100 0 50 850 0 0 0 0 0 0\ncpu0 50 0 25 425 0 0 0 0 0 0\n");
    fixture.write("sys/block/zram0/mm_stat", "1073741824 268435456 536870912 0");
    fixture.write("sys/class/power_supply/BAT0/type", "Battery");
    fixture.write("sys/class/power_supply/BAT0/status", "Discharging");
    fixture.write("sys/class/power_supply/BAT0/voltage_now", "12000000");
    fixture.write("sys/class/power_supply/BAT0/current_now", "500000");
    fixture.write("sys/class/powercap/intel-rapl:0/name", "package-0");
    fixture.write("sys/class/powercap/intel-rapl:0/energy_uj", "900000");
    fixture.write("sys/class/powercap/intel-rapl:0/max_energy_range_uj", "1000000");
    fixture.write("sys/class/thermal/thermal_zone0/type", "acpitz");
    fixture.write("sys/class/thermal/thermal_zone0/temp", "-2500");
    fixture.write("sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "3200000");
    fixture.write("sys/devices/system/cpu/cpu1/cpufreq/scaling_cur_freq", "3600000");
    fixture.write("sys/class/net/enp0s31f6/operstate", "up");
    fixture.write("sys/class/net/enp0s31f6/statistics/rx_bytes", "1048576");
    fixture.write("sys/class/net/enp0s31f6/statistics/tx_bytes", "2097152");
    fixture.write("sys/class/net/lo/operstate", "unknown");
    fixture.write("sys/class/net/lo/statistics/rx_bytes", "999");

    const auto base = std::string("hwmon/nvme/devices%2Fpci0000%3A00%2F0000%3A0b%3A00.0/");
    const auto sensors = fixture.scan();
    const std::string board = "hwmon/it8628/devices%2Fplatform%2Fit87.2624/";
    const std::string gpu_base = "hwmon/amdgpu/devices%2Fpci0000%3A00%2F0000%3A01%3A00.0/";
    expect(lookup(sensors, board + "temp2_input").read(), SampleStatus::unverified, -55);
    expect(lookup(sensors, board + "fan4_input").read(), SampleStatus::valid, 0);
    expect(lookup(sensors, board + "pwm1").read(), SampleStatus::valid, 128);
    if (lookup(sensors, board + "pwm1").kind != SensorKind::control)
        return 1;
    const auto pwm_pct = lookup(sensors, board + "pwm1_percent").read();
    if (pwm_pct.status != SampleStatus::valid || std::abs(pwm_pct.value - (12800.0 / 255.0)) > 0.01)
        return 1;
    if (lookup(sensors, board + "pwm1_auto_point1_temp").kind != SensorKind::limit)
        return 1;
    expect(lookup(sensors, board + "pwm1_auto_point1_temp").read(), SampleStatus::valid, 45);
    expect(lookup(sensors, board + "in7_input").read(), SampleStatus::valid, 3.36);
    expect(lookup(sensors, gpu_base + "pwm1").read(), SampleStatus::unsupported);
    expect(lookup(sensors, gpu_base + "pwm1_percent").read(), SampleStatus::unsupported);
    expect(lookup(sensors, gpu_base + "temp1_crit_hyst").read(), SampleStatus::unverified, -273.15);
    expect(lookup(sensors, "gpu/devices%2Fpci0000%3A00%2F0000%3A01%3A00.0/vram_usage_percent").read(), SampleStatus::valid, 25);
    expect(lookup(sensors, "gpu/devices%2Fpci0000%3A00%2F0000%3A01%3A00.0/mem_info_gtt_used").read(), SampleStatus::valid, 128);

    const auto temperature = lookup(sensors, base + "temp1_input");
    expect(temperature.read(), SampleStatus::valid, 0);
    if (!temperature.read().alarm || temperature.label != "nvme Composite" || temperature.unit != "°C")
        return 1;
    expect(lookup(sensors, base + "fan1_input").read(), SampleStatus::valid, 0);
    const auto minimum = lookup(sensors, base + "temp1_min").read();
    expect(minimum, SampleStatus::sentinel, -273.15);
    if (minimum.raw != "-273150" || lookup(sensors, base + "temp1_min").kind != SensorKind::limit)
        return 1;
    expect(lookup(sensors, base + "temp1_max").read(), SampleStatus::sentinel, 65261.85);
    expect(lookup(sensors, base + "temp1_crit").read(), SampleStatus::valid, 100);
    if (lookup(sensors, base + "temp1_crit").kind != SensorKind::critical ||
        lookup(sensors, base + "temp1_enable").kind != SensorKind::control ||
        lookup(sensors, base + "temp1_crit_alarm").kind != SensorKind::indicator)
        return 1;
    expect(lookup(sensors, base + "temp1_vendor").read(), SampleStatus::unverified, 52);
    expect(lookup(sensors, base + "power1_average").read(), SampleStatus::valid, 2.5);
    expect(lookup(sensors, base + "in0_input").read(), SampleStatus::valid, 1.2);
    expect(lookup(sensors, base + "freq1_input").read(), SampleStatus::valid, 300);
    expect(lookup(sensors, "ram/used").read(), SampleStatus::valid, 5);
    expect(lookup(sensors, "swap/used").read(), SampleStatus::valid, 0);
    expect(lookup(sensors, "zram/zram0/1").read(), SampleStatus::valid, .25);
    expect(lookup(sensors, "zram/zram0/swap-used").read(), SampleStatus::valid, .125);
    expect(lookup(sensors, "battery/BAT0/power_now").read(), SampleStatus::valid, 6);
    expect(lookup(sensors, "battery/BAT0/net-power").read(), SampleStatus::valid, -6);
    expect(lookup(sensors, "thermal/acpitz/class%2Fthermal%2Fthermal_zone0").read(), SampleStatus::valid, -2.5);
    expect(lookup(sensors, "cpu/cpu0/frequency").read(), SampleStatus::valid, 3200);
    expect(lookup(sensors, "cpu/avg/frequency").read(), SampleStatus::valid, 3400);

    const auto cpu_load = lookup(sensors, "cpu/total/load");
    expect(cpu_load.read(), SampleStatus::warming_up);
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    fixture.write("proc/stat", "cpu  150 0 50 900 0 0 0 0 0 0\ncpu0 75 0 25 450 0 0 0 0 0 0\n");
    expect(cpu_load.read(), SampleStatus::valid, 50);

    expect(lookup(sensors, "net/enp0s31f6/operstate").read(), SampleStatus::valid, 1);
    expect(lookup(sensors, "net/enp0s31f6/rx_total").read(), SampleStatus::valid, 1);
    expect(lookup(sensors, "net/enp0s31f6/tx_total").read(), SampleStatus::valid, 2);
    const auto rx_rate = lookup(sensors, "net/enp0s31f6/rx_rate");
    expect(rx_rate.read(), SampleStatus::warming_up);
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    fixture.write("sys/class/net/enp0s31f6/statistics/rx_bytes", "1058576");
    if (rx_rate.read().status != SampleStatus::valid)
        return 1;
    if (std::any_of(sensors.begin(), sensors.end(), [](const auto& s) { return s.id == "net/lo/operstate"; }))
        return 1;
    if (sensor_group(board + "pwm1_percent") != "Fans" ||
        sensor_group("net/enp0s31f6/rx_rate") != "Network" ||
        sensor_group("hwmon/drivetemp/foo/temp1_input") != "Storage" ||
        sensor_group("cpu/avg/frequency") != "CPU")
        return 1;

    const auto power = lookup(sensors, "powercap/class%2Fpowercap%2Fintel-rapl%3A0/power");
    expect(power.read(), SampleStatus::warming_up);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    fixture.write("sys/class/powercap/intel-rapl:0/energy_uj", "100000");
    const auto wrapped = power.read();
    if (wrapped.status != SampleStatus::valid || wrapped.value <= 0)
        return 1;

    fixture.write(device / "temp1_input", "-1250");
    expect(temperature.read(), SampleStatus::valid, -1.25);
    fixture.write(device / "temp1_fault", "1");
    expect(temperature.read(), SampleStatus::fault, -1.25);
    if (temperature.read().raw != "-1250")
        return 1;
    fixture.write(device / "temp1_input", "999999999999999999999999999999999999");
    expect(temperature.read(), SampleStatus::invalid);
    fixture.write(device / "temp1_input", "not a measurement");
    expect(temperature.read(), SampleStatus::invalid);
    fs::remove(fixture.root / "sys/class/hwmon/hwmon1");
    const auto renamed = physical.parent_path() / "nvme3/hwmon9";
    fs::create_directories((fixture.root / renamed).parent_path());
    fs::rename(fixture.root / device, fixture.root / renamed);
    expect(temperature.read(), SampleStatus::missing);
    fixture.write(renamed / "temp1_input", "2000");
    fixture.write(renamed / "temp1_fault", "0");
    fs::create_directory_symlink(fixture.root / renamed, fixture.root / "sys/class/hwmon/hwmon9");
    expect(lookup(fixture.scan(), base + "temp1_input").read(), SampleStatus::valid, 2);

    // Live cache update, statistics, rolling history, and reset_stats test on /proc/meminfo-like live sysfs
    const auto live = discover("/sys", "/proc", false);
    if (!live.empty()) {
        auto live_meas = std::find_if(live.begin(), live.end(), [](const auto& s) {
            return s.id == "ram/used";
        });
        if (live_meas != live.end()) {
            const std::vector<std::string> sel = {"ram/used|RAM|@poll=250;display=250;cur=1;min=1;max=1;avg=1;graph=1"};
            update(sel, false, 0);
            const auto s1 = get("ram/used");
            if (!s1 || s1->second.status != SampleStatus::valid ||
                !s1->second.minimum || !s1->second.maximum || !s1->second.average ||
                s1->second.sample_count != 1)
                return 1;
            if (history("ram/used").size() != 1)
                return 1;
            reset_stats();
            const auto s_reset = get("ram/used");
            if (!s_reset || s_reset->second.status != SampleStatus::valid ||
                s_reset->second.value != s1->second.value ||
                s_reset->second.minimum.has_value() ||
                s_reset->second.maximum.has_value() || s_reset->second.average.has_value() ||
                s_reset->second.sample_count != 0 || !history("ram/used").empty())
                return 1;
            const auto rev_before = publish_revision();
            set_paused(true);
            if (!is_paused() || publish_revision() <= rev_before)
                return 1;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            update(sel, false, 0);
            const auto s_paused = get("ram/used");
            if (!s_paused || s_paused->second.status != SampleStatus::valid ||
                s_paused->second.minimum.has_value() ||
                s_paused->second.maximum.has_value() ||
                s_paused->second.average.has_value() ||
                s_paused->second.sample_count != 0)
                return 1;
            set_paused(false);
            if (is_paused())
                return 1;
            update({}, false, 0);
        }
    }

    // Concurrent MemoryReader access across multiple threads must remain race-free
    {
        std::vector<const Sensor*> mem_sensors;
        for (const auto& s : sensors) {
            if (s.id == "ram/used" || s.id == "ram/available" || s.id == "swap/used")
                mem_sensors.push_back(&s);
        }
        if (mem_sensors.size() != 3)
            return 1;
        std::vector<std::thread> readers;
        for (int t = 0; t < 4; ++t) {
            readers.emplace_back([&, t] {
                for (int iter = 0; iter < 50; ++iter) {
                    const auto sample = mem_sensors[(iter + t) % mem_sensors.size()]->read();
                    if (sample.status != SampleStatus::valid)
                        std::abort();
                }
            });
        }
        for (auto& th : readers)
            th.join();
    }

    // Verify scale metadata & unverified sensor opt-in stats policy on live it8628 or hwmon temp
    if (!live.empty()) {
        auto unverified_it = std::find_if(live.begin(), live.end(), [](const auto& s) {
            return s.kind == SensorKind::measurement &&
                   s.read().status == SampleStatus::unverified;
        });
        if (unverified_it != live.end()) {
            const std::vector<std::string> sel = {unverified_it->id};
            // Opt-in value without stats_include_unverified: status remains unverified, no stats accumulated
            update(sel, false, 0, true, false);
            const auto u1 = get(unverified_it->id);
            if (!u1 || u1->second.status != SampleStatus::unverified ||
                u1->second.minimum.has_value() || u1->second.maximum.has_value() ||
                u1->second.average.has_value() || u1->second.sample_count != 0 ||
                !history(unverified_it->id).empty())
                return 1;
            // Opt-in value WITH stats_include_unverified: status STILL unverified, stats accumulated
            update(sel, false, 0, true, true);
            const auto u2 = get(unverified_it->id);
            if (!u2 || u2->second.status != SampleStatus::unverified ||
                !u2->second.minimum.has_value() || u2->second.sample_count != 1)
                return 1;
            reset_stats();
            update({}, false, 0);
        }
    }
}
