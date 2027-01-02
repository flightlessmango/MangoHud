#pragma once

#include <map>
#include <optional>
#include <string>

struct RamInfo {
    float total = 0.0f;
    float used = 0.0f;
    float swap_used = 0.0f;
};

RamInfo get_ram_info();
std::optional<int> get_ram_temp();
std::map<std::string, float> get_process_memory(pid_t pid);
