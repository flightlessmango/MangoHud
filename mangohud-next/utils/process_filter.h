#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace mangohud_filter {

struct FilterOptions {
    std::vector<std::string> blacklist;
    std::vector<std::string> allowlist;
    bool allowlist_only = false;
    bool desktop_blacklist = true;
};

struct ProcessIdentity {
    std::string proc_name;
    std::string host_exe;
    std::string exe_path;
    bool is_wine = false;
    std::vector<std::string> cmdline_args;
    std::vector<std::string> loaded_sonames;
};

struct FilterDecision {
    bool disabled = false;
    bool allowlisted = false;
    std::string reason;
};

ProcessIdentity collect_self_identity();
FilterOptions load_yaml_filter_options(const std::string& yaml_path);
std::string default_yaml_config_path();

bool matches_pattern_list(const ProcessIdentity& id, const std::vector<std::string>& patterns);
bool matches_default_blacklist(std::string_view name);
bool is_engine_blacklisted(std::string_view engine_name);

FilterDecision evaluate_process_filter(const ProcessIdentity& id, const FilterOptions& opts, bool check_env = false);
bool is_process_allowlisted_local();

} // namespace mangohud_filter
