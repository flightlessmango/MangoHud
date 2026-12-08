#include "process_info.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <sd-bus.h>
#include <spawn.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include "string_utils.h"

extern char** environ;

namespace process_info {
namespace {

std::string ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char ch : sv)
        out.push_back(static_cast<char>(std::tolower(ch)));
    return out;
}

bool contains_ci(std::string_view haystack, std::string_view needle) {
    if (needle.empty() || haystack.size() < needle.size())
        return false;
    return ascii_lower(haystack).find(ascii_lower(needle)) != std::string::npos;
}

std::string basename_any(std::string_view path) {
    const auto slash = path.find_last_of('/');
    if (slash != std::string_view::npos)
        path.remove_prefix(slash + 1);
    const auto bslash = path.find_last_of('\\');
    if (bslash != std::string_view::npos)
        path.remove_prefix(bslash + 1);
    return std::string(path);
}

std::string dirname_posix(std::string_view path) {
    const auto slash = path.find_last_of('/');
    if (slash == std::string_view::npos)
        return {};
    if (slash == 0)
        return "/";
    return std::string(path.substr(0, slash));
}

bool read_file_small(const std::string& path, std::string& out, size_t max_bytes = 65536) {
    out.clear();
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    char buf[4096];
    while (out.size() < max_bytes) {
        const size_t to_read = std::min(sizeof(buf), max_bytes - out.size());
        const ssize_t n = ::read(fd, buf, to_read);
        if (n > 0) {
            out.append(buf, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            ::close(fd);
            return false;
        }
    }
    ::close(fd);
    return true;
}

std::string readlink_proc(const std::string& path) {
    std::array<char, 4096> buf{};
    const ssize_t n = ::readlink(path.c_str(), buf.data(), buf.size() - 1);
    if (n <= 0)
        return {};
    return std::string(buf.data(), static_cast<size_t>(n));
}

uint16_t read_u16_le(std::span<const uint8_t> b, size_t off) {
    return static_cast<uint16_t>(b[off]) | (static_cast<uint16_t>(b[off + 1]) << 8);
}

uint16_t read_u16_be(std::span<const uint8_t> b, size_t off) {
    return (static_cast<uint16_t>(b[off]) << 8) | static_cast<uint16_t>(b[off + 1]);
}

uint32_t read_u32_le(std::span<const uint8_t> b, size_t off) {
    return static_cast<uint32_t>(b[off]) |
           (static_cast<uint32_t>(b[off + 1]) << 8) |
           (static_cast<uint32_t>(b[off + 2]) << 16) |
           (static_cast<uint32_t>(b[off + 3]) << 24);
}

bool is_wine_binary_name(std::string_view base) {
    const auto lower = ascii_lower(base);
    return lower == "wine-preloader" || lower == "wine64-preloader" ||
           lower == "wine" || lower == "wine64";
}

std::string find_wine_exe_arg(const std::string& cmdline_raw) {
    size_t pos = 0;
    while (pos < cmdline_raw.size()) {
        const size_t nul = cmdline_raw.find('\0', pos);
        const std::string_view arg = (nul == std::string::npos)
            ? std::string_view(cmdline_raw).substr(pos)
            : std::string_view(cmdline_raw).substr(pos, nul - pos);
        if (!arg.empty() && ends_with(std::string(arg), ".exe", true))
            return std::string(arg);
        if (nul == std::string::npos)
            break;
        pos = nul + 1;
    }
    return {};
}

std::string find_comm_matching_file(const std::string& cwd, const std::string& comm) {
    if (cwd.empty() || comm.empty())
        return {};
    DIR* dir = ::opendir(cwd.c_str());
    if (!dir)
        return {};
    std::string found;
    while (struct dirent* ent = ::readdir(dir)) {
        const std::string_view name(ent->d_name);
        if (name.rfind(comm, 0) == 0) {
            found = cwd + "/" + std::string(name);
            break;
        }
    }
    ::closedir(dir);
    return found;
}

std::string find_proton_version_file(const std::string& exe_path) {
    if (exe_path.empty())
        return {};
    const std::string dir = dirname_posix(exe_path);
    if (dir.empty())
        return {};

    std::vector<std::string> candidates;
    // .../dist/bin/wine*, .../files/bin/wine*, .../files/bin-wow64/wine*
    const std::string p1 = dirname_posix(dir);
    const std::string p2 = dirname_posix(p1);
    if (!p2.empty())
        candidates.push_back(p2 + "/version");
    // .../files/lib/wine/*
    const std::string p3 = dirname_posix(p2);
    const std::string p4 = dirname_posix(p3);
    if (!p4.empty())
        candidates.push_back(p4 + "/version");

    for (const auto& cand : candidates) {
        if (::access(cand.c_str(), R_OK) == 0)
            return cand;
    }
    return {};
}

std::string run_wine_version_binary(const std::string& wine_bin) {
    if (wine_bin.empty() || ::access(wine_bin.c_str(), X_OK) != 0)
        return {};

    int stdout_pipe[2];
    if (::pipe2(stdout_pipe, O_CLOEXEC) != 0)
        return {};

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, stdout_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&actions, stdout_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, stdout_pipe[1]);

    // Build child env without WINELOADERNOEXEC
    std::vector<std::string> env_storage;
    std::vector<char*> envp;
    if (environ) {
        for (char** p = environ; *p; ++p) {
            if (std::strncmp(*p, "WINELOADERNOEXEC=", 17) != 0)
                envp.push_back(*p);
        }
    }
    envp.push_back(nullptr);

    char arg1[] = "--version";
    char* argv[] = {const_cast<char*>(wine_bin.c_str()), arg1, nullptr};

    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, wine_bin.c_str(), &actions, nullptr, argv, envp.data());
    posix_spawn_file_actions_destroy(&actions);
    ::close(stdout_pipe[1]);

    if (rc != 0 || pid <= 0) {
        ::close(stdout_pipe[0]);
        return {};
    }

    std::string out;
    char buf[256];
    for (;;) {
        const ssize_t n = ::read(stdout_pipe[0], buf, sizeof(buf));
        if (n > 0) {
            if (out.size() < 512)
                out.append(buf, std::min(static_cast<size_t>(n), 512 - out.size()));
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    ::close(stdout_pipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return {};
    return trim_copy(out);
}

std::string scan_winesync_fds(pid_t pid) {
    const std::string fd_dir_path = "/proc/" + std::to_string(pid) + "/fd";
    DIR* dir = ::opendir(fd_dir_path.c_str());
    if (!dir)
        return "NONE";

    const int dfd = ::dirfd(dir);
    std::string result = "NONE";
    char target[512];
    while (struct dirent* ent = ::readdir(dir)) {
        if (ent->d_name[0] == '.')
            continue;
        const ssize_t n = ::readlinkat(dfd, ent->d_name, target, sizeof(target) - 1);
        if (n <= 0)
            continue;
        if (auto match = classify_winesync_link(std::string_view(target, static_cast<size_t>(n)))) {
            result = std::string(*match);
            break;
        }
    }
    ::closedir(dir);
    return result;
}

void scan_maps_features(pid_t pid, bool& gamemode, bool& vkbasalt) {
    gamemode = false;
    vkbasalt = false;
    std::ifstream in("/proc/" + std::to_string(pid) + "/maps");
    if (!in)
        return;
    std::string line;
    while (std::getline(in, line)) {
        if (!gamemode && contains_ci(line, "gamemode"))
            gamemode = true;
        if (!vkbasalt && contains_ci(line, "vkbasalt"))
            vkbasalt = true;
        if (gamemode && vkbasalt)
            break;
    }
}

} // namespace

std::optional<uint64_t> parse_proc_stat_starttime(std::string_view stat_line) {
    const auto rparen = stat_line.rfind(')');
    if (rparen == std::string_view::npos)
        return std::nullopt;
    std::string_view rest = stat_line.substr(rparen + 1);
    // Fields after ')': field 3 is state, field 22 is starttime (index 19 after ')').
    int field_idx = 0;
    size_t pos = 0;
    while (pos < rest.size()) {
        while (pos < rest.size() && rest[pos] == ' ')
            ++pos;
        if (pos >= rest.size())
            break;
        const size_t end = rest.find(' ', pos);
        const std::string_view tok = (end == std::string_view::npos)
            ? rest.substr(pos)
            : rest.substr(pos, end - pos);
        if (field_idx == 19) {
            uint64_t val = 0;
            for (char ch : tok) {
                if (ch < '0' || ch > '9')
                    return std::nullopt;
                val = val * 10 + static_cast<uint64_t>(ch - '0');
            }
            return val;
        }
        ++field_idx;
        if (end == std::string_view::npos)
            break;
        pos = end;
    }
    return std::nullopt;
}

std::string detect_binary_arch_from_bytes(std::span<const uint8_t> bytes) {
    if (bytes.size() >= 20 &&
        bytes[0] == 0x7F && bytes[1] == 'E' && bytes[2] == 'L' && bytes[3] == 'F') {
        const uint8_t ei_class = bytes[4];
        const uint8_t ei_data = bytes[5];
        const uint16_t e_machine = (ei_data == 2) ? read_u16_be(bytes, 18) : read_u16_le(bytes, 18);
        switch (e_machine) {
        case 0x003E: return "x86_64";
        case 0x0003: return "x86";
        case 0x00B7: return "aarch64";
        case 0x0028: return "arm";
        case 0x00F3: return (ei_class == 2) ? "riscv64" : "riscv32";
        case 0x0015: return "ppc64";
        case 0x0014: return "ppc";
        default: return "UNKNOWN";
        }
    }

    if (bytes.size() >= 64 && bytes[0] == 'M' && bytes[1] == 'Z') {
        const uint32_t pe_off = read_u32_le(bytes, 0x3C);
        if (pe_off <= bytes.size() - 26 &&
            bytes[pe_off] == 'P' && bytes[pe_off + 1] == 'E' &&
            bytes[pe_off + 2] == 0 && bytes[pe_off + 3] == 0) {
            const uint16_t machine = read_u16_le(bytes, pe_off + 4);
            switch (machine) {
            case 0x8664: return "x86_64";
            case 0x014C: return "x86";
            case 0xAA64: return "aarch64";
            case 0x01C0:
            case 0x01C4: return "arm";
            default: {
                const uint16_t opt_magic = read_u16_le(bytes, pe_off + 24);
                if (opt_magic == 0x020B)
                    return "64-bit";
                if (opt_magic == 0x010B)
                    return "32-bit";
                return "UNKNOWN";
            }
            }
        }
    }

    return "UNKNOWN";
}

std::string detect_binary_arch_file(const std::string& path) {
    if (path.empty())
        return "UNKNOWN";
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return "UNKNOWN";
    std::array<uint8_t, 4096> buf{};
    size_t total = 0;
    while (total < buf.size()) {
        const ssize_t n = ::read(fd, buf.data() + total, buf.size() - total);
        if (n > 0)
            total += static_cast<size_t>(n);
        else if (n == 0 || errno != EINTR)
            break;
    }
    ::close(fd);
    return detect_binary_arch_from_bytes(std::span<const uint8_t>(buf.data(), total));
}

std::string parse_os_release_pretty_name(std::string_view content) {
    std::istringstream iss{std::string(content)};
    std::string line;
    while (std::getline(iss, line)) {
        if (line.rfind("PRETTY_NAME=", 0) == 0) {
            std::string val = trim_copy(line.substr(12));
            val.erase(std::remove(val.begin(), val.end(), '"'), val.end());
            return trim_copy(val);
        }
    }
    return {};
}

std::string clean_cpu_model_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    int paren_depth = 0;
    for (char ch : raw) {
        if (ch == '(') {
            ++paren_depth;
        } else if (ch == ')') {
            if (paren_depth > 0)
                --paren_depth;
        } else if (paren_depth == 0) {
            out.push_back(ch);
        }
    }
    return trim_copy(out);
}

