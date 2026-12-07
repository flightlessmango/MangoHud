#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <string_view>
#include <unistd.h>
#include "spdlog/spdlog.h"
#include "memory.hpp"

namespace fs = std::filesystem;

static std::optional<float> read_ram_temp() {
    std::error_code ec;
    const fs::path hwmon_root("/sys/class/hwmon");
    if (!fs::exists(hwmon_root, ec))
        return std::nullopt;

    std::optional<float> max_temp;
    for (fs::directory_iterator it(hwmon_root, ec), end; !ec && it != end; it.increment(ec)) {
        const auto dir = it->path();
        std::ifstream name_file(dir / "name");
        std::string driver;
        if (!std::getline(name_file, driver))
            continue;
        if (driver != "jc42" && driver != "spd5118")
            continue;
        std::error_code inner_ec;
        for (fs::directory_iterator f_it(dir, inner_ec), f_end; !inner_ec && f_it != f_end;
             f_it.increment(inner_ec)) {
            const auto fname = f_it->path().filename().string();
            if (!fname.starts_with("temp") || !fname.ends_with("_input"))
                continue;
            std::ifstream val_file(f_it->path());
            std::string raw;
            if (!std::getline(val_file, raw))
                continue;
            const auto first = raw.find_first_not_of(" \t\r\n");
            const auto last = raw.find_last_not_of(" \t\r\n");
            if (first == std::string::npos)
                continue;
            const auto tok = std::string_view(raw).substr(first, last - first + 1);
            long long milli = 0;
            const auto parsed = std::from_chars(tok.data(), tok.data() + tok.size(), milli);
            if (parsed.ec != std::errc{} || parsed.ptr != tok.data() + tok.size())
                continue;
            const float c = static_cast<float>(milli) / 1000.f;
            if (std::isfinite(c))
                max_temp = max_temp ? std::max(*max_temp, c) : c;
        }
    }
    return max_temp;
}

RamInfo get_ram_snapshot() {
    RamInfo info;
    std::ifstream file("/proc/meminfo");
    if (!file.is_open()) {
        SPDLOG_ERROR("can't open /proc/meminfo");
        info.temp_c = read_ram_temp();
        return info;
    }

    std::map<std::string, float> meminfo;
    for (std::string line; std::getline(file, line);) {
        const auto colon = line.find(':');
        if (colon == std::string::npos)
            continue;
        std::string key = line.substr(0, colon);
        if (colon + 1 >= line.size())
            continue;
        try {
            meminfo[key] = std::stoull(line.substr(colon + 1)) / 1024.f / 1024.f;
        } catch (...) {
        }
    }

    if (const auto total = meminfo.find("MemTotal"); total != meminfo.end()) {
        info.total = total->second;
        info.has_total = true;
        if (const auto avail = meminfo.find("MemAvailable"); avail != meminfo.end()) {
            info.used = std::max(0.f, total->second - avail->second);
            info.has_used = true;
        }
    }
    if (const auto sw_total = meminfo.find("SwapTotal"), sw_free = meminfo.find("SwapFree");
        sw_total != meminfo.end() && sw_free != meminfo.end()) {
        info.swap_used = std::max(0.f, sw_total->second - sw_free->second);
        info.has_swap_used = true;
    }

    info.temp_c = read_ram_temp();
    return info;
}

std::map<std::string, float> get_ram_info() {
    const auto snap = get_ram_snapshot();
    std::map<std::string, float> ret = {
        { "total"       , snap.has_total ? snap.total : 0.f },
        { "used"        , snap.has_used ? snap.used : 0.f },
        { "swap_used"   , snap.has_swap_used ? snap.swap_used : 0.f }
    };
    return ret;
}

std::map<std::string, float> get_process_memory(pid_t pid)
{
    std::map<std::string, float> ret = {
        { "resident", 0 },
        { "shared"  , 0 },
        { "virtual" , 0 }
    };

    // https://man7.org/linux/man-pages/man3/sysconf.3.html
    // PAGESIZE - _SC_PAGESIZE
    // Size of a page in bytes.  Must not be less than 1.
    long page_size = sysconf(_SC_PAGESIZE);

    std::string f = "/proc/" + std::to_string(pid) + "/statm";

    std::ifstream file(f);

    if (!file.is_open()) {
        SPDLOG_ERROR("can't open {}", f);
        return ret;
    }

    size_t last_idx = 0;
    std::string line;
    std::getline(file, line);

    if (line.empty())
        return ret;

    std::array<uint64_t, 3> meminfo;

    for (auto i = 0; i < 3; i++) {
        auto idx = line.find(" ", last_idx);
        auto val = line.substr(last_idx, idx);

        meminfo[i] = std::stoull(val) * page_size;
        last_idx = idx + 1;
    }

    ret["resident"] = meminfo[1];
    ret["shared"]   = meminfo[2];
    ret["virtual"]  = meminfo[0];

    return ret;
}
