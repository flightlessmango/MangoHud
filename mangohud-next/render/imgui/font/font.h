#pragma once
#include <imgui.h>
#include <string>
#include <string_view>
#include <unordered_map>

class Font {
public:
    Font();
    ImFont* get(std::string_view path = {});

private:
    ImFont* default_font = nullptr;
    std::unordered_map<std::string, ImFont*> faces;
    ImFont* load(const std::string& path);
};
