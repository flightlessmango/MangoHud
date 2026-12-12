#include "overlay_params.h"
#include "overlay.h"
#include "keybinds.h"
#include "fps_metrics.h"
#include "logging.h"

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace {

bool approx(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

} // namespace

int main() {
    struct overlay_params params {};

    // 1. Defaults check
    parse_overlay_config(&params, "fps", false);
    assert(approx(params.background_alpha, 0.5f));
    assert(approx(params.alpha, 1.0f));
    assert(approx(params.sensor_background_alpha, -1.0f));
    assert(approx(params.sensor_font_size, 0.0f));
    assert(approx(params.sensor_group_font_size, 0.0f));
    assert(approx(params.sensor_header_font_size, 0.0f));
    assert(approx(params.graph_font_size, 0.0f));
    assert(approx(params.sensor_row_spacing, 2.0f));
    assert(approx(params.sensor_col_spacing, 12.0f));
    assert(approx(params.sensor_group_spacing, 6.0f));
    assert(params.sensor_header_mode == "group");
    assert(params.sensor_unit_mode == "label");
    assert(params.fps_display_mode == "classic");
    assert(params.enabled[OVERLAY_PARAM_ENABLED_text_outline] == true);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_text_shadow] == false);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_bottom_info_visible] == true);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_hud_dpi_scale] == false);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_frametime_axis] == false);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_reset_notification] == false);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_stats_paused] == false);
    assert(params.auto_width == true);
    assert(params.reset_stats.size() == 3); // Control_L+Shift_L+F12 default

    // 2. Completely transparent background + normal text opacity + text shadow + spacing + independent sensor font
    parse_overlay_config(&params,
        "legacy_layout=0,background_alpha=0.0,alpha=1.0,text_shadow=1,text_outline=0,"
        "text_outline_color=112233,text_outline_thickness=2.5,"
        "font_size=24,sensor_font_size=15,sensor_row_spacing=3.5,sensor_col_spacing=16,"
        "sensor_group_spacing=9",
        false);
    assert(approx(params.background_alpha, 0.0f));
    assert(approx(params.alpha, 1.0f));
    assert(approx(params.sensor_background_alpha, -1.0f));
    assert(params.enabled[OVERLAY_PARAM_ENABLED_text_shadow] == true);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_text_outline] == false);
    assert(approx(params.text_outline_thickness, 2.5f));
    assert(approx(params.font_size, 24.0f));
    assert(approx(params.sensor_font_size, 15.0f));
    assert(approx(params.sensor_row_spacing, 3.5f));
    assert(approx(params.sensor_col_spacing, 16.0f));
    assert(approx(params.sensor_group_spacing, 9.0f));

    // 3. Separate sensor_background_alpha & clamping boundaries
    parse_overlay_config(&params,
        "background_alpha=-0.5,alpha=1.7,sensor_background_alpha=0.65,"
        "sensor_font_size=3,sensor_row_spacing=100,sensor_col_spacing=0.5,sensor_group_spacing=99",
        false);
    assert(approx(params.background_alpha, 0.0f));
    assert(approx(params.alpha, 1.0f));
    assert(approx(params.sensor_background_alpha, 0.65f));
    assert(approx(params.sensor_font_size, 6.0f)); // clamped [6, 96]
    assert(approx(params.sensor_row_spacing, 32.0f)); // clamped [0, 32]
    assert(approx(params.sensor_col_spacing, 2.0f)); // clamped [2, 64]
    assert(approx(params.sensor_group_spacing, 48.0f)); // clamped [0, 48]

    // 4. Auto sensor_font_size (=0) & inherit sensor_background_alpha (=-1) & explicit width disables auto_width
    parse_overlay_config(&params,
        "sensor_font_size=0,sensor_background_alpha=-1,sensor_row_spacing=-5,width=420",
        false);
    assert(approx(params.sensor_font_size, 0.0f));
    assert(approx(params.sensor_background_alpha, -1.0f));
    assert(approx(params.sensor_row_spacing, 0.0f));
    assert(params.auto_width == false);
    assert(params.width == 420);

    // 5. Config file parsing (via MANGOHUD_CONFIGFILE)
    const std::filesystem::path tmp_cfg = std::filesystem::temp_directory_path() / "mangohud_test_overlay_params.conf";
    {
        std::ofstream ofs(tmp_cfg);
        ofs << "legacy_layout=0\n"
            << "background_alpha=0.0\n"
            << "sensor_background_alpha=0.4\n"
            << "alpha=0.9\n"
            << "text_shadow\n"
            << "text_outline=0\n"
            << "text_outline_color=ABCDEF\n"
            << "text_outline_thickness=1.75\n"
            << "sensor_font_size=14\n"
            << "sensor_row_spacing=4\n"
            << "sensor_col_spacing=14\n"
            << "sensor_group_spacing=8\n";
    }
    setenv("MANGOHUD_CONFIGFILE", tmp_cfg.c_str(), 1);
    parse_overlay_config(&params, nullptr, false);
    unsetenv("MANGOHUD_CONFIGFILE");
    std::filesystem::remove(tmp_cfg);

    assert(approx(params.background_alpha, 0.0f));
    assert(approx(params.sensor_background_alpha, 0.4f));
    assert(approx(params.alpha, 0.9f));
    assert(params.enabled[OVERLAY_PARAM_ENABLED_text_shadow] == true);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_text_outline] == false);
    assert(approx(params.text_outline_thickness, 1.75f));
    assert(approx(params.sensor_font_size, 14.0f));
    assert(approx(params.sensor_row_spacing, 4.0f));
    assert(approx(params.sensor_col_spacing, 14.0f));
    assert(approx(params.sensor_group_spacing, 8.0f));
    assert(params.enabled[OVERLAY_PARAM_ENABLED_show_sensors] == true);

    // 6. show_sensors=0, position, and friendly hotkey alias parsing
    parse_overlay_config(&params,
        "legacy_layout=0,show_sensors=0,position=bottom-right,"
        "reset_sensor_metrics=Ctrl+F8,reset_fps_metrics=Strg+F9,toggle_hud=Alt+Esc",
        false);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_show_sensors] == false);
    assert(params.position == LAYER_POSITION_BOTTOM_RIGHT);
    assert(params.reset_sensor_metrics.size() == 2);
    assert(params.reset_fps_metrics.size() == 2);
    assert(params.toggle_hud.size() == 2);

    // 7. Sec. 4-13 polish parameters, granular colors (including explicit FFFFFF), frametime graph params, and fps_display_mode
    parse_overlay_config(&params,
        "legacy_layout=0,font_scale=0.95,hud_dpi_scale=1,"
        "sensor_group_font_size=13.5,sensor_header_font_size=11.5,graph_font_size=12,"
        "sensor_header_mode=block,fps_display_mode=table,bottom_info_visible=0,"
        "frametime_width=320,frametime_height=64,frametime_line_width=2.25,frametime_bg_alpha=0.15,"
        "frametime_axis=1,frametime_scale_min=4.0,frametime_scale_max=33.3,frametime_samples=120,"
        "reset_notification=1,stats_paused=1,toggle_stats_pause=Ctrl+Shift+F11,reset_stats=Ctrl+Shift+F12,"
        "sensor_group_color=FFFFFF,sensor_label_color=D8E2EC,sensor_header_color=9AA5B1,"
        "sensor_cur_color=7CE88C,sensor_min_color=63B3ED,sensor_max_color=F6AD55,sensor_avg_color=E2E8F0,"
        "fps_value_color=7CE88C,frametime_value_color=63B3ED,status_color=FFD166,text_shadow_color=101010",
        false);
    assert(approx(params.font_scale, 0.95f));
    assert(params.enabled[OVERLAY_PARAM_ENABLED_hud_dpi_scale] == true);
    assert(approx(params.sensor_group_font_size, 13.5f));
    assert(approx(params.sensor_header_font_size, 11.5f));
    assert(approx(params.graph_font_size, 12.0f));
    assert(params.sensor_header_mode == "block");
    assert(params.fps_display_mode == "table");
    assert(params.enabled[OVERLAY_PARAM_ENABLED_bottom_info_visible] == false);
    assert(params.frametime_width == 320);
    assert(params.frametime_height == 64);
    assert(approx(params.frametime_line_width, 2.25f));
    assert(approx(params.frametime_bg_alpha, 0.15f));
    assert(params.enabled[OVERLAY_PARAM_ENABLED_frametime_axis] == true);
    assert(approx(params.frametime_scale_min, 4.0f));
    assert(approx(params.frametime_scale_max, 33.3f));
    assert(params.frametime_samples == 120);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_reset_notification] == true);
    assert(params.enabled[OVERLAY_PARAM_ENABLED_stats_paused] == true);
    assert(params.toggle_stats_pause.size() == 3);
    assert(params.reset_stats.size() == 3);
    assert(params.has_sensor_group_color == true);
    assert(params.has_sensor_label_color == true);
    assert(params.has_sensor_header_color == true);
    assert(params.has_sensor_cur_color == true);
    assert(params.has_sensor_min_color == true);
    assert(params.has_sensor_max_color == true);
    assert(params.has_sensor_avg_color == true);
    assert(params.has_fps_value_color == true);
    assert(params.has_frametime_value_color == true);
    assert(fpsmetrics != nullptr); // auto-initialized when fps_display_mode != classic

    // 8. frametime_samples / frametime_line_width clamping & sensor_header_mode / fps_display_mode fallback
    parse_overlay_config(&params,
        "sensor_header_mode=invalid,fps_display_mode=unknown,"
        "frametime_width=9999,frametime_height=9999,frametime_line_width=20,frametime_samples=5",
        false);
    assert(params.sensor_header_mode == "group");
    assert(params.fps_display_mode == "classic");
    assert(params.frametime_width == 2048);
    assert(params.frametime_height == 600);
    assert(approx(params.frametime_line_width, 6.0f));
    assert(params.frametime_samples == 20);
    assert(fpsmetrics == nullptr);

    // 9. Keybind modifier-group masks & runtime reset/pause/session timer checks
    assert(keybind_modifier_group_mask(0xFFE1) == (1u << 0)); // Shift_L
    assert(keybind_modifier_group_mask(0xFFE2) == (1u << 0)); // Shift_R
    assert(keybind_modifier_group_mask(0xFFE3) == (1u << 1)); // Control_L
    assert(keybind_modifier_group_mask(0xFFE9) == (1u << 2)); // Alt_L
    assert(keybind_modifier_group_mask(0xFFEB) == (1u << 3)); // Super_L
    assert(keybind_modifier_group_mask(0xFFC9) == 0u);        // F12
    const uint32_t shift_f12_mask = keybind_allowed_modifier_mask({0xFFE2, 0xFFC9});
    assert(shift_f12_mask == (1u << 0));
    assert((shift_f12_mask & keybind_modifier_group_mask(0xFFE3)) == 0u);

    parse_overlay_config(&params, "legacy_layout=0,fps_display_mode=table", false);
    frametime_data[0] = 16.0f;
    frametime_valid_count = 5;
    min_frametime = 8.0;
    max_frametime = 24.0;
    set_stats_paused(true);
    assert(HUDElements.stats_paused == true);
    assert(fpsmetrics && fpsmetrics->is_paused());
    const auto paused_elapsed_1 = HUDElements.get_session_elapsed();
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    const auto paused_elapsed_2 = HUDElements.get_session_elapsed();
    assert(paused_elapsed_1 == paused_elapsed_2);

    perform_full_stats_reset();
    assert(frametime_valid_count == 0);
    assert(frametime_data[0] == 0.0f);
    assert(min_frametime == 0.0 && max_frametime == 0.0);
    set_stats_paused(false);
    assert(HUDElements.stats_paused == false);

    // 10. sensor_unit_mode parsing & fallback
    parse_overlay_config(&params, "sensor_unit_mode=column", false);
    assert(params.sensor_unit_mode == "column");
    parse_overlay_config(&params, "sensor_unit_mode=value", false);
    assert(params.sensor_unit_mode == "value");
    parse_overlay_config(&params, "sensor_unit_mode=invalid", false);
    assert(params.sensor_unit_mode == "label");

    // 11. Font atlas regression: custom glyph_ranges + GetTexDataAsAlpha8() must never drop ASCII/Latin/✓ glyphs
    {
        ImGuiContext* ctx = ImGui::CreateContext();
        ImFontAtlas atlas;
        ImFont* f_small = nullptr;
        ImFont* f_text = nullptr;
        ImFont* f_sec = nullptr;
        ImFont* f_sensor = nullptr;
        ImFont* f_grp = nullptr;
        ImFont* f_hdr = nullptr;
        ImFont* f_graph = nullptr;
        parse_overlay_config(&params, "font_size=12,sensor_font_size=10,font_glyph_ranges=korean+latin_ext_a", false);
        create_fonts(&atlas, params, f_small, f_text, f_sec, f_sensor, &f_grp, &f_hdr, &f_graph);
        assert(atlas.TexDesiredFormat == ImTextureFormat_Alpha8);
        unsigned char* pixels = nullptr;
        int tex_w = 0, tex_h = 0, bpp = 0;
        atlas.GetTexDataAsAlpha8(&pixels, &tex_w, &tex_h, &bpp);
        assert(pixels != nullptr && tex_w > 0 && tex_h > 0 && bpp == 1);
        assert(atlas.Fonts.Size >= 4);
        ImFont* primary = atlas.Fonts[0];
        assert(primary != nullptr);
        ImFontBaked* baked = primary->GetFontBaked(primary->LegacySize);
        assert(baked != nullptr);
        for (ImWchar cp : {ImWchar('C'), ImWchar('P'), ImWchar('U'), ImWchar('0'), ImWchar('9'),
                           ImWchar('M'), ImWchar('H'), ImWchar('z'), ImWchar('/'), ImWchar('%'), ImWchar(0x00B0)}) {
            assert(baked->FindGlyphNoFallback(cp) != nullptr);
        }
        assert(f_small != nullptr && f_small->LegacySize >= 8.5f);
        ImGui::DestroyContext(ctx);
    }

    // 12. no_display resume guard: skipping update_hud_info refreshes last_present_time cleanly
    {
        parse_overlay_config(&params, "legacy_layout=0,fps_display_mode=table,no_display=1", false);
        swapchain_stats sw {};
        sw.last_present_time = 1000ULL;
        sw.last_fps_update = 1000ULL;
        sw.n_frames_since_update = 7;
        frametime_valid_count = 0;
        update_hud_info(sw, params, 0);
        assert(sw.last_present_time > 1000000ULL);
        assert(sw.last_fps_update == sw.last_present_time);
        assert(sw.n_frames_since_update == 0);
        assert(frametime_valid_count == 0);

        HUDElements.sw_stats = &sw;
        sw.fps = 123.0;
        frametime = 8.1f;
        fps = 123.0;
        perform_full_stats_reset();
        assert(sw.fps == 0.0);
        assert(frametime == 0.0f);
        assert(fps == 0.0);
        HUDElements.sw_stats = nullptr;
    }

    // 13. Frame-0 startup & multi-swapchain reset_seq guard prevent stale pre-reset frametime spikes
    {
        parse_overlay_config(&params,
            "legacy_layout=0,fps_display_mode=table,fps_sampling_period=10,"
            "fps_metrics=avg+min+max+0.01+0.001+ft_min+ft_max+ft_avg",
            false);
        perform_full_stats_reset();
        swapchain_stats sw1 {};
        swapchain_stats sw2 {};
        HUDElements.sw_stats = &sw1;

        // Frame 0 on fresh swapchains must not inject uptime or valid frametimes
        update_hud_info(sw1, params, 0);
        assert(frametime_valid_count == 0);
        assert(sw1.fps == 0.0);
        assert(min_frametime == 0.0 && max_frametime == 0.0);

        // Simulate stale pre-reset timestamp on secondary swapchain sw2
        sw2.last_present_time = 1000ULL;
        perform_full_stats_reset();
        assert(frametime_valid_count == 0);

        // First post-reset present on sw2 must synchronize reset_seq instead of recording (now - 1000ns)
        update_hud_info(sw2, params, 0);
        assert(frametime_valid_count == 0);
        assert(sw2.fps == 0.0);
        assert(min_frametime == 0.0 && max_frametime == 0.0);

        // Second post-reset present on sw2 records a valid normal frametime (~16ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        update_hud_info(sw2, params, 0);
        assert(frametime_valid_count == 1);
        assert(min_frametime > 5.0 && min_frametime < 500.0);
        assert(max_frametime >= min_frametime);
        for (int attempt = 0; attempt < 20 && fpsmetrics && fpsmetrics->get_summary().count == 0; ++attempt)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        assert(fpsmetrics != nullptr && fpsmetrics->get_summary().count == 1);

        perform_full_stats_reset();
        HUDElements.sw_stats = nullptr;
    }

    // 14. HudElements::convert_colors uniform inheritance vs granular overrides
    {
        ImGuiContext* ctx = ImGui::CreateContext();
        parse_overlay_config(&params, "legacy_layout=0,text_color=AABBCC", false);
        HUDElements.convert_colors(params);
        auto eq_col = [](const ImVec4& a, const ImVec4& b) {
            return approx(a.x, b.x, 1e-3f) && approx(a.y, b.y, 1e-3f) &&
                   approx(a.z, b.z, 1e-3f) && approx(a.w, b.w, 1e-3f);
        };
        assert(eq_col(HUDElements.colors.sensor_group, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.sensor_header, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.sensor_label, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.sensor_cur, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.sensor_min, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.sensor_max, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.sensor_avg, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.fps_value, HUDElements.colors.text));
        assert(eq_col(HUDElements.colors.frametime_value, HUDElements.colors.text));

        parse_overlay_config(&params,
            "legacy_layout=0,text_color=FFFFFF,sensor_group_color=FFAA44,sensor_header_color=9AA8B8,"
            "sensor_cur_color=112233,fps_value_color=7CE88C,frametime_value_color=64D2FF,status_color=FFD166,"
            "text_outline_color=010203,text_shadow_color=112233",
            false);
        HUDElements.convert_colors(params);
        assert(!eq_col(HUDElements.colors.sensor_group, HUDElements.colors.text));
        assert(!eq_col(HUDElements.colors.sensor_header, HUDElements.colors.text));
        assert(!eq_col(HUDElements.colors.sensor_cur, HUDElements.colors.text));
        assert(!eq_col(HUDElements.colors.fps_value, HUDElements.colors.text));
        assert(!eq_col(HUDElements.colors.frametime_value, HUDElements.colors.text));
        ImGui::DestroyContext(ctx);
    }

    return 0;
}
