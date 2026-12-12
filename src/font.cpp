#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <utility>
#include "overlay.h"
#include "file_utils.h"
#include "font_default.h"
#include "IconsForkAwesome.h"
#include "forkawesome.h"

void create_fonts(ImFontAtlas* font_atlas, const overlay_params& params,
                  ImFont*& small_font, ImFont*& text_font, ImFont*& secondary_font, ImFont*& sensor_font,
                  ImFont** sensor_group_font, ImFont** sensor_header_font, ImFont** graph_font)
{
   auto& io = ImGui::GetIO();
   if (!font_atlas)
        font_atlas = io.Fonts;
   font_atlas->Clear();

   ImGui::GetIO().FontGlobalScale = params.font_scale; // set here too so ImGui::CalcTextSize is correct
   float font_size = params.font_size;
   if (font_size < FLT_EPSILON)
      font_size = 24;

   float font_size_text = params.font_size_text;
   if (font_size_text < FLT_EPSILON)
      font_size_text = font_size;

   float font_size_secondary = params.font_size_secondary;
   if (font_size_secondary > font_size || font_size_secondary < FLT_EPSILON)
      font_size_secondary = font_size;

   float font_size_small = std::max(font_size * 0.55f, std::min(font_size, 8.5f));

   float font_size_sensor = params.sensor_font_size;
   if (font_size_sensor < FLT_EPSILON)
      font_size_sensor = font_size_secondary;

   float font_size_sensor_group = params.sensor_group_font_size;
   if (font_size_sensor_group < FLT_EPSILON)
      font_size_sensor_group = font_size_sensor;

   float font_size_sensor_header = params.sensor_header_font_size;
   if (font_size_sensor_header < FLT_EPSILON)
      font_size_sensor_header = font_size_sensor;

   float font_size_graph = params.graph_font_size;
   if (font_size_graph < FLT_EPSILON)
      font_size_graph = params.no_small_font ? font_size : std::max(font_size * 0.55f, std::min(font_size, 9.0f));

   static const ImWchar default_range[] =
   {
      0x0020, 0x00FF, // Basic Latin + Latin Supplement
      0x2018, 0x201F, // Bunch of quotation marks
      0x2713, 0x2713, // Check mark
      0,
   };
   // Load Icon file and merge to existing font
   ImFontConfig config;
   config.MergeMode = true;
   // ImGui changed OversampleH default to 2, but it appears to sometimes cause
   // crashing issues in 32bit applications.
   config.OversampleH = 1;
   config.OversampleV = 1;
   config.PixelSnapH = true;
   static const ImWchar icon_ranges[] = { ICON_MIN_FK, ICON_MAX_FK, 0 };

   // Persist custom glyph ranges per atlas because ImGui retains the raw GlyphRanges
   // pointer across subsequent GetTexDataAsAlpha8() / format rebuilds.
   static std::mutex s_glyph_ranges_mtx;
   static std::unordered_map<ImFontAtlas*, std::vector<ImWchar>> s_atlas_glyph_ranges;

   const ImWchar* primary_range = default_range;
   if (params.font_glyph_ranges != 0) {
      ImVector<ImWchar> tmp_ranges;
      ImFontGlyphRangesBuilder builder;
      builder.AddRanges(default_range);
      builder.AddRanges(font_atlas->GetGlyphRangesDefault());
      if (params.font_glyph_ranges & FG_KOREAN)
         builder.AddRanges(font_atlas->GetGlyphRangesKorean());
      if (params.font_glyph_ranges & FG_CHINESE_FULL)
         builder.AddRanges(font_atlas->GetGlyphRangesChineseFull());
      if (params.font_glyph_ranges & FG_CHINESE_SIMPLIFIED)
         builder.AddRanges(font_atlas->GetGlyphRangesChineseSimplifiedCommon());
      if (params.font_glyph_ranges & FG_JAPANESE)
         builder.AddRanges(font_atlas->GetGlyphRangesJapanese()); // Not exactly Shift JIS compatible?
      if (params.font_glyph_ranges & FG_CYRILLIC)
         builder.AddRanges(font_atlas->GetGlyphRangesCyrillic());
      if (params.font_glyph_ranges & FG_THAI)
         builder.AddRanges(font_atlas->GetGlyphRangesThai());
      if (params.font_glyph_ranges & FG_VIETNAMESE)
         builder.AddRanges(font_atlas->GetGlyphRangesVietnamese());
      if (params.font_glyph_ranges & FG_LATIN_EXT_A) {
         constexpr ImWchar latin_ext_a[] { 0x0100, 0x017F, 0 };
         builder.AddRanges(latin_ext_a);
      }
      if (params.font_glyph_ranges & FG_LATIN_EXT_B) {
         constexpr ImWchar latin_ext_b[] { 0x0180, 0x024F, 0 };
         builder.AddRanges(latin_ext_b);
      }
      builder.BuildRanges(&tmp_ranges);
      std::lock_guard<std::mutex> lk(s_glyph_ranges_mtx);
      auto& stored = s_atlas_glyph_ranges[font_atlas];
      stored.assign(tmp_ranges.Data, tmp_ranges.Data + tmp_ranges.Size);
      if (!stored.empty())
         primary_range = stored.data();
   }

   bool same_font = (params.font_file == params.font_file_text || params.font_file_text.empty());
   bool text_same_size = (font_size == font_size_text);
   const bool use_custom_file = !params.font_file.empty() && file_exists(params.font_file);
   const char* ttf_compressed_base85 = use_custom_file ? nullptr : GetDefaultCompressedFontDataTTFBase85();

   std::vector<std::pair<float, ImFont*>> built_fonts;
   auto get_or_build_font = [&](float sz, const ImWchar* range) -> ImFont* {
      for (const auto& entry : built_fonts) {
         if (std::fabs(entry.first - sz) < 0.05f && range == default_range)
            return entry.second;
      }
      ImFont* f = use_custom_file
         ? font_atlas->AddFontFromFileTTF(params.font_file.c_str(), sz, nullptr, range)
         : font_atlas->AddFontFromMemoryCompressedBase85TTF(ttf_compressed_base85, sz, nullptr, range);
      font_atlas->AddFontFromMemoryCompressedBase85TTF(forkawesome_compressed_data_base85, sz, &config, icon_ranges);
      if (range == default_range)
         built_fonts.emplace_back(sz, f);
      return f;
   };

   ImFont* primary_font = get_or_build_font(font_size, same_font && text_same_size ? primary_range : default_range);
   small_font = params.no_small_font ? primary_font : get_or_build_font(font_size_small, default_range);
   secondary_font = get_or_build_font(font_size_secondary, default_range);
   sensor_font = get_or_build_font(font_size_sensor, default_range);

   ImFont* grp_font = get_or_build_font(font_size_sensor_group, default_range);
   ImFont* hdr_font = get_or_build_font(font_size_sensor_header, default_range);
   ImFont* grph_font = get_or_build_font(font_size_graph, default_range);
   if (sensor_group_font)
      *sensor_group_font = grp_font;
   if (sensor_header_font)
      *sensor_header_font = hdr_font;
   if (graph_font)
      *graph_font = grph_font;

   auto font_file_text = params.font_file_text;
   if (font_file_text.empty())
      font_file_text = params.font_file;

   if ((!same_font || !text_same_size) && file_exists(font_file_text))
      text_font = font_atlas->AddFontFromFileTTF(font_file_text.c_str(), font_size_text, nullptr, primary_range);
   else
      text_font = font_atlas->Fonts[0];

   font_atlas->TexDesiredFormat = ImTextureFormat_Alpha8;
   font_atlas->Build();
}
