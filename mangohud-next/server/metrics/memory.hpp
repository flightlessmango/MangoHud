#pragma once

#include <optional>

std::map<std::string, float> get_ram_info();
std::optional<int> get_ram_temp();
std::map<std::string, float> get_process_memory(pid_t pid);
