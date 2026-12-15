#pragma once

#include <memory>
#include <optional>
#include <string_view>
#include <vector>
#include "imgui_internal.h"
#include "../../server/common/table_structs.h"

class Font;

inline constexpr float hud_outline = 1.5f;

struct HudText {
    std::string_view text;
    ImFont* font = nullptr;
    float font_size = 0.0f;
    ImVec2 pos{};
    ImVec4 color{};
};

struct HudLayout;

struct HudCellLayout {
    const Cell* cell = nullptr;
    ImRect bounds{0, 0, 0, 0};
    ImRect content{0, 0, 0, 0};
    std::vector<HudText> text;
    ImRect progress{0, 0, 0, 0};
    std::optional<ImRect> separator;
    std::optional<HudText> separator_text;
    std::unique_ptr<HudLayout> nested;
};

struct HudGraphLayout {
    const GraphCell* graph = nullptr;
    ImRect bounds{0, 0, 0, 0};
};

struct HudRowLayout {
    ImRect bounds{0, 0, 0, 0};
    std::vector<HudCellLayout> cells;
    std::optional<HudGraphLayout> graph;
};

struct HudLayout {
    ImVec2 size{};
    ImVec2 font_extent{};
    std::vector<HudRowLayout> rows;
    bool debug = false;
    bool trim_background = false;
};

const CellStyle& hud_cell_style(const Cell& cell);
HudLayout layout_hud(const hudTable& table, Font& fonts, std::string_view inherited_font = {});