std::string parse_proton_version_text(std::string_view content) {
    std::istringstream iss{std::string(content)};
    std::string first_col;
    std::string second_col;
    if (!(iss >> first_col >> second_col) || second_col.empty())
        return {};
    if (second_col.rfind("proton-", 0) == 0)
        return "Proton " + second_col.substr(7);
    return "Proton " + second_col;
}

std::optional<std::string_view> classify_winesync_link(std::string_view target) {
    if (contains_ci(target, "ntsync"))
        return std::string_view("NTsync");
    if (contains_ci(target, "fsync"))
        return std::string_view("Fsync");
    if (contains_ci(target, "esync"))
        return std::string_view("Esync");
    if (contains_ci(target, "winesync"))
        return std::string_view("Wserver");
    return std::nullopt;
}

void ProcessInfoProvider::ensure_system_static_locked() {
    if (static_system_loaded)
        return;
    static_system_loaded = true;

    struct utsname uts{};
    if (::uname(&uts) == 0)
        kernel_release = uts.release;

    std::string os_rel;
    if (read_file_small("/etc/os-release", os_rel))
        os_name = parse_os_release_pretty_name(os_rel);

    std::string cpuinfo;
    if (read_file_small("/proc/cpuinfo", cpuinfo, 262144)) {
        std::istringstream iss(cpuinfo);
        std::string line;
        std::string last_model;
        while (std::getline(iss, line)) {
            if (line.rfind("model name", 0) == 0) {
                const auto colon = line.find(':');
                if (colon != std::string::npos)
                    last_model = line.substr(colon + 1);
            }
        }
        if (!last_model.empty())
            cpu_name = clean_cpu_model_name(last_model);
    }

    if (const char* desktop = std::getenv("XDG_CURRENT_DESKTOP"))
        desktop_session = desktop;
}

