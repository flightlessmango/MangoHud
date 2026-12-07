#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <unordered_map>
#include <vector>

namespace process_info {

struct QueryResult {
    bool handled = false;
    std::optional<std::string> value;
};

struct ClientStaticInfo {
    uint64_t starttime = 0;
    bool is_wine = false;
    std::string exe_path;
    std::string client_exe;
    std::string target_path;
    std::string arch;
    std::optional<std::string> wine_version;

    bool winesync_locked = false;
    std::string winesync = "NONE";
    std::chrono::steady_clock::time_point created_at{};
    std::chrono::steady_clock::time_point last_winesync_check{};

    bool gamemode = false;
    bool vkbasalt = false;
    std::chrono::steady_clock::time_point last_maps_check{};
    std::chrono::steady_clock::time_point last_stat_check{};
};

std::optional<uint64_t> parse_proc_stat_starttime(std::string_view stat_line);
std::string detect_binary_arch_from_bytes(std::span<const uint8_t> bytes);
std::string detect_binary_arch_file(const std::string& path);
std::string parse_os_release_pretty_name(std::string_view content);
std::string clean_cpu_model_name(std::string_view raw);
std::string parse_proton_version_text(std::string_view content);
std::optional<std::string_view> classify_winesync_link(std::string_view target);

class ProcessInfoProvider {
public:
    QueryResult get(std::string_view key, pid_t pid);
    void prune_clients(const std::vector<pid_t>& active_pids);
    void invalidate_pid(pid_t pid);

private:
    std::mutex m;

    bool static_system_loaded = false;
    std::string kernel_release;
    std::string os_name;
    std::string cpu_name;
    std::string desktop_session;

    std::string cpu_governor;
    bool cpu_governor_valid = false;
    std::chrono::steady_clock::time_point last_governor_check{};

    std::string power_profile;
    bool power_profile_valid = false;
    std::chrono::steady_clock::time_point last_power_profile_check{};
    std::chrono::milliseconds power_profile_ttl{2000};

    std::unordered_map<std::string, std::string> wine_version_cache;
    std::unordered_map<pid_t, ClientStaticInfo> clients;

    void ensure_system_static_locked();
    std::optional<std::string> get_cpu_governor_locked(std::chrono::steady_clock::time_point now);
    std::optional<std::string> get_power_profile_locked(std::chrono::steady_clock::time_point now);
    ClientStaticInfo& ensure_client_locked(pid_t pid, std::chrono::steady_clock::time_point now);
    std::string resolve_wine_version_locked(const std::string& exe_path);
};

} // namespace process_info
