#include "font.h"
#include "font_default.h"
#include "IconsForkAwesome.h"
#include "forkawesome.h"
#include "distro_icons.h"
#include <spdlog/spdlog.h>

Font::Font() {
    default_font = load({});
}

ImFont* Font::get(std::string_view path) {
    if (path.empty() || path == "default")
        return default_font;
    const std::string key(path);
    if (const auto it = faces.find(key); it != faces.end())
        return it->second;
    auto* font = load(key);
    faces.emplace(key, font);
    return font;
}

ImFont* Font::load(const std::string& path) {
    auto* atlas = ImGui::GetIO().Fonts;
    constexpr float reference_size = 24.0f;
    static const ImWchar fk_ranges[] = {ICON_MIN_FK, ICON_MAX_FK, 0};
        static const ImWchar distro_ranges[] = {0xe000, 0xe085, 0};
        static const ImWchar exclude_ranges[] = {
            0xe000, 0xe085,
            ICON_MIN_FK, ICON_MAX_FK,
            0
        };
    ImFontConfig config{};
    config.Flags |= ImFontFlags_NoLoadError;
    config.GlyphExcludeRanges = exclude_ranges;
    auto* font = path.empty()
        ? atlas->AddFontFromMemoryCompressedBase85TTF(
              GetDefaultCompressedFontDataTTFBase85(), reference_size)
        : atlas->AddFontFromFileTTF(path.c_str(), reference_size, &config);
    if (!font) {
        SPDLOG_ERROR("failed to load font '{}'; using default", path);
        return default_font ? default_font : atlas->AddFontDefault();
    }

    ImFontConfig merge_config = {};
    merge_config.MergeMode = true;
    merge_config.GlyphMinAdvanceX = 13.0f;
    atlas->AddFontFromMemoryCompressedBase85TTF(
        forkawesome_compressed_data_base85, reference_size, &merge_config, fk_ranges);

    atlas->AddFontFromMemoryCompressedTTF(distro_icons_compressed_data,
                                        distro_icons_compressed_size, reference_size,
                                        &merge_config, distro_ranges);
    return font;
}
