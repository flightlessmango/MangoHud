#pragma once

#include <map>
#include <optional>
#include <string>
#include <sys/types.h>

struct RamInfo {
    float total = 0.f;
    float used = 0.f;
    float swap_used = 0.f;
    bool has_total = false;
    bool has_used = false;
    bool has_swap_used = false;
    std::optional<float> temp_c;
};

RamInfo get_ram_snapshot();
std::map<std::string, float> get_ram_info();
std::map<std::string, float> get_process_memory(pid_t pid);