std::optional<std::string> ProcessInfoProvider::get_cpu_governor_locked(
    std::chrono::steady_clock::time_point now) {
    if (last_governor_check.time_since_epoch().count() == 0 ||
        now - last_governor_check >= std::chrono::milliseconds(1500)) {
        last_governor_check = now;
        std::string gov;
        if (read_file_small("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", gov, 256)) {
            cpu_governor = trim_copy(gov);
            cpu_governor_valid = !cpu_governor.empty();
        } else {
            cpu_governor.clear();
            cpu_governor_valid = false;
        }
    }
    if (!cpu_governor_valid)
        return std::nullopt;
    return cpu_governor;
}

std::optional<std::string> ProcessInfoProvider::get_power_profile_locked(
    std::chrono::steady_clock::time_point now) {
    if (last_power_profile_check.time_since_epoch().count() == 0 ||
        now - last_power_profile_check >= power_profile_ttl) {
        last_power_profile_check = now;
        power_profile_valid = false;
        power_profile.clear();

        sd_bus* sys_bus = nullptr;
        int r = sd_bus_open_system(&sys_bus);
        if (r >= 0) {
            sd_bus_set_method_call_timeout(sys_bus, 150'000);
            char* active = nullptr;
            sd_bus_error err = SD_BUS_ERROR_NULL;
            r = sd_bus_get_property_string(
                sys_bus,
                "net.hadess.PowerProfiles",
                "/net/hadess/PowerProfiles",
                "net.hadess.PowerProfiles",
                "ActiveProfile",
                &err,
                &active);
            sd_bus_error_free(&err);
            if (r >= 0 && active) {
                const std::string_view raw(active);
                if (raw == "power-saver")
                    power_profile = "Power Save";
                else if (raw == "balanced")
                    power_profile = "Balanced";
                else if (raw == "performance")
                    power_profile = "Performance";
                else
                    power_profile = std::string(raw);
                power_profile_valid = !power_profile.empty();
                std::free(active);
            }
            sd_bus_flush_close_unref(sys_bus);
        }
        power_profile_ttl = power_profile_valid
            ? std::chrono::milliseconds(2000)
            : std::chrono::milliseconds(10000);
    }
    if (!power_profile_valid)
        return std::nullopt;
    return power_profile;
}

std::string ProcessInfoProvider::resolve_wine_version_locked(const std::string& exe_path) {
    const std::string version_file = find_proton_version_file(exe_path);
    if (!version_file.empty()) {
        std::string content;
        if (read_file_small(version_file, content, 1024)) {
            const auto parsed = parse_proton_version_text(content);
            if (!parsed.empty())
                return parsed;
        }
    }

    const std::string exe_base = basename_any(exe_path);
    const std::string dir = dirname_posix(exe_path);
    std::string wine_bin = exe_path;
    if (exe_base == "wine64-preloader")
        wine_bin = dir.empty() ? "wine64" : (dir + "/wine64");
    else if (exe_base == "wine-preloader")
        wine_bin = dir.empty() ? "wine" : (dir + "/wine");

    if (auto it = wine_version_cache.find(wine_bin); it != wine_version_cache.end())
        return it->second;

    std::string ver = run_wine_version_binary(wine_bin);
    wine_version_cache.emplace(wine_bin, ver);
    return ver;
}

ClientStaticInfo& ProcessInfoProvider::ensure_client_locked(
    pid_t pid, std::chrono::steady_clock::time_point now) {
    auto it = clients.find(pid);
    if (it != clients.end()) {
        if (now - it->second.last_stat_check < std::chrono::milliseconds(250))
            return it->second;
        it->second.last_stat_check = now;
        std::string stat_line;
        if (read_file_small("/proc/" + std::to_string(pid) + "/stat", stat_line, 2048)) {
            if (auto st = parse_proc_stat_starttime(stat_line); st && *st == it->second.starttime)
                return it->second;
        }
        clients.erase(it);
    }

    ClientStaticInfo info;
    info.created_at = now;
    info.last_stat_check = now;

    const std::string proc_dir = "/proc/" + std::to_string(pid);
    std::string stat_line;
    if (read_file_small(proc_dir + "/stat", stat_line, 2048)) {
        if (auto st = parse_proc_stat_starttime(stat_line))
            info.starttime = *st;
    }

    info.exe_path = readlink_proc(proc_dir + "/exe");
    const std::string exe_base = basename_any(info.exe_path);

    std::string cmdline_raw;
    read_file_small(proc_dir + "/cmdline", cmdline_raw, 16384);
    const std::string wine_arg = find_wine_exe_arg(cmdline_raw);

    const std::string exe_lower = ascii_lower(exe_base);
    info.is_wine = (exe_lower == "wine-preloader" || exe_lower == "wine64-preloader") ||
                   ((exe_lower == "wine" || exe_lower == "wine64") && !wine_arg.empty());

    if (info.is_wine || info.exe_path.empty() || contains_ci(exe_base, "preloader")) {
        const std::string cwd = readlink_proc(proc_dir + "/cwd");
        if (!wine_arg.empty()) {
            info.client_exe = basename_any(wine_arg);
            if (!wine_arg.empty() && wine_arg.front() == '/')
                info.target_path = wine_arg;
            else if (!cwd.empty())
                info.target_path = cwd + "/" + info.client_exe;
        } else {
            std::string comm;
            read_file_small(proc_dir + "/comm", comm, 256);
            comm = trim_copy(comm);
            std::string match = find_comm_matching_file(cwd, comm);
            if (!match.empty()) {
                info.target_path = match;
                info.client_exe = basename_any(match);
            } else {
                info.client_exe = comm;
                if (!cwd.empty() && !comm.empty())
                    info.target_path = cwd + "/" + comm;
            }
        }
    } else {
        info.client_exe = exe_base;
        info.target_path = info.exe_path;
    }

    info.arch = detect_binary_arch_file(info.target_path);
    if (info.arch == "UNKNOWN" && !info.exe_path.empty() && info.exe_path != info.target_path &&
        !is_wine_binary_name(exe_base)) {
        info.arch = detect_binary_arch_file(info.exe_path);
    }

    if (info.is_wine) {
        std::string wv = resolve_wine_version_locked(info.exe_path);
        if (!wv.empty())
            info.wine_version = std::move(wv);
    }

    auto [inserted, _] = clients.emplace(pid, std::move(info));
    return inserted->second;
}

QueryResult ProcessInfoProvider::get(std::string_view key, pid_t pid) {
    std::lock_guard lock(m);
    const auto now = std::chrono::steady_clock::now();

    if (key == "KERNEL") {
        ensure_system_static_locked();
        return {true, kernel_release.empty() ? std::nullopt : std::optional<std::string>(kernel_release)};
    }
    if (key == "OS_NAME") {
        ensure_system_static_locked();
        return {true, os_name.empty() ? std::nullopt : std::optional<std::string>(os_name)};
    }
    if (key == "CPU_NAME") {
        ensure_system_static_locked();
        return {true, cpu_name.empty() ? std::nullopt : std::optional<std::string>(cpu_name)};
    }
    if (key == "DESKTOP_SESSION") {
        ensure_system_static_locked();
        return {true, std::optional<std::string>(desktop_session)};
    }
    if (key == "CPU_GOVERNOR") {
        return {true, get_cpu_governor_locked(now)};
    }
    if (key == "POWER_PROFILE") {
        return {true, get_power_profile_locked(now)};
    }

    if (key != "CLIENT_EXE" && key != "ARCH" && key != "WINE_VERSION" &&
        key != "WINESYNC" && key != "GAMEMODE" && key != "VKBASALT") {
        return {};
    }

    if (pid <= 0)
        return {true, std::nullopt};

    auto& client = ensure_client_locked(pid, now);

    if (key == "CLIENT_EXE")
        return {true, client.client_exe.empty() ? std::nullopt : std::optional<std::string>(client.client_exe)};

    if (key == "ARCH")
        return {true, client.arch.empty() ? std::nullopt : std::optional<std::string>(client.arch)};

    if (key == "WINE_VERSION")
        return {true, client.wine_version};

    if (key == "WINESYNC") {
        if (!client.is_wine)
            return {true, std::string("NONE")};
        if (!client.winesync_locked) {
            const auto retry_interval = (now - client.created_at < std::chrono::seconds(2))
                ? std::chrono::milliseconds(1000)
                : std::chrono::milliseconds(5000);
            if (client.last_winesync_check.time_since_epoch().count() == 0 ||
                now - client.last_winesync_check >= retry_interval) {
                client.last_winesync_check = now;
                client.winesync = scan_winesync_fds(pid);
                if (client.winesync != "NONE")
                    client.winesync_locked = true;
            }
        }
        return {true, client.winesync};
    }

    if (key == "GAMEMODE" || key == "VKBASALT") {
        const auto ttl = (client.gamemode && client.vkbasalt)
            ? std::chrono::milliseconds(5000)
            : std::chrono::milliseconds(2500);
        if (client.last_maps_check.time_since_epoch().count() == 0 ||
            now - client.last_maps_check >= ttl) {
            client.last_maps_check = now;
            scan_maps_features(pid, client.gamemode, client.vkbasalt);
        }
        if (key == "GAMEMODE")
            return {true, std::string(client.gamemode ? "ON" : "OFF")};
        return {true, std::string(client.vkbasalt ? "ON" : "OFF")};
    }

    return {};
}

void ProcessInfoProvider::prune_clients(const std::vector<pid_t>& active_pids) {
    std::lock_guard lock(m);
    for (auto it = clients.begin(); it != clients.end();) {
        if (std::find(active_pids.begin(), active_pids.end(), it->first) == active_pids.end())
            it = clients.erase(it);
        else
            ++it;
    }
}

void ProcessInfoProvider::invalidate_pid(pid_t pid) {
    std::lock_guard lock(m);
    clients.erase(pid);
}

} // namespace process_info
