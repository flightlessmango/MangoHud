#include <spdlog/spdlog.h>
#include <algorithm>
#include <functional>
#include <sstream>
#include <cmath>
#include <map>
#include "overlay.h"
#include "overlay_params.h"
#include "hud_elements.h"
#include "logging.h"
#include "battery.h"
#include "device.h"
#include "cpu.h"
#include "gpu.h"
#include "memory.h"
#include "iostats.h"
#include "mesa/util/macros.h"
#include "string_utils.h"
#include "app/mangoapp.h"
#include <IconsForkAwesome.h>
#include "version.h"
#include "blacklist.h"
#ifdef __linux__
#include "implot.h"
#include "sensor_catalog.h"
#endif
#include "amdgpu.h"
#include "fps_metrics.h"
#include "fex.h"
#include "ftrace.h"
#include "winesync.h"
#include "fps_limiter.h"

#define CHAR_CELSIUS    "\xe2\x84\x83"
#define CHAR_FAHRENHEIT "\xe2\x84\x89"

using namespace std;

template<typename T, typename R = float>
R format_units(T value, const char*& unit)
{
    static const char* const units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB", "ZiB"};
    size_t u = 0;
    R out_value = value;
    while (out_value > 1023 && u < ARRAY_SIZE(units)) {
        out_value /= 1024;
        ++u;
    }
    unit = units[u];
    return out_value;
}

static std::string format_fps_value(double val, bool with_unit = false)
{
    if (!std::isfinite(val) || val <= 0.0)
        return "N/A";
    std::string num;
    if (val < 0.05)
        num = fmt::format("{:.2f}", val);
    else if (val < 1.0)
        num = fmt::format("{:.1f}", val);
    else
        num = fmt::format("{:.0f}", val);
    return with_unit ? (num + " FPS") : num;
}

void HudElements::convert_colors(const struct overlay_params& params)
{
    HUDElements.colors.update = false;
    auto convert = [&params](unsigned color) -> ImVec4 {
        ImVec4 fc = ImGui::ColorConvertU32ToFloat4(color);
        fc.w = params.alpha;
        return fc;
    };

    HUDElements.colors.cpu = convert(params.cpu_color);
    HUDElements.colors.gpu = convert(params.gpu_color);
    HUDElements.colors.vram = convert(params.vram_color);
    HUDElements.colors.ram = convert(params.ram_color);
    HUDElements.colors.engine = convert(params.engine_color);
    HUDElements.colors.io = convert(params.io_color);
    HUDElements.colors.frametime = convert(params.frametime_color);
    HUDElements.colors.background = convert(params.background_color);
    HUDElements.colors.text = convert(params.text_color);
    HUDElements.colors.media_player = convert(params.media_player_color);
    HUDElements.colors.wine = convert(params.wine_color);
    HUDElements.colors.horizontal_separator = convert(params.horizontal_separator_color);
    HUDElements.colors.battery = convert(params.battery_color);
    HUDElements.colors.gpu_load_low = convert(params.gpu_load_color[0]);
    HUDElements.colors.gpu_load_med = convert(params.gpu_load_color[1]);
    HUDElements.colors.gpu_load_high = convert(params.gpu_load_color[2]);
    HUDElements.colors.cpu_load_low = convert(params.cpu_load_color[0]);
    HUDElements.colors.cpu_load_med = convert(params.cpu_load_color[1]);
    HUDElements.colors.cpu_load_high = convert(params.cpu_load_color[2]);
    HUDElements.colors.fps_value_low = convert(params.fps_color[0]);
    HUDElements.colors.fps_value_med = convert(params.fps_color[1]);
    HUDElements.colors.fps_value_high = convert(params.fps_color[2]);
    HUDElements.colors.text_outline = convert(params.text_outline_color);
    HUDElements.colors.network = convert(params.network_color);
    HUDElements.colors.sensor_group = convert(params.has_sensor_group_color ? params.sensor_group_color : params.text_color);
    HUDElements.colors.sensor_label = convert(params.has_sensor_label_color ? params.sensor_label_color : params.text_color);
    HUDElements.colors.sensor_header = convert(params.has_sensor_header_color ? params.sensor_header_color : params.text_color);
    HUDElements.colors.sensor_cur = convert(params.has_sensor_cur_color ? params.sensor_cur_color : params.text_color);
    HUDElements.colors.sensor_min = convert(params.has_sensor_min_color ? params.sensor_min_color : params.text_color);
    HUDElements.colors.sensor_max = convert(params.has_sensor_max_color ? params.sensor_max_color : params.text_color);
    HUDElements.colors.sensor_avg = convert(params.has_sensor_avg_color ? params.sensor_avg_color : params.text_color);
    HUDElements.colors.fps_value = convert(params.has_fps_value_color ? params.fps_value_color : params.text_color);
    HUDElements.colors.frametime_value = convert(params.has_frametime_value_color ? params.frametime_value_color : params.text_color);
    HUDElements.colors.status = convert(params.status_color);
    HUDElements.colors.text_shadow = convert(params.text_shadow_color);

    ImGuiStyle& style = ImGui::GetStyle();
    style.Colors[ImGuiCol_PlotLines] = convert(params.frametime_color);
    style.Colors[ImGuiCol_PlotHistogram] = convert(params.frametime_color);
    ImVec4 win_bg = convert(params.background_color);
    win_bg.w = std::clamp(params.background_alpha, 0.0f, 1.0f);
    style.Colors[ImGuiCol_WindowBg]  = win_bg;
    style.Colors[ImGuiCol_ChildBg]   = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_FrameBg]   = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_Border]    = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_TableHeaderBg]    = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_TableRowBg]       = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_TableRowBgAlt]    = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_TableBorderStrong]= ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_TableBorderLight] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    style.Colors[ImGuiCol_Text] = convert(params.text_color);
    style.CellPadding.y = params.cellpadding_y * real_font_size.y;
    style.WindowRounding = params.round_corners;
    style.AntiAliasedLines = false;
}

void HudElements::reset_session_timer()
{
    const auto now = std::chrono::steady_clock::now();
    overlay_start = now;
    session_segment_start = now;
    session_active_elapsed = std::chrono::nanoseconds{0};
}

std::chrono::nanoseconds HudElements::get_session_elapsed() const
{
    auto total = session_active_elapsed;
    if (!stats_paused)
        total += (std::chrono::steady_clock::now() - session_segment_start);
    return total;
}

void HudElements::set_stats_paused_state(bool paused)
{
    if (stats_paused == paused)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (paused) {
        session_active_elapsed += (now - session_segment_start);
        stats_paused = true;
    } else {
        session_segment_start = now;
        stats_paused = false;
    }
}

void HudElements::TextColored(ImVec4 col, const char *fmt, ...){
    auto textColor = ImGui::ColorConvertFloat4ToU32(col);
    char buffer[128] {};

    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    RenderOutlinedText(buffer, textColor);
}

int HudElements::convert_to_fahrenheit(int celsius){
    int fahrenheit = (celsius * 9 / 5) + 32;
    return fahrenheit;
}

static void ImguiNextColumnFirstItem()
{
    ImGui::TableNextColumn();
    HUDElements.table_columns_count += 1;
}
/**
* Go to next column or second column on new row
*/
static void ImguiNextColumnOrNewRow(int column = -1)
{
    if (column > -1 && column < ImGui::TableGetColumnCount())
        ImGui::TableSetColumnIndex(column);
    else
    {
        ImGui::TableNextColumn();
        HUDElements.table_columns_count += 1;
        if (ImGui::TableGetColumnIndex() == 0 && ImGui::TableGetColumnCount() > 1) {
            ImGui::TableNextColumn();
            HUDElements.table_columns_count += 1;
        }
    }
}

static bool ImGuiTextOverflow(const char* text) {
    return ImGui::CalcTextSize(text).x > ImGui::CalcItemWidth() + HUDElements.ralign_width / 2;
}

static float classic_content_width() {
    float w = ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x;
    if (HUDElements.params &&
        !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
        (HUDElements.params->sensor_layout == "table" ||
         HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_sensor_table] ||
         HUDElements.params->fps_display_mode != "classic") &&
        HUDElements.params->classic_width > 0 &&
        HUDElements.params->classic_width < HUDElements.params->width) {
        const float cw = static_cast<float>(HUDElements.params->classic_width) * HUDElements.dpi_scale - ImGui::GetStyle().WindowPadding.x * 2.0f;
        if (cw > 0.0f)
            w = std::min(w, cw);
    }
    return w;
}
// This function is only used in battery and battery is not used in windows builds
// Battery should probably be reworked to not use this func since nothing else needs it
#ifdef __linux__
static void ImGuiTableSetColumnIndex(int column)
{
    ImGui::TableSetColumnIndex(std::max(0, std::min(column, ImGui::TableGetColumnCount() - 1)));
}
#endif

void HudElements::time(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_time]){
        if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
            !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact] &&
            !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_time_no_label]){
            ImguiNextColumnFirstItem();
            HUDElements.TextColored(HUDElements.colors.text, "Time");
            ImguiNextColumnOrNewRow();
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", HUDElements.sw_stats->time.c_str());
        } else {
            ImguiNextColumnFirstItem();
            HUDElements.TextColored(HUDElements.colors.text, "%s", HUDElements.sw_stats->time.c_str());
        }
    }
}

void HudElements::version(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_version]){
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.text, "%s", MANGOHUD_VERSION);
    }
}

void HudElements::gpu_stats(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_stats] && gpus){
        for (auto& gpu : gpus->selected_gpus()) {
            ImguiNextColumnFirstItem();
            HUDElements.TextColored(HUDElements.colors.gpu, "%s", gpu->gpu_text().c_str());

            ImguiNextColumnOrNewRow();
            auto text_color = HUDElements.colors.text;
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_load_change]){
                struct LOAD_DATA gpu_data = {
                    HUDElements.colors.gpu_load_low,
                    HUDElements.colors.gpu_load_med,
                    HUDElements.colors.gpu_load_high,
                    HUDElements.params->gpu_load_value[0],
                    HUDElements.params->gpu_load_value[1]
                };

                auto load_color = change_on_load_temp(gpu_data, gpu->metrics.load);
                right_aligned_text(load_color, HUDElements.ralign_width, "%i", gpu->metrics.load);
                ImGui::SameLine(0, 1.0f);
                HUDElements.TextColored(load_color,"%%");
            }
            else {
                right_aligned_text(text_color, HUDElements.ralign_width, "%i", gpu->metrics.load);
                ImGui::SameLine(0, 1.0f);
                HUDElements.TextColored(text_color,"%%");
                // ImGui::SameLine(150);
                // ImGui::Text("%s", "%");
            }

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_temp]){
                ImguiNextColumnOrNewRow();
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                    right_aligned_text(text_color, HUDElements.ralign_width, "%i", HUDElements.convert_to_fahrenheit(gpu->metrics.temp));
                else
                    right_aligned_text(text_color, HUDElements.ralign_width, "%i", gpu->metrics.temp);
                ImGui::SameLine(0, 1.0f);
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact])
                    HUDElements.TextColored(HUDElements.colors.text, "°");
                else
                    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                        HUDElements.TextColored(HUDElements.colors.text, "°F");
                    else
                        HUDElements.TextColored(HUDElements.colors.text, "°C");
            }

            if (gpu->metrics.junction_temp > -1 && HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_junction_temp]) {
                ImguiNextColumnOrNewRow();
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                    right_aligned_text(text_color, HUDElements.ralign_width, "%i", HUDElements.convert_to_fahrenheit(gpu->metrics.junction_temp));
                else
                    right_aligned_text(text_color, HUDElements.ralign_width, "%i", gpu->metrics.junction_temp);
                ImGui::SameLine(0, 1.0f);
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                    HUDElements.TextColored(HUDElements.colors.text, "°F");
                else
                    HUDElements.TextColored(HUDElements.colors.text, "°C");
                ImGui::SameLine(0, 1.0f);
                ImGui::PushFont(HUDElements.sw_stats->font_small);
                HUDElements.TextColored(HUDElements.colors.text, "Jnc");
                ImGui::PopFont();
            }

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_fan] && !gpu->is_apu() && gpu->metrics.fan_speed > -1){
                ImguiNextColumnOrNewRow();
                right_aligned_text(text_color, HUDElements.ralign_width, "%i", gpu->metrics.fan_speed);
                ImGui::SameLine(0, 1.0f);
                if (gpu->metrics.fan_rpm) {
                    ImGui::PushFont(HUDElements.sw_stats->font_small);
                    HUDElements.TextColored(HUDElements.colors.text, "RPM");
                } else {
                    HUDElements.TextColored(HUDElements.colors.text, "%%");
                    ImGui::PushFont(HUDElements.sw_stats->font_small);
                    ImGui::SameLine(0, 1.0f);
                    HUDElements.TextColored(HUDElements.colors.text, "FAN");
                }
                ImGui::PopFont();
            }

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_core_clock]){
                ImguiNextColumnOrNewRow();
                right_aligned_text(text_color, HUDElements.ralign_width, "%i", gpu->metrics.CoreClock);
                ImGui::SameLine(0, 1.0f);
                ImGui::PushFont(HUDElements.sw_stats->font_small);
                HUDElements.TextColored(HUDElements.colors.text, "MHz");
                ImGui::PopFont();
            }

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_power]) {
                ImguiNextColumnOrNewRow();
                char str[16];
                snprintf(str, sizeof(str), "%.1f", gpu->metrics.powerUsage);
                if (strlen(str) > 4)
                    right_aligned_text(text_color, HUDElements.ralign_width, "%.0f", gpu->metrics.powerUsage);
                else
                    right_aligned_text(text_color, HUDElements.ralign_width, "%.1f", gpu->metrics.powerUsage);
                ImGui::SameLine(0, 1.0f);
                ImGui::PushFont(HUDElements.sw_stats->font_small);
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_power_limit])
                    HUDElements.TextColored(HUDElements.colors.text, "/%.0fW", gpu->metrics.powerLimit);
                else
                    HUDElements.TextColored(HUDElements.colors.text, "W");
                ImGui::PopFont();
            }

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_efficiency]) {
                ImguiNextColumnOrNewRow();
                float efficiency;
                const char* efficiency_unit;
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_flip_efficiency]) {
                    efficiency=gpu->metrics.powerUsage/HUDElements.sw_stats->fps;
                    efficiency_unit="J/F";
                } else {
                    efficiency=HUDElements.sw_stats->fps/gpu->metrics.powerUsage;
                    efficiency_unit="F/J";
                }
                right_aligned_text(text_color, HUDElements.ralign_width, "%.2f", efficiency);
                ImGui::SameLine(0, 1.0f);
                ImGui::PushFont(HUDElements.sw_stats->font_small);
                HUDElements.TextColored(HUDElements.colors.text, efficiency_unit);
                ImGui::PopFont();
            }

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_voltage]) {
                ImguiNextColumnOrNewRow();
                right_aligned_text(text_color, HUDElements.ralign_width, "%i", gpu->metrics.voltage);
                ImGui::SameLine(0, 1.0f);
                ImGui::PushFont(HUDElements.sw_stats->font_small);
                HUDElements.TextColored(HUDElements.colors.text, "mV");
                ImGui::PopFont();
            }
            if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
                ImGui::TableNextRow();
        }
    }
}

void HudElements::cpu_stats(){
    if(HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_stats]){
        ImguiNextColumnFirstItem();
        const char* cpu_text;
        if (HUDElements.params->cpu_text.empty())
            cpu_text = "CPU";
        else
            cpu_text = HUDElements.params->cpu_text.c_str();

        HUDElements.TextColored(HUDElements.colors.cpu, "%s", cpu_text);
        ImguiNextColumnOrNewRow();
        auto text_color = HUDElements.colors.text;
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_load_change]){
            int cpu_load_percent = int(cpuStats.GetCPUDataTotal().percent);
            struct LOAD_DATA cpu_data = {
                HUDElements.colors.cpu_load_low,
                HUDElements.colors.cpu_load_med,
                HUDElements.colors.cpu_load_high,
                HUDElements.params->cpu_load_value[0],
                HUDElements.params->cpu_load_value[1]
            };

            auto load_color = change_on_load_temp(cpu_data, cpu_load_percent);
            right_aligned_text(load_color, HUDElements.ralign_width, "%d", cpu_load_percent);
            ImGui::SameLine(0, 1.0f);
            HUDElements.TextColored(load_color, "%%");
        }
        else {
            right_aligned_text(text_color, HUDElements.ralign_width, "%d", int(cpuStats.GetCPUDataTotal().percent));
            ImGui::SameLine(0, 1.0f);
            HUDElements.TextColored(HUDElements.colors.text, "%%");
        }

        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_max_core_load]){
            ImguiNextColumnOrNewRow();
            int max_core_load = int(cpuStats.GetCPUDataTotal().max_core_load);
            auto load_color = text_color;
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_load_change]){
                struct LOAD_DATA cpu_data = {
                    HUDElements.colors.cpu_load_low,
                    HUDElements.colors.cpu_load_med,
                    HUDElements.colors.cpu_load_high,
                    HUDElements.params->cpu_load_value[0],
                    HUDElements.params->cpu_load_value[1]
                };
                load_color = change_on_load_temp(cpu_data, max_core_load);
            }
            right_aligned_text(load_color, HUDElements.ralign_width, "%d", max_core_load);
            ImGui::SameLine(0, 1.0f);
            HUDElements.TextColored(load_color, "%%");
        }

        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_temp]){
            ImguiNextColumnOrNewRow();
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", HUDElements.convert_to_fahrenheit(cpuStats.GetCPUDataTotal().temp));
            else
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", cpuStats.GetCPUDataTotal().temp);
            ImGui::SameLine(0, 1.0f);
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact])
                HUDElements.TextColored(HUDElements.colors.text, "°");
            else
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                    HUDElements.TextColored(HUDElements.colors.text, "°F");
                else
                    HUDElements.TextColored(HUDElements.colors.text, "°C");
        }

        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_mhz]){
            ImguiNextColumnOrNewRow();
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", cpuStats.GetCPUDataTotal().cpu_mhz);
            ImGui::SameLine(0, 1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, "MHz");
            ImGui::PopFont();
        }

        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_power]){
            ImguiNextColumnOrNewRow();
            char str[16];
            snprintf(str, sizeof(str), "%.1f", cpuStats.GetCPUDataTotal().power);
            if (strlen(str) > 4)
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.0f", cpuStats.GetCPUDataTotal().power);
            else
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", cpuStats.GetCPUDataTotal().power);
            ImGui::SameLine(0, 1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, "W");
            ImGui::PopFont();
        }

        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cpu_efficiency]) {
            ImguiNextColumnOrNewRow();
            float efficiency;
            const char* efficiency_unit;
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_flip_efficiency]) {
                efficiency=cpuStats.GetCPUDataTotal().power/HUDElements.sw_stats->fps;
                efficiency_unit="J/F";
            } else {
                efficiency=HUDElements.sw_stats->fps/cpuStats.GetCPUDataTotal().power;
                efficiency_unit="F/J";
            }
            right_aligned_text(text_color, HUDElements.ralign_width, "%.2f", efficiency);
            ImGui::SameLine(0, 1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, efficiency_unit);
            ImGui::PopFont();
        }
    }
}


static float get_core_load_stat(void*,int);
static float get_core_load_stat(void *data, int idx){
    return ((CPUStats *)data)->GetCPUData().at(idx).percent;
}

void HudElements::core_load(){
    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_core_load])
        return;

    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_core_bars]){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
            HUDElements.TextColored(HUDElements.colors.cpu, "CPU Cores");
            ImGui::TableSetColumnIndex(ImGui::TableGetColumnCount() - 1);
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
            ImguiNextColumnFirstItem();
        }
        char hash[40];
        snprintf(hash, sizeof(hash), "##%s", overlay_param_names[OVERLAY_PARAM_ENABLED_core_bars]);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        float width, height = 0;
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal]){
            width = 150;
            height = HUDElements.params->font_size;
        } else {
            width = classic_content_width();
            height = 50;
        }

        if (ImGui::BeginChild("core_bars_window", ImVec2(width, height))) {
            ImGui::PlotHistogram(hash, get_core_load_stat, &cpuStats,
                                cpuStats.GetCPUData().size(), 0,
                                NULL, 0.0, 100.0,
                                ImVec2(width, height));
        }
        ImGui::EndChild();
        ImGui::PopFont();
        ImGui::PopStyleColor();
    } else {
        for (const CPUData &cpuData : cpuStats.GetCPUData())
        {
            ImguiNextColumnFirstItem();
            HUDElements.TextColored(HUDElements.colors.cpu, "CPU");
            ImGui::SameLine(0, 1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_core_type] &&
                !cpuData.label.empty() && cpuData.label != "unknown")
                HUDElements.TextColored(HUDElements.colors.cpu, cpuData.label.c_str());
            else
                HUDElements.TextColored(HUDElements.colors.cpu, "%i", cpuData.cpu_id);

            ImGui::PopFont();
            ImguiNextColumnOrNewRow();
            auto text_color = HUDElements.colors.text;
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_core_load_change]){
                int cpu_load_percent = int(cpuData.percent);
                struct LOAD_DATA cpu_data = {
                    HUDElements.colors.cpu_load_low,
                    HUDElements.colors.cpu_load_med,
                    HUDElements.colors.cpu_load_high,
                    HUDElements.params->cpu_load_value[0],
                    HUDElements.params->cpu_load_value[1]
                };
                auto load_color = change_on_load_temp(cpu_data, cpu_load_percent);
                right_aligned_text(load_color, HUDElements.ralign_width, "%d", cpu_load_percent);
                ImGui::SameLine(0, 1.0f);
                HUDElements.TextColored(load_color, "%%");
                ImguiNextColumnOrNewRow();
            }
            else {
                right_aligned_text(text_color, HUDElements.ralign_width, "%i", int(cpuData.percent));
                ImGui::SameLine(0, 1.0f);
                HUDElements.TextColored(HUDElements.colors.text, "%%");
                ImguiNextColumnOrNewRow();
            }
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", cpuData.mhz);
            ImGui::SameLine(0, 1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, "MHz");
            ImGui::PopFont();
        }
    }
}

void HudElements::io_stats(){
#ifndef _WIN32
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_read] || HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_write]){
        ImguiNextColumnFirstItem();
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_read] && !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_write])
            HUDElements.TextColored(HUDElements.colors.io, "IO RD");
        else if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_read] && HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_write])
            HUDElements.TextColored(HUDElements.colors.io, "IO RW");
        else if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_write] && !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_read])
            HUDElements.TextColored(HUDElements.colors.io, "IO WR");

        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_read]){
            ImguiNextColumnOrNewRow();
            const float val = g_io_stats.per_second.read;
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, val < 100 ? "%.1f" : "%.f", val);
            ImGui::SameLine(0,1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, "MiB/s");
            ImGui::PopFont();
        }
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_io_write]){
            ImguiNextColumnOrNewRow();
            const float val = g_io_stats.per_second.write;
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, val < 100 ? "%.1f" : "%.f", val);
            ImGui::SameLine(0,1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, "MiB/s");
            ImGui::PopFont();
        }
    }
#endif
}

void HudElements::vram(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_vram] && gpus){
        size_t i = 0;
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_stats]){
            for (auto& gpu : gpus->selected_gpus()) {
                ImguiNextColumnFirstItem();
                // Just iterate through the user selected GPUs
                if (!HUDElements.params->gpu_list.empty())
                    for (auto& gpu_index : HUDElements.params->gpu_list)
                        if (gpu_index < gpus->available_gpus.size())
                            if (i != gpu_index)
                                continue;


                HUDElements.TextColored(HUDElements.colors.vram, gpu->vram_text().c_str());

                ImguiNextColumnOrNewRow();
                // Add gtt_used to vram usage for APUs
                if (gpu->is_apu())
                    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", gpu->metrics.sys_vram_used + gpu->metrics.gtt_used);
                else
                    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", gpu->metrics.sys_vram_used);
                if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
                    ImGui::SameLine(0,1.0f);
                    ImGui::PushFont(HUDElements.sw_stats->font_small);
                    HUDElements.TextColored(HUDElements.colors.text, "GiB");
                    ImGui::PopFont();
                }

                if (gpu->metrics.memory_temp > -1 && HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_mem_temp]) {
                    ImguiNextColumnOrNewRow();
                    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", HUDElements.convert_to_fahrenheit(gpu->metrics.memory_temp));
                    else
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", gpu->metrics.memory_temp);
                    ImGui::SameLine(0, 1.0f);
                    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
                        HUDElements.TextColored(HUDElements.colors.text, "°F");
                    else
                        HUDElements.TextColored(HUDElements.colors.text, "°C");
                }

                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_mem_clock]){
                    ImguiNextColumnOrNewRow();
                    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", gpu->metrics.MemClock);
                    ImGui::SameLine(0, 1.0f);
                    ImGui::PushFont(HUDElements.sw_stats->font_small);
                    HUDElements.TextColored(HUDElements.colors.text, "MHz");
                    ImGui::PopFont();
                }
                if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
                    ImGui::TableNextRow();
                i++;
            }
        }
    }
}

void HudElements::proc_vram() {
    if (
        !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_proc_vram] ||
        !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_stats]
    )
        return;

    if (!gpus)
        return;

    size_t idx = 0;
    for (const std::shared_ptr<GPU>& gpu : gpus->selected_gpus()) {
        ImguiNextColumnFirstItem();

        if (gpus->selected_gpus().size() > 1)
            HUDElements.TextColored(HUDElements.colors.vram, "PVRAM%i", idx++);
        else
            HUDElements.TextColored(HUDElements.colors.vram, "PVRAM");

        ImguiNextColumnOrNewRow();

        right_aligned_text(
            HUDElements.colors.text, HUDElements.ralign_width, "%.1f", gpu->metrics.proc_vram_used
        );

        if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]) {
            ImGui::SameLine(0, 1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, "GiB");
            ImGui::PopFont();
        }

        // show only if vram is not enabled
        if (
            !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_vram] &&
            HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_mem_temp]
        ) {
            ImguiNextColumnOrNewRow();

            int temp;
            std::string unit;

            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit]) {
                temp = HUDElements.convert_to_fahrenheit(gpu->metrics.memory_temp);
                unit = "°F";
            } else {
                temp = gpu->metrics.memory_temp;
                unit = "°C";
            }

            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", temp);

            ImGui::SameLine(0, 1.0f);

            HUDElements.TextColored(HUDElements.colors.text, unit.c_str());
        }

        if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
            ImGui::TableNextRow();
    }
}

void HudElements::ram(){
#ifdef __linux__
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_ram] ||
        (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_ram_temp] && mem_temp > -1)) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.ram, "RAM");
    }

    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_ram]) {
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", memused);
        if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
            ImGui::SameLine(0, 1.0f);
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.text, "GiB");
            ImGui::PopFont();
        }
    }

    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_ram] && HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_swap]){
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", swapused);
        ImGui::SameLine(0, 1.0f);
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.text, "GiB");
        ImGui::PopFont();
    }

    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_ram_temp] && mem_temp > -1) {
        ImguiNextColumnOrNewRow();
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", HUDElements.convert_to_fahrenheit(mem_temp));
        else
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", mem_temp);
        ImGui::SameLine(0, 1.0f);
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact])
            HUDElements.TextColored(HUDElements.colors.text, "°");
        else if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_temp_fahrenheit])
            HUDElements.TextColored(HUDElements.colors.text, "°F");
        else
            HUDElements.TextColored(HUDElements.colors.text, "°C");
    }
#endif
}

void HudElements::procmem()
{
#ifdef __linux__
    const char* unit = nullptr;

    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_procmem])
        return;

    ImguiNextColumnFirstItem();
    HUDElements.TextColored(HUDElements.colors.ram, "PMEM");
    ImguiNextColumnOrNewRow();
    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", format_units(proc_mem_resident, unit));
    ImGui::SameLine(0, 1.0f);
    ImGui::PushFont(HUDElements.sw_stats->font_small);
    HUDElements.TextColored(HUDElements.colors.text, "%s", unit);
    ImGui::PopFont();

    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_procmem_shared]) {
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", format_units(proc_mem_shared, unit));
        ImGui::SameLine(0,1.0f);
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.text, "%s", unit);
        ImGui::PopFont();
    }

    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_procmem_virt]) {
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", format_units(proc_mem_virt, unit));
        ImGui::SameLine(0, 1.0f);
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.text, "%s", unit);
        ImGui::PopFont();
    }
#endif
}

void HudElements::cgroup_mem()
{
#ifdef __linux__
    const char* unit = nullptr;
    uint64_t used = cgroup_mem_used;

    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_cgroup_mem] || !used)
        return;

    ImguiNextColumnFirstItem();
    HUDElements.TextColored(HUDElements.colors.ram, "CGROUP");
    ImguiNextColumnOrNewRow();
    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", format_units(used, unit));
    ImGui::SameLine(0, 1.0f);
    ImGui::PushFont(HUDElements.sw_stats->font_small);
    HUDElements.TextColored(HUDElements.colors.text, "%s", unit);
    ImGui::PopFont();
#endif
}

void HudElements::fps(){
    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
        !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fps_only] &&
        HUDElements.params->fps_display_mode == "table") {
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_engine_version] &&
            HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_bottom_info_visible]) {
            ImguiNextColumnOrNewRow();
            HUDElements.TextColored(HUDElements.colors.engine, "%s", HUDElements.sw_stats->engineName.c_str());
        }
        return;
    }
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fps] && !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fps_only]){
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", engine_name(*HUDElements.sw_stats));

        ImguiNextColumnOrNewRow();
        ImVec4 fps_col = HUDElements.colors.fps_value;
        const bool have_fps = std::isfinite(HUDElements.sw_stats->fps) && HUDElements.sw_stats->fps > 0.0;
        if (have_fps && HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fps_color_change]){
            int fps = int(HUDElements.sw_stats->fps);
            struct LOAD_DATA fps_data = {
            HUDElements.colors.fps_value_low,
            HUDElements.colors.fps_value_med,
            HUDElements.colors.fps_value_high,
            HUDElements.params->fps_value[0],
            HUDElements.params->fps_value[1]
            };
            fps_col = change_on_load_temp(fps_data, fps);
        }
        const std::string fps_txt = have_fps ? format_fps_value(HUDElements.sw_stats->fps, false) : "N/A";
        right_aligned_text(fps_col, HUDElements.ralign_width, "%s", fps_txt.c_str());
        ImGui::SameLine(0, 1.0f);
        // horizontal mode already shows "FPS" as the engine label
        bool horizontal_fps_label = HUDElements.params->fps_text.empty() &&
                                    HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
                                    !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_engine_short_names];
        if(have_fps && !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hide_fps_superscript] && !horizontal_fps_label){
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(fps_col, "FPS");
            ImGui::PopFont();
        }
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_frametime]){
            ImguiNextColumnOrNewRow();
            if (have_fps) {
                right_aligned_text(HUDElements.colors.frametime_value, HUDElements.ralign_width, "%.1f", 1000.0 / HUDElements.sw_stats->fps);
                ImGui::SameLine(0, 1.0f);
                ImGui::PushFont(HUDElements.sw_stats->font_small);
                HUDElements.TextColored(HUDElements.colors.frametime_value, "ms");
                ImGui::PopFont();
            } else {
                right_aligned_text(HUDElements.colors.frametime_value, HUDElements.ralign_width, "%s", "N/A");
            }
        }
    } else if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_engine_version] &&
               HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_bottom_info_visible]){
        ImguiNextColumnOrNewRow();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", HUDElements.sw_stats->engineName.c_str());
    }
}

void HudElements::fps_only(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fps_only]){
        ImguiNextColumnFirstItem();
        auto load_color = HUDElements.colors.text;
        const bool have_fps = std::isfinite(HUDElements.sw_stats->fps) && HUDElements.sw_stats->fps > 0.0;
        if (have_fps && HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fps_color_change]){
            int fps = int(HUDElements.sw_stats->fps);
            struct LOAD_DATA fps_data = {
            HUDElements.colors.fps_value_low,
            HUDElements.colors.fps_value_med,
            HUDElements.colors.fps_value_high,
            HUDElements.params->fps_value[0],
            HUDElements.params->fps_value[1]
            };
            load_color = change_on_load_temp(fps_data, fps);
        }
        const std::string fps_txt = have_fps ? format_fps_value(HUDElements.sw_stats->fps, false) : "N/A";
        HUDElements.TextColored(load_color, "%s", fps_txt.c_str());
    }
}

void HudElements::gpu_name(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gpu_name] && !HUDElements.sw_stats->gpuName.empty()){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        HUDElements.TextColored(HUDElements.colors.engine,
            "%s", HUDElements.sw_stats->gpuName.c_str());
        ImGui::PopFont();
    }
}

void HudElements::engine_version(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_engine_version]){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        if (HUDElements.is_vulkan) {
            if ((HUDElements.sw_stats->engine == EngineTypes::DXVK || HUDElements.sw_stats->engine == EngineTypes::VKD3D)){
                HUDElements.TextColored(HUDElements.colors.engine,
                    "%s/%d.%d.%d", HUDElements.sw_stats->engineVersion.c_str(),
                    HUDElements.sw_stats->version_vk.major,
                    HUDElements.sw_stats->version_vk.minor,
                    HUDElements.sw_stats->version_vk.patch);
            } else {
                HUDElements.TextColored(HUDElements.colors.engine,
                    "%d.%d.%d",
                    HUDElements.sw_stats->version_vk.major,
                    HUDElements.sw_stats->version_vk.minor,
                    HUDElements.sw_stats->version_vk.patch);
            }
        } else {
            HUDElements.TextColored(HUDElements.colors.engine,
                "%d.%d%s", HUDElements.sw_stats->version_gl.major, HUDElements.sw_stats->version_gl.minor,
                HUDElements.sw_stats->version_gl.is_gles ? " ES" : "");
        }
        ImGui::PopFont();
    }
}

void HudElements::vulkan_driver(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_vulkan_driver] && !HUDElements.sw_stats->driverName.empty()){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        HUDElements.TextColored(HUDElements.colors.engine,
            "%s", HUDElements.sw_stats->driverName.c_str());
        ImGui::PopFont();
    }
}

void HudElements::arch(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_arch]){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "" MANGOHUD_ARCH);
        ImGui::PopFont();
    }
}

void HudElements::wine(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_wine]){
        ImguiNextColumnFirstItem();
        if (!wineVersion.empty()){
            ImGui::PushFont(HUDElements.sw_stats->font_secondary);
            HUDElements.TextColored(HUDElements.colors.wine, "%s", wineVersion.c_str());
            ImGui::PopFont();
        }
    }
}

static inline double TransformForward_Custom(double v, void* user_data) {
    const double cap = user_data ? *static_cast<const double*>(user_data) : 50.0;
    if (v > cap)
        v = std::max(0.0, cap - 0.1);

    return v;
}

static inline double TransformInverse_Custom(double v, void*) {
   return v;
}

void HudElements::frame_timing(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_frame_timing]){
        const auto& params = *HUDElements.params;
        ImFont* graph_font = HUDElements.sw_stats->font_graph
            ? HUDElements.sw_stats->font_graph
            : HUDElements.sw_stats->font_small;
        ImguiNextColumnFirstItem();
        ImGui::PushFont(graph_font);
        if (!params.enabled[OVERLAY_PARAM_ENABLED_horizontal] && !params.enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y * 0.2f));
            HUDElements.TextColored(HUDElements.colors.engine, "%s", "Frametime");
            ImGui::TableSetColumnIndex(ImGui::TableGetColumnCount() - 1);
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y * 0.2f));
            if (frametime_valid_count > 0)
                right_aligned_text(HUDElements.colors.frametime_value, ImGui::GetContentRegionAvail().x, "min: %.1fms, max: %.1fms", min_frametime, max_frametime);
            else
                right_aligned_text(HUDElements.colors.frametime_value, ImGui::GetContentRegionAvail().x, "%s", "min: N/A, max: N/A");
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y * 0.12f));
            ImguiNextColumnFirstItem();
        }
        char hash[40];
        snprintf(hash, sizeof(hash), "##%s", overlay_param_names[OVERLAY_PARAM_ENABLED_frame_timing]);
        HUDElements.sw_stats->stat_selector = OVERLAY_PLOTS_frame_timing;
        HUDElements.sw_stats->time_dividor = 1000000.0f; /* ns -> ms */
        const float plot_bg_alpha = params.frametime_bg_alpha >= 0.0f
            ? std::clamp(params.frametime_bg_alpha, 0.0f, 1.0f)
            : 0.0f;
        ImVec4 plot_bg_col = HUDElements.colors.background;
        plot_bg_col.w = plot_bg_alpha;
        ImGui::PushStyleColor(ImGuiCol_FrameBg, plot_bg_col);

        double min_time = 0.0;
        double max_time = 50.0;
        if (params.enabled[OVERLAY_PARAM_ENABLED_dynamic_frame_timing]){
            min_time = min_frametime;
            max_time = max_frametime > min_time ? max_frametime : (min_time + 1.0);
        }
        if (params.frametime_scale_min >= 0.0f)
            min_time = params.frametime_scale_min;
        if (params.frametime_scale_max > 0.0f)
            max_time = std::max(min_time + 0.5, static_cast<double>(params.frametime_scale_max));

        float width = 0.0f;
        float height = 0.0f;
        if (params.enabled[OVERLAY_PARAM_ENABLED_horizontal]){
            width = params.frametime_width > 0 ? static_cast<float>(params.frametime_width) * HUDElements.dpi_scale : 150.0f;
            height = params.frametime_height > 0 ? static_cast<float>(params.frametime_height) * HUDElements.dpi_scale : params.font_size * 0.85f;
        } else {
            width = params.frametime_width > 0 ? static_cast<float>(params.frametime_width) * HUDElements.dpi_scale : classic_content_width();
            if (params.frametime_height > 0)
                height = static_cast<float>(params.frametime_height) * HUDElements.dpi_scale;
            else if (params.enabled[OVERLAY_PARAM_ENABLED_frame_timing_detailed])
                height = (params.enabled[OVERLAY_PARAM_ENABLED_hud_compact] ? 64.0f : 96.0f) * HUDElements.dpi_scale;
            else
                height = (params.enabled[OVERLAY_PARAM_ENABLED_hud_compact] ? 38.0f : 44.0f) * HUDElements.dpi_scale;
        }

        const size_t sample_count = std::clamp<size_t>(params.frametime_samples, 20u, frametime_data.size());
        const size_t sample_offset = frametime_data.size() - sample_count;
        const float line_width = std::clamp(params.frametime_line_width, 0.5f, 6.0f);
        const bool show_axis = params.enabled[OVERLAY_PARAM_ENABLED_frametime_axis] ||
                               params.enabled[OVERLAY_PARAM_ENABLED_frame_timing_detailed];

        if (ImGui::BeginChild("my_child_window", ImVec2(width, height), false, ImGuiWindowFlags_NoDecoration)) {
            if (params.enabled[OVERLAY_PARAM_ENABLED_histogram]){
                ImGui::PlotHistogram(hash, get_time_stat, HUDElements.sw_stats,
                                    ARRAY_SIZE(HUDElements.sw_stats->frames_stats), 0,
                                    NULL, min_time, max_time,
                                    ImVec2(width, height));
            } else {
#ifndef __linux__
                ImGui::PlotLines(hash, get_time_stat, HUDElements.sw_stats,
                                ARRAY_SIZE(HUDElements.sw_stats->frames_stats), 0,
                                NULL, min_time, max_time,
                                ImVec2(width, height));
#else

                if (params.enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
                    ImGui::PlotLines(hash, get_time_stat, HUDElements.sw_stats,
                    ARRAY_SIZE(HUDElements.sw_stats->frames_stats), 0,
                    NULL, min_time, max_time,
                    ImVec2(width, height));
                } else {
                    const bool transparent_bg = params.background_alpha <= 0.0f && plot_bg_alpha <= 0.0f;
                    ImVec4 grid_col = HUDElements.colors.text;
                    grid_col.w = transparent_bg && !show_axis ? 0.0f : (0.25f * params.alpha);
                    ImPlot::PushStyleColor(ImPlotCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImPlot::PushStyleColor(ImPlotCol_PlotBg, plot_bg_col);
                    ImPlot::PushStyleColor(ImPlotCol_PlotBorder, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                    ImPlot::PushStyleColor(ImPlotCol_AxisGrid, grid_col);
                    ImPlot::PushStyleColor(ImPlotCol_AxisTick, grid_col);
                    ImPlot::PushStyleColor(ImPlotCol_AxisText, HUDElements.colors.text);
                    if (ImPlot::BeginPlot("My Plot", ImVec2(width, height), ImPlotFlags_CanvasOnly | ImPlotFlags_NoInputs)) {
                        ImPlotAxisFlags ax_flags_x = ImPlotAxisFlags_NoDecorations;
                        ImPlotAxisFlags ax_flags_y = ImPlotAxisFlags_NoDecorations;
                        if (show_axis)
                            ax_flags_y = ImPlotAxisFlags_Opposite | ImPlotAxisFlags_NoMenus;

                        ImPlot::SetupAxes(nullptr, nullptr, ax_flags_x, ax_flags_y);
                        double transform_cap = (params.frametime_scale_max > 0.0f) ? max_time : 50.0;
                        ImPlot::SetupAxisScale(ImAxis_Y1, TransformForward_Custom, TransformInverse_Custom, &transform_cap);
                        ImPlot::SetupAxesLimits(0, static_cast<double>(sample_count > 1 ? sample_count - 1 : 1), min_time, max_time, ImGuiCond_Always);
                        ImPlot::SetNextLineStyle(HUDElements.colors.frametime, line_width);
                        ImPlot::PlotLine("frametime line", frametime_data.data() + sample_offset, static_cast<int>(sample_count));
                        if (params.enabled[OVERLAY_PARAM_ENABLED_throttling_status_graph] &&
                            gpus && gpus->active_gpu() && gpus->active_gpu()->throttling()){
                            ImPlot::SetNextLineStyle(ImVec4(1.0f, 1.0f, 0.0f, 1.0f), line_width);
                            ImPlot::PlotLine("power line", gpus->active_gpu()->throttling()->power.data(), gpus->active_gpu()->throttling()->power.size());
                            ImPlot::SetNextLineStyle(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), line_width);
                            ImPlot::PlotLine("thermal line", gpus->active_gpu()->throttling()->thermal.data(), gpus->active_gpu()->throttling()->thermal.size());
                        }
                        ImPlot::EndPlot();
                    }
                    ImPlot::PopStyleColor(6);
                }
#endif
            }
        }
        ImGui::EndChild();
#ifdef __linux__
        if (params.enabled[OVERLAY_PARAM_ENABLED_throttling_status_graph] &&
            gpus && gpus->active_gpu() && gpus->active_gpu()->throttling()){
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y * 0.25f));

            if (gpus->active_gpu()->throttling()->power_throttling()) {
                ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.0f, 1.0f), "%s", ICON_FK_SQUARE);
                ImGui::SameLine();
                ImGui::Text("Power throttling");
            }

            ImGui::Dummy(ImVec2(0.0f, real_font_size.y * 0.25f));

            if (gpus->active_gpu()->throttling()->thermal_throttling()) {
                ImGui::TextColored(ImVec4(1.0f, 0.0f, 0.0f, 1.0f), "%s", ICON_FK_SQUARE);
                ImGui::SameLine();
                ImGui::Text("Thermal throttling");
            }
        }
#endif
        ImGui::PopFont();
        ImGui::PopStyleColor();
    }
}

void HudElements::media_player(){
#ifdef HAVE_DBUS
    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_media_player])
        return;

    ImguiNextColumnFirstItem();
    uint32_t f_idx = HUDElements.sw_stats->n_frames > 0
        ? (HUDElements.sw_stats->n_frames - 1) % ARRAY_SIZE(HUDElements.sw_stats->frames_stats)
        : 0;
    uint64_t frame_timing = HUDElements.sw_stats->frames_stats[f_idx].stats[OVERLAY_PLOTS_frame_timing];
    ImGui::PushFont(HUDElements.sw_stats->font_text,
                    HUDElements.sw_stats->font_text->LegacySize * HUDElements.params->font_scale_media_player);
    {
        std::unique_lock<std::mutex> lck(main_metadata.mtx, std::try_to_lock);
        if (lck.owns_lock())
            render_mpris_metadata(*HUDElements.params, main_metadata, frame_timing);
        else
            SPDLOG_DEBUG("failed to acquire lock");
    }
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
        ImguiNextColumnFirstItem();
    }
    if (main_metadata.meta.valid && !main_metadata.meta.playing) {
        HUDElements.TextColored(HUDElements.colors.media_player, "(paused)");
    }

    ImGui::PopFont();
#endif
}

void HudElements::resolution(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_resolution]){
        ImguiNextColumnFirstItem();
        const auto res  = ImGui::GetIO().DisplaySize;
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        const char * title = "Resolution";
        HUDElements.TextColored(HUDElements.colors.engine, title);
        ImguiNextColumnOrNewRow();

        // Jump a column if title is overflowing
        if (ImGuiTextOverflow(title))
            ImguiNextColumnOrNewRow();

        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width * 1.5f, "%.0fx%.0f", res.x, res.y);
        ImGui::PopFont();
    }
}

void HudElements::show_fps_limit(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_show_fps_limit]){
        if (fps_limiter && fps_limiter->active) {
            ImguiNextColumnFirstItem();
            ImGui::PushFont(HUDElements.sw_stats->font_secondary);
            const char* method = fps_limiter->use_early ? "early" : "late";
            HUDElements.TextColored(HUDElements.colors.engine, "%s","FPS limit");
            ImguiNextColumnOrNewRow();
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", method);
            ImguiNextColumnOrNewRow();
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", fps_limiter->current_limit());
            ImGui::PopFont();
        }
    }
}

void HudElements::custom_text_center(){
    if (HUDElements.place >= 0 &&
        static_cast<size_t>(HUDElements.place) < HUDElements.ordered_functions.size()) {

        if (!HUDElements.sw_stats || !HUDElements.sw_stats->font_secondary) {
            return;
        }

        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);

        const std::string& value = HUDElements.ordered_functions[HUDElements.place].value;

        center_text(value);
        HUDElements.TextColored(HUDElements.colors.text, "%s", value.c_str());

        ImGui::NewLine();
        ImGui::PopFont();
    }
}

void HudElements::custom_text(){
    ImguiNextColumnFirstItem();
    ImGui::PushFont(HUDElements.sw_stats->font_secondary);
    const char* value;
    if (size_t(HUDElements.place) < HUDElements.ordered_functions.size())
        value = HUDElements.ordered_functions[HUDElements.place].value.c_str();
    else {
        ImGui::PopFont();
        return;
    }
    HUDElements.TextColored(HUDElements.colors.text, "%s",value);
    ImGui::PopFont();
}

#ifdef __linux__
namespace {

struct SensorDisplayOptions {
    bool show_cur = true;
    bool show_min = false;
    bool show_max = false;
    bool show_avg = false;
};

SensorDisplayOptions resolve_sensor_display(const overlay_params& params,
                                            const hardware_sensors::Selection& selection)
{
    SensorDisplayOptions opts;
    opts.show_cur = selection.show_cur.value_or(params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_current]);
    opts.show_min = selection.show_min.value_or(
        params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_min] || selection.extrema);
    opts.show_max = selection.show_max.value_or(
        params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_max] || selection.extrema);
    opts.show_avg = selection.show_avg.value_or(
        params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_avg]);
    if (!opts.show_cur && !opts.show_min && !opts.show_max && !opts.show_avg)
        opts.show_cur = true;
    return opts;
}

void resolve_sensor_unit_transform(std::string_view src_unit,
                                   std::string_view target_unit,
                                   std::string_view& out_unit,
                                   double& scale,
                                   double& offset)
{
    out_unit = src_unit;
    scale = 1.0;
    offset = 0.0;
    if (src_unit == "°C" && target_unit == "F") {
        out_unit = "°F";
        scale = 1.8;
        offset = 32.0;
    } else if (src_unit == "GiB" && target_unit == "MiB") {
        out_unit = "MiB";
        scale = 1024.0;
    } else if (src_unit == "MiB" && target_unit == "GiB") {
        out_unit = "GiB";
        scale = 1.0 / 1024.0;
    } else if ((src_unit == "V" && target_unit == "mV") ||
               (src_unit == "W" && target_unit == "mW") ||
               (src_unit == "MHz" && target_unit == "kHz")) {
        out_unit = target_unit;
        scale = 1000.0;
    }
}

ImVec4 resolve_sensor_color(const hardware_sensors::Selection& selection,
                            const ImVec4& fallback,
                            float alpha)
{
    if (!selection.color)
        return fallback;
    const unsigned rgb = *selection.color;
    return ImVec4(
        ((rgb >> 16) & 0xFF) / 255.0f,
        ((rgb >> 8) & 0xFF) / 255.0f,
        (rgb & 0xFF) / 255.0f,
        alpha);
}

std::string format_sensor_number(double value,
                                 unsigned precision,
                                 std::string_view unit,
                                 bool include_unit)
{
    if (!include_unit || unit.empty())
        return fmt::format("{:.{}f}", value, precision);
    return fmt::format("{:.{}f} {}", value, precision, unit);
}

void table_right_text(const ImVec4& col, const std::string& text, float right_pad = 0.0f)
{
    const float avail = ImGui::GetContentRegionAvail().x;
    const float w = ImGui::CalcTextSize(text.c_str()).x;
    const float shift = avail - w - right_pad;
    if (shift > 0.0f)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + shift);
    HUDElements.TextColored(col, "%s", text.c_str());
}

std::string format_sensor_inline(const hardware_sensors::Selection& selection,
                                 const hardware_sensors::Sensor& sensor,
                                 const hardware_sensors::Sample& sample,
                                 const SensorDisplayOptions& opts,
                                 bool compact)
{
    if (sample.status != hardware_sensors::SampleStatus::valid)
        return hardware_sensors::status_text(sample.status);

    if (sensor.kind == hardware_sensors::SensorKind::indicator) {
        if (!sample.raw.empty())
            return fmt::format("{}{}", sample.raw, sample.alarm ? " !" : "");
        return fmt::format("{}{}", sample.value != 0 ? "OK" : "ALERT", sample.alarm ? " !" : "");
    }

    std::string_view unit;
    double scale = 1.0;
    double offset = 0.0;
    resolve_sensor_unit_transform(sensor.unit, selection.unit, unit, scale, offset);

    if (sensor.kind != hardware_sensors::SensorKind::measurement) {
        return fmt::format("{}{}",
            format_sensor_number(sample.value * scale + offset, selection.precision, unit, true),
            sample.alarm ? " !" : "");
    }

    std::string out;
    if (opts.show_cur) {
        out = format_sensor_number(sample.value * scale + offset, selection.precision, unit, true);
        if (sample.alarm)
            out += " !";
    }

    std::vector<std::string> extras;
    if (opts.show_min && sample.minimum) {
        extras.push_back(compact
            ? format_sensor_number(*sample.minimum * scale + offset, selection.precision, unit, false)
            : fmt::format("min {}", format_sensor_number(*sample.minimum * scale + offset, selection.precision, unit, !opts.show_cur)));
    }
    if (opts.show_avg && sample.average) {
        extras.push_back(compact
            ? format_sensor_number(*sample.average * scale + offset, selection.precision, unit, false)
            : fmt::format("avg {}", format_sensor_number(*sample.average * scale + offset, selection.precision, unit, !opts.show_cur)));
    }
    if (opts.show_max && sample.maximum) {
        extras.push_back(compact
            ? format_sensor_number(*sample.maximum * scale + offset, selection.precision, unit, false)
            : fmt::format("max {}", format_sensor_number(*sample.maximum * scale + offset, selection.precision, unit, !opts.show_cur)));
    }

    if (!extras.empty()) {
        std::string joined;
        for (size_t i = 0; i < extras.size(); ++i) {
            if (i > 0)
                joined += compact ? "/" : " | ";
            joined += extras[i];
        }
        if (out.empty())
            out = compact ? joined : "[" + joined + "]";
        else
            out += compact ? " (" + joined + ")" : " [" + joined + "]";
    }
    if (out.empty())
        out = format_sensor_number(sample.value * scale + offset, selection.precision, unit, true);
    return out;
}

} // namespace

bool HudElements::is_sensor_visible(const overlay_params& params, const std::string& raw_selection)
{
    const auto selection = hardware_sensors::parse_selection(raw_selection);
    const auto sample = hardware_sensors::get(selection.id);
    if (params.enabled[OVERLAY_PARAM_ENABLED_sensor_diagnostics])
        return true;
    if (!sample)
        return params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_unavailable];

    switch (sample->first.kind) {
    case hardware_sensors::SensorKind::measurement:
        break;
    case hardware_sensors::SensorKind::limit:
    case hardware_sensors::SensorKind::critical:
        if (!params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_limits])
            return false;
        break;
    case hardware_sensors::SensorKind::indicator:
        if (!params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_alarms])
            return false;
        break;
    case hardware_sensors::SensorKind::control:
    case hardware_sensors::SensorKind::unknown:
        if (!params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_unverified])
            return false;
        break;
    }

    switch (sample->second.status) {
    case hardware_sensors::SampleStatus::valid:
        return true;
    case hardware_sensors::SampleStatus::sentinel:
    case hardware_sensors::SampleStatus::unverified:
        return params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_unverified];
    case hardware_sensors::SampleStatus::missing:
    case hardware_sensors::SampleStatus::denied:
    case hardware_sensors::SampleStatus::invalid:
    case hardware_sensors::SampleStatus::fault:
    case hardware_sensors::SampleStatus::warming_up:
    case hardware_sensors::SampleStatus::unsupported:
    case hardware_sensors::SampleStatus::read_error:
        return params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_unavailable];
    }
    return false;
}

void HudElements::hardware_sensor()
{
    const auto& params = *HUDElements.params;
    const auto selection = hardware_sensors::parse_selection(HUDElements.ordered_functions[HUDElements.place].value);
    const auto sample = hardware_sensors::get(selection.id);
    std::string label = !selection.label.empty() ? std::string(selection.label)
        : sample ? sample->first.label : std::string(selection.id);
    if (!selection.group.empty())
        label = fmt::format("{} / {}", selection.group, label);

    const bool compact = params.sensor_layout == "compact";
    const auto opts = resolve_sensor_display(params, selection);
    std::string value = sample
        ? format_sensor_inline(selection, sample->first, sample->second, opts, compact)
        : "missing";

    const ImVec4 label_color = resolve_sensor_color(selection, HUDElements.colors.engine, params.alpha);
    const ImVec4 text_color = (sample && sample->second.alarm)
        ? HUDElements.colors.engine
        : resolve_sensor_color(selection, HUDElements.colors.text, params.alpha);

    ImFont* sensor_font = HUDElements.sw_stats->font_sensor
        ? HUDElements.sw_stats->font_sensor
        : HUDElements.sw_stats->font_secondary;
    ImGui::PushFont(sensor_font);
    ImguiNextColumnFirstItem();
    const bool horizontal = params.enabled[OVERLAY_PARAM_ENABLED_horizontal];
    if (!horizontal && ImGui::TableGetColumnCount() == 1) {
        HUDElements.TextColored(text_color, "%s: %s", label.c_str(), value.c_str());
    } else {
        HUDElements.TextColored(label_color, "%s", label.c_str());
        ImguiNextColumnOrNewRow();
        HUDElements.TextColored(text_color, "%s", value.c_str());
    }
    if (selection.graph && !horizontal && sample && sample->first.kind == hardware_sensors::SensorKind::measurement) {
        const auto hist = hardware_sensors::history(selection.id);
        if (hist.size() >= 2) {
            std::vector<float> pts(hist.begin(), hist.end());
            const auto [mn, mx] = std::minmax_element(pts.begin(), pts.end());
            float lo = *mn;
            float hi = *mx;
            if (hi - lo < 0.001f) {
                lo -= 0.5f;
                hi += 0.5f;
            }
            ImGui::TableNextRow();
            ImguiNextColumnFirstItem();
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_PlotLines, resolve_sensor_color(selection, HUDElements.colors.frametime, params.alpha));
            const std::string plot_id = "##splot_" + std::string(selection.id);
            const float w = std::max(80.0f, ImGui::GetContentRegionAvail().x);
            ImGui::PlotLines(plot_id.c_str(), pts.data(), static_cast<int>(pts.size()), 0, nullptr, lo, hi, ImVec2(w, 24.0f));
            ImGui::PopStyleColor(2);
        }
    }
    ImGui::PopFont();
}

size_t HudElements::render_sensor_table_block(size_t start_idx, unsigned& sensor_rows, float* out_measured_width, bool include_perf_group)
{
    if (out_measured_width)
        *out_measured_width = 0.0f;
    const auto& params = *HUDElements.params;

    struct RowItem {
        size_t orig_idx = 0;
        hardware_sensors::Selection sel{};
        std::optional<std::pair<hardware_sensors::Sensor, hardware_sensors::Sample>> sample;
        std::string group;
        std::string label;
        std::string unit_str;
        std::string cur_str;
        std::string min_str;
        std::string max_str;
        std::string avg_str;
        ImVec4 lbl_col;
        ImVec4 cur_col;
        ImVec4 min_col;
        ImVec4 max_col;
        ImVec4 avg_col;
        bool has_plot = false;
        float plot_lo = 0.0f;
        float plot_hi = 1.0f;
        std::vector<float> plot_pts;
        ImVec4 plot_col;
        std::string plot_id;
    };

    struct CachedSensorBlock {
        bool valid = false;
        size_t start_idx = 0;
        size_t ordered_count = 0;
        unsigned initial_sensor_rows = 0;
        uint64_t publish_rev = 0;
        size_t state_hash = 0;
        size_t next_idx = 0;
        unsigned rows_added = 0;
        bool any_cur = false;
        bool any_min = false;
        bool any_max = false;
        bool any_avg = false;
        bool any_graph = false;
        std::vector<RowItem> items;
    };
    static std::unordered_map<size_t, CachedSensorBlock> s_block_cache;

    auto hash_mix = [](size_t& seed, size_t val) {
        seed ^= val + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
    };
    size_t state_hash = 0;
    hash_mix(state_hash, params.sensor_max_rows);
    hash_mix(state_hash, params.sensor_avg_window_ms);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_diagnostics] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_current] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_min] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_max] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_avg] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_limits] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_alarms] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_unavailable] ? 1 : 0);
    hash_mix(state_hash, params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_unverified] ? 1 : 0);
    hash_mix(state_hash, params.sensor_group_color);
    hash_mix(state_hash, params.sensor_label_color);
    hash_mix(state_hash, params.sensor_header_color);
    hash_mix(state_hash, params.has_sensor_group_color ? 1 : 0);
    hash_mix(state_hash, params.has_sensor_header_color ? 1 : 0);
    hash_mix(state_hash, params.sensor_cur_color);
    hash_mix(state_hash, params.sensor_min_color);
    hash_mix(state_hash, params.sensor_max_color);
    hash_mix(state_hash, params.sensor_avg_color);
    hash_mix(state_hash, params.text_color);
    hash_mix(state_hash, params.engine_color);
    hash_mix(state_hash, params.frametime_color);
    hash_mix(state_hash, std::hash<float>{}(params.alpha));
    hash_mix(state_hash, std::hash<std::string>{}(params.sensor_unit_mode));
    hash_mix(state_hash, std::hash<std::string>{}(params.sensor_header_mode));

    const bool unit_in_label = (params.sensor_unit_mode == "label");
    const bool unit_in_col = (params.sensor_unit_mode == "column");
    const bool unit_in_value = (params.sensor_unit_mode == "value");
    auto append_unit_to_label = [](std::string& lbl, std::string_view unit) {
        if (unit.empty() || lbl == unit)
            return;
        const std::string suffix = " (" + std::string(unit) + ")";
        if (lbl.size() >= suffix.size() &&
            lbl.compare(lbl.size() - suffix.size(), suffix.size(), suffix) == 0)
            return;
        lbl += suffix;
    };

    const uint64_t pub_rev = hardware_sensors::publish_revision();
    const size_t ordered_count = HUDElements.ordered_functions.size();
    CachedSensorBlock& cached = s_block_cache[start_idx];

    if (!cached.valid ||
        cached.start_idx != start_idx ||
        cached.ordered_count != ordered_count ||
        cached.initial_sensor_rows != sensor_rows ||
        cached.publish_rev != pub_rev ||
        cached.state_hash != state_hash) {
        cached.valid = true;
        cached.start_idx = start_idx;
        cached.ordered_count = ordered_count;
        cached.initial_sensor_rows = sensor_rows;
        cached.publish_rev = pub_rev;
        cached.state_hash = state_hash;
        cached.items.clear();
        cached.rows_added = 0;
        cached.any_cur = params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_current];
        cached.any_min = params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_min];
        cached.any_max = params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_max];
        cached.any_avg = params.enabled[OVERLAY_PARAM_ENABLED_sensor_show_avg];
        cached.any_graph = false;

        size_t idx = start_idx;
        unsigned running_rows = sensor_rows;
        bool any_custom_order = false;
        while (idx < ordered_count && HUDElements.ordered_functions[idx].name == "sensor") {
            const auto& raw = HUDElements.ordered_functions[idx].value;
            const bool at_limit = params.sensor_max_rows != 0 && running_rows >= params.sensor_max_rows;
            if (!at_limit && is_sensor_visible(params, raw)) {
                const auto sel = hardware_sensors::parse_selection(raw);
                const auto sample = hardware_sensors::get(sel.id);
                std::string grp = !sel.group.empty() ? std::string(sel.group)
                    : std::string(hardware_sensors::sensor_group(sel.id));
                std::string lbl = !sel.label.empty() ? std::string(sel.label)
                    : sample ? sample->first.label : std::string(sel.id);
                if (sel.order != 0)
                    any_custom_order = true;
                RowItem row;
                row.orig_idx = idx;
                row.sel = sel;
                row.sample = sample;
                row.group = std::move(grp);
                row.label = std::move(lbl);
                cached.items.push_back(std::move(row));
                ++running_rows;
                ++cached.rows_added;
            }
            ++idx;
        }
        cached.next_idx = idx;

        if (any_custom_order) {
            std::stable_sort(cached.items.begin(), cached.items.end(), [](const RowItem& a, const RowItem& b) {
                return a.sel.order < b.sel.order;
            });
        }

        for (auto& item : cached.items) {
            const auto opts = resolve_sensor_display(params, item.sel);
            cached.any_cur |= opts.show_cur;
            cached.any_min |= opts.show_min;
            cached.any_max |= opts.show_max;
            cached.any_avg |= opts.show_avg;
            cached.any_graph |= item.sel.graph;

            item.lbl_col = resolve_sensor_color(item.sel, HUDElements.colors.sensor_label, params.alpha);
            const bool is_alarm = item.sample && item.sample->second.alarm;
            item.cur_col = is_alarm
                ? HUDElements.colors.engine
                : resolve_sensor_color(item.sel, HUDElements.colors.sensor_cur, params.alpha);
            item.min_col = is_alarm
                ? HUDElements.colors.engine
                : resolve_sensor_color(item.sel, HUDElements.colors.sensor_min, params.alpha);
            item.max_col = is_alarm
                ? HUDElements.colors.engine
                : resolve_sensor_color(item.sel, HUDElements.colors.sensor_max, params.alpha);
            item.avg_col = is_alarm
                ? HUDElements.colors.engine
                : resolve_sensor_color(item.sel, HUDElements.colors.sensor_avg, params.alpha);

            item.cur_str = "-";
            item.min_str = "-";
            item.max_str = "-";
            item.avg_str = "-";
            if (!item.sample) {
                item.cur_str = "missing";
            } else if (item.sample->second.status != hardware_sensors::SampleStatus::valid) {
                item.cur_str = hardware_sensors::status_text(item.sample->second.status);
            } else if (item.sample->first.kind == hardware_sensors::SensorKind::indicator) {
                item.cur_str = !item.sample->second.raw.empty()
                    ? item.sample->second.raw
                    : (item.sample->second.value != 0 ? "OK" : "ALERT");
                if (is_alarm) item.cur_str += " !";
            } else {
                std::string_view unit;
                double scale = 1.0, offset = 0.0;
                resolve_sensor_unit_transform(item.sample->first.unit, item.sel.unit, unit, scale, offset);
                item.unit_str = std::string(unit);
                if (unit_in_label)
                    append_unit_to_label(item.label, unit);
                if (item.sample->first.kind != hardware_sensors::SensorKind::measurement) {
                    item.cur_str = format_sensor_number(
                        item.sample->second.value * scale + offset,
                        item.sel.precision, unit, unit_in_value);
                    if (is_alarm) item.cur_str += " !";
                } else {
                    if (opts.show_cur) {
                        item.cur_str = format_sensor_number(
                            item.sample->second.value * scale + offset,
                            item.sel.precision, unit, unit_in_value);
                        if (is_alarm) item.cur_str += " !";
                    }
                    if (opts.show_min && item.sample->second.minimum) {
                        item.min_str = format_sensor_number(
                            *item.sample->second.minimum * scale + offset,
                            item.sel.precision, unit, unit_in_value && !opts.show_cur);
                    }
                    if (opts.show_max && item.sample->second.maximum) {
                        item.max_str = format_sensor_number(
                            *item.sample->second.maximum * scale + offset,
                            item.sel.precision, unit, unit_in_value && !opts.show_cur);
                    }
                    if (opts.show_avg && item.sample->second.average) {
                        item.avg_str = format_sensor_number(
                            *item.sample->second.average * scale + offset,
                            item.sel.precision, unit, unit_in_value && !opts.show_cur);
                    }
                }
            }
            if (item.sel.graph && item.sample &&
                item.sample->first.kind == hardware_sensors::SensorKind::measurement) {
                const auto hist = hardware_sensors::history(item.sel.id);
                if (hist.size() >= 2) {
                    item.plot_pts.assign(hist.begin(), hist.end());
                    const auto [mn, mx] = std::minmax_element(item.plot_pts.begin(), item.plot_pts.end());
                    item.plot_lo = *mn;
                    item.plot_hi = *mx;
                    if (item.plot_hi - item.plot_lo < 0.001f) {
                        item.plot_lo -= 0.5f;
                        item.plot_hi += 0.5f;
                    }
                    item.plot_col = resolve_sensor_color(item.sel, HUDElements.colors.frametime, params.alpha);
                    item.plot_id = "##tblp_" + std::string(item.sel.id);
                    item.has_plot = true;
                }
            }
        }
    }

    sensor_rows += cached.rows_added;
    const size_t idx = cached.next_idx;

    bool any_cur = cached.any_cur;
    bool any_min = cached.any_min;
    bool any_max = cached.any_max;
    bool any_avg = cached.any_avg;
    const bool any_graph = cached.any_graph;

    std::vector<RowItem> perf_items;
    if (include_perf_group && params.fps_display_mode != "classic") {
        std::vector<metric_t> fps_snaps = fpsmetrics ? fpsmetrics->copy_metrics() : std::vector<metric_t>{};
        const auto fps_summary = fpsmetrics ? fpsmetrics->get_summary() : fps_window_summary{};
        auto find_metric = [&](std::string_view name) -> const metric_t* {
            for (const auto& m : fps_snaps) {
                if (m.name == name)
                    return &m;
            }
            return nullptr;
        };
        const metric_t* m_avg = find_metric("AVG");
        const metric_t* m_min = find_metric("MIN");
        const metric_t* m_max = find_metric("MAX");
        const metric_t* m_ft_min = find_metric("FT_MIN");
        const metric_t* m_ft_max = find_metric("FT_MAX");
        const metric_t* m_ft_avg = find_metric("FT_AVG");

        if (params.enabled[OVERLAY_PARAM_ENABLED_fps] || m_avg || m_min || m_max) {
            RowItem row;
            row.group = "Performance";
            row.label = "FPS";
            row.unit_str = "FPS";
            row.lbl_col = HUDElements.colors.sensor_label;
            const bool have_cur_fps = params.enabled[OVERLAY_PARAM_ENABLED_fps] && any_cur &&
                std::isfinite(HUDElements.sw_stats->fps) && HUDElements.sw_stats->fps > 0.0;
            ImVec4 fps_col = HUDElements.colors.fps_value;
            if (have_cur_fps && params.enabled[OVERLAY_PARAM_ENABLED_fps_color_change]) {
                struct LOAD_DATA fps_data = {
                    HUDElements.colors.fps_value_low,
                    HUDElements.colors.fps_value_med,
                    HUDElements.colors.fps_value_high,
                    params.fps_value[0],
                    params.fps_value[1]
                };
                fps_col = change_on_load_temp(fps_data, int(HUDElements.sw_stats->fps));
            }
            row.cur_col = fps_col;
            row.min_col = HUDElements.colors.sensor_min;
            row.max_col = HUDElements.colors.sensor_max;
            row.avg_col = HUDElements.colors.sensor_avg;
            if (params.enabled[OVERLAY_PARAM_ENABLED_fps] && any_cur)
                row.cur_str = have_cur_fps ? format_fps_value(HUDElements.sw_stats->fps, unit_in_value) : "N/A";
            else
                row.cur_str = "-";

            if (m_min)
                row.min_str = (std::isfinite(m_min->value) && m_min->value > 0.f)
                    ? format_fps_value(m_min->value, unit_in_value && !any_cur)
                    : "N/A";
            else
                row.min_str = "-";

            if (m_max)
                row.max_str = (std::isfinite(m_max->value) && m_max->value > 0.f)
                    ? format_fps_value(m_max->value, unit_in_value && !any_cur)
                    : "N/A";
            else
                row.max_str = "-";

            if (m_avg)
                row.avg_str = (std::isfinite(m_avg->value) && m_avg->value > 0.f)
                    ? format_fps_value(m_avg->value, unit_in_value && !any_cur)
                    : "N/A";
            else
                row.avg_str = "-";

            perf_items.push_back(std::move(row));
        }

        if (params.enabled[OVERLAY_PARAM_ENABLED_frametime] || m_ft_min || m_ft_max || m_ft_avg) {
            RowItem row;
            row.group = "Performance";
            row.label = unit_in_label ? "Frametime (ms)" : "Frametime";
            row.unit_str = "ms";
            row.lbl_col = HUDElements.colors.sensor_label;
            row.cur_col = HUDElements.colors.frametime_value;
            row.min_col = HUDElements.colors.sensor_min;
            row.max_col = HUDElements.colors.sensor_max;
            row.avg_col = HUDElements.colors.sensor_avg;
            const double cur_ft = (std::isfinite(HUDElements.sw_stats->fps) && HUDElements.sw_stats->fps > 0.0)
                ? (1000.0 / HUDElements.sw_stats->fps)
                : (frametime_valid_count > 0 && std::isfinite(frametime) && frametime > 0.f ? static_cast<double>(frametime) : 0.0);
            if (any_cur)
                row.cur_str = cur_ft > 0.0
                    ? fmt::format(unit_in_value ? "{:.1f} ms" : "{:.1f}", cur_ft)
                    : "N/A";
            else
                row.cur_str = "-";

            if (m_ft_min)
                row.min_str = (std::isfinite(m_ft_min->value) && m_ft_min->value > 0.f)
                    ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", m_ft_min->value)
                    : "N/A";
            else if (params.fps_metrics.empty())
                row.min_str = (fps_summary.count > 0 && std::isfinite(fps_summary.ft_min))
                    ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", fps_summary.ft_min)
                    : (frametime_valid_count > 0 ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", min_frametime) : "N/A");
            else
                row.min_str = "-";

            if (m_ft_max)
                row.max_str = (std::isfinite(m_ft_max->value) && m_ft_max->value > 0.f)
                    ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", m_ft_max->value)
                    : "N/A";
            else if (params.fps_metrics.empty())
                row.max_str = (fps_summary.count > 0 && std::isfinite(fps_summary.ft_max))
                    ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", fps_summary.ft_max)
                    : (frametime_valid_count > 0 ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", max_frametime) : "N/A");
            else
                row.max_str = "-";

            if (m_ft_avg)
                row.avg_str = (std::isfinite(m_ft_avg->value) && m_ft_avg->value > 0.f)
                    ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", m_ft_avg->value)
                    : "N/A";
            else if (params.fps_metrics.empty())
                row.avg_str = (fps_summary.count > 0 && std::isfinite(fps_summary.ft_avg))
                    ? fmt::format((unit_in_value && !any_cur) ? "{:.1f} ms" : "{:.1f}", fps_summary.ft_avg)
                    : "N/A";
            else
                row.avg_str = "-";

            perf_items.push_back(std::move(row));
        }

        for (const auto& m : fps_snaps) {
            if (m.percentile <= 0.0)
                continue;
            RowItem row;
            row.group = "Performance";
            row.label = unit_in_label ? (m.display_name + " (FPS)") : m.display_name;
            row.unit_str = "FPS";
            row.lbl_col = HUDElements.colors.sensor_label;
            row.cur_col = HUDElements.colors.fps_value;
            row.min_col = HUDElements.colors.sensor_min;
            row.max_col = HUDElements.colors.sensor_max;
            row.avg_col = HUDElements.colors.sensor_avg;
            const std::string val_str = (std::isfinite(m.value) && m.value > 0.f)
                ? format_fps_value(m.value, unit_in_value)
                : "N/A";
            row.cur_str = any_cur ? val_str : "-";
            row.min_str = (!any_cur && any_min) ? val_str : "-";
            row.max_str = (!any_cur && !any_min && any_max) ? val_str : "-";
            row.avg_str = (!any_cur && !any_min && !any_max && any_avg) ? val_str : "-";
            perf_items.push_back(std::move(row));
        }

        if (params.enabled[OVERLAY_PARAM_ENABLED_duration]) {
            const auto elapsedTime = HUDElements.get_session_elapsed();
            const int total_secs = std::max(0, static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(elapsedTime).count()));
            const int hours = total_secs / 3600;
            const int minutes = (total_secs / 60) % 60;
            const int seconds = total_secs % 60;
            RowItem row;
            row.group = "Performance";
            row.label = "Session";
            row.unit_str = "";
            row.lbl_col = HUDElements.colors.sensor_label;
            row.cur_col = HUDElements.colors.sensor_cur;
            row.min_col = HUDElements.colors.sensor_min;
            row.max_col = HUDElements.colors.sensor_max;
            row.avg_col = HUDElements.colors.sensor_avg;
            const std::string dur_str = fmt::format("{:02d}:{:02d}:{:02d}", hours, minutes, seconds);
            row.cur_str = any_cur ? dur_str : "";
            row.min_str = (!any_cur && any_min) ? dur_str : "";
            row.max_str = (!any_cur && !any_min && any_max) ? dur_str : "";
            row.avg_str = (!any_cur && !any_min && !any_max && any_avg) ? dur_str : "";
            perf_items.push_back(std::move(row));
        }
    }

    if (cached.items.empty() && perf_items.empty())
        return idx;

    if (!any_cur && !any_min && !any_max && !any_avg)
        any_cur = true;

    struct GroupBucket {
        std::string name;
        std::string upper_name;
        std::vector<const RowItem*> rows;
    };
    std::vector<GroupBucket> groups;
    if (!perf_items.empty()) {
        GroupBucket perf_grp{"Performance", "PERFORMANCE", {}};
        for (const auto& pitem : perf_items)
            perf_grp.rows.push_back(&pitem);
        groups.push_back(std::move(perf_grp));
    }
    for (const auto& item : cached.items) {
        auto it = std::find_if(groups.begin(), groups.end(),
            [&](const GroupBucket& g) { return g.name == item.group; });
        if (it == groups.end()) {
            std::string up = item.group;
            std::transform(up.begin(), up.end(), up.begin(), ::toupper);
            groups.push_back({item.group, std::move(up), {&item}});
        } else {
            it->rows.push_back(&item);
        }
    }

    const unsigned num_cols = std::min<unsigned>(
        std::clamp(params.sensor_columns, 1u, 4u),
        static_cast<unsigned>(groups.size()));

    std::vector<std::vector<const GroupBucket*>> columns(num_cols);
    std::vector<size_t> col_heights(num_cols, 0);
    for (const auto& g : groups) {
        auto min_it = std::min_element(col_heights.begin(), col_heights.end());
        const size_t c = static_cast<size_t>(std::distance(col_heights.begin(), min_it));
        columns[c].push_back(&g);
        col_heights[c] += g.rows.size() + 2;
    }

    const int stat_col_count = (any_cur ? 1 : 0) + (any_min ? 1 : 0) + (any_max ? 1 : 0) + (any_avg ? 1 : 0);
    const int total_table_cols = 1 + (unit_in_col ? 1 : 0) + stat_col_count + (any_graph ? 1 : 0);

    ImFont* sensor_font = HUDElements.sw_stats->font_sensor
        ? HUDElements.sw_stats->font_sensor
        : HUDElements.sw_stats->font_secondary;
    ImFont* group_font = HUDElements.sw_stats->font_sensor_group
        ? HUDElements.sw_stats->font_sensor_group
        : sensor_font;
    ImFont* header_font = HUDElements.sw_stats->font_sensor_header
        ? HUDElements.sw_stats->font_sensor_header
        : sensor_font;

    const bool header_per_group = (params.sensor_header_mode == "group");
    const bool header_per_block = (params.sensor_header_mode == "block");
    const bool show_col_headers = header_per_group || header_per_block;

    const float scale = std::max(0.1f, params.font_scale * HUDElements.dpi_scale);
    const float row_sp = std::clamp(params.sensor_row_spacing, 0.0f, 32.0f) * scale;
    const float col_sp = std::clamp(params.sensor_col_spacing, 2.0f, 64.0f) * scale;
    const float grp_sp = std::clamp(params.sensor_group_spacing, 0.0f, 48.0f) * scale;
    const float cell_pad_x = std::max(1.5f, col_sp * 0.45f);
    const float cell_pad_y = std::max(0.0f, row_sp * 0.35f);
    const float panel_gutter = std::max(col_sp, 8.0f * scale);
    const float outline_pad = (params.enabled[OVERLAY_PARAM_ENABLED_text_outline] && params.text_outline_thickness > 0.0f)
        ? std::ceil(params.text_outline_thickness)
        : (params.enabled[OVERLAY_PARAM_ENABLED_text_shadow] ? std::ceil(std::max(1.0f, 1.25f * scale)) : 1.0f);

    ImGui::PushFont(sensor_font);
    const float plot_w = 48.0f * scale;
    const float plot_h = std::max(10.0f, ImGui::GetTextLineHeight());

    struct PanelColMetrics {
        float w_sensor = 0.0f;
        float w_unit = 0.0f;
        float w_cur = 0.0f;
        float w_min = 0.0f;
        float w_max = 0.0f;
        float w_avg = 0.0f;
        float w_graph = 0.0f;
        float panel_w = 0.0f;
    };
    std::vector<PanelColMetrics> panel_metrics(num_cols);
    float total_grid_w = 0.0f;

    float hdr_w_sensor = 0.0f, hdr_w_unit = 0.0f, hdr_w_cur = 0.0f, hdr_w_min = 0.0f, hdr_w_max = 0.0f, hdr_w_avg = 0.0f;
    if (show_col_headers) {
        ImGui::PopFont();
        ImGui::PushFont(header_font);
        hdr_w_sensor = ImGui::CalcTextSize("Sensor").x;
        hdr_w_unit = unit_in_col ? ImGui::CalcTextSize("Unit").x : 0.0f;
        hdr_w_cur = any_cur ? ImGui::CalcTextSize("Cur").x : 0.0f;
        hdr_w_min = any_min ? ImGui::CalcTextSize("Min").x : 0.0f;
        hdr_w_max = any_max ? ImGui::CalcTextSize("Max").x : 0.0f;
        hdr_w_avg = any_avg ? ImGui::CalcTextSize("Avg").x : 0.0f;
        ImGui::PopFont();
        ImGui::PushFont(sensor_font);
    }

    for (unsigned c = 0; c < num_cols; ++c) {
        auto& m = panel_metrics[c];
        m.w_sensor = hdr_w_sensor;
        m.w_unit = hdr_w_unit;
        m.w_cur = hdr_w_cur;
        m.w_min = hdr_w_min;
        m.w_max = hdr_w_max;
        m.w_avg = hdr_w_avg;
        m.w_graph = any_graph ? (plot_w + 2.0f * outline_pad) : 0.0f;

        float max_title_w = 0.0f;
        ImGui::PopFont();
        ImGui::PushFont(group_font);
        for (const GroupBucket* grp : columns[c]) {
            max_title_w = std::max(max_title_w, ImGui::CalcTextSize(grp->upper_name.c_str()).x + 2.0f * outline_pad);
        }
        ImGui::PopFont();
        ImGui::PushFont(sensor_font);

        for (const GroupBucket* grp : columns[c]) {
            for (const RowItem* item : grp->rows) {
                m.w_sensor = std::max(m.w_sensor, ImGui::CalcTextSize(item->label.c_str()).x);
                if (unit_in_col && !item->unit_str.empty())
                    m.w_unit = std::max(m.w_unit, ImGui::CalcTextSize(item->unit_str.c_str()).x);
                if (any_cur) m.w_cur = std::max(m.w_cur, ImGui::CalcTextSize(item->cur_str.c_str()).x);
                if (any_min) m.w_min = std::max(m.w_min, ImGui::CalcTextSize(item->min_str.c_str()).x);
                if (any_max) m.w_max = std::max(m.w_max, ImGui::CalcTextSize(item->max_str.c_str()).x);
                if (any_avg) m.w_avg = std::max(m.w_avg, ImGui::CalcTextSize(item->avg_str.c_str()).x);
            }
        }
        m.w_sensor = std::ceil(m.w_sensor + 2.0f * outline_pad);
        if (unit_in_col) m.w_unit = std::ceil(m.w_unit + 2.0f * outline_pad);
        if (any_cur) m.w_cur = std::ceil(m.w_cur + 2.0f * outline_pad);
        if (any_min) m.w_min = std::ceil(m.w_min + 2.0f * outline_pad);
        if (any_max) m.w_max = std::ceil(m.w_max + 2.0f * outline_pad);
        if (any_avg) m.w_avg = std::ceil(m.w_avg + 2.0f * outline_pad);

        float tbl_w = m.w_sensor + m.w_unit + m.w_cur + m.w_min + m.w_max + m.w_avg + m.w_graph +
                      cell_pad_x * 2.0f * static_cast<float>(total_table_cols);
        if (max_title_w > tbl_w) {
            m.w_sensor += std::ceil(max_title_w - tbl_w);
            tbl_w = m.w_sensor + m.w_unit + m.w_cur + m.w_min + m.w_max + m.w_avg + m.w_graph +
                    cell_pad_x * 2.0f * static_cast<float>(total_table_cols);
        }
        m.panel_w = std::ceil(tbl_w);
        total_grid_w += m.panel_w + panel_gutter;
    }
    if (out_measured_width)
        *out_measured_width = total_grid_w;

    auto setup_cols = [&](const PanelColMetrics& pm) {
        ImGui::TableSetupColumn("Sensor", ImGuiTableColumnFlags_WidthFixed, pm.w_sensor);
        if (unit_in_col) ImGui::TableSetupColumn("Unit", ImGuiTableColumnFlags_WidthFixed, pm.w_unit);
        if (any_cur) ImGui::TableSetupColumn("Cur", ImGuiTableColumnFlags_WidthFixed, pm.w_cur);
        if (any_min) ImGui::TableSetupColumn("Min", ImGuiTableColumnFlags_WidthFixed, pm.w_min);
        if (any_max) ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthFixed, pm.w_max);
        if (any_avg) ImGui::TableSetupColumn("Avg", ImGuiTableColumnFlags_WidthFixed, pm.w_avg);
        if (any_graph) ImGui::TableSetupColumn("Trend", ImGuiTableColumnFlags_WidthFixed, pm.w_graph);
    };

    auto render_col_header_row = [&]() {
        ImGui::PushFont(header_font);
        ImGui::TableNextRow();
        int col = 0;
        ImGui::TableSetColumnIndex(col++);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + outline_pad);
        HUDElements.TextColored(HUDElements.colors.sensor_header, "%s", "Sensor");
        if (unit_in_col) {
            ImGui::TableSetColumnIndex(col++);
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + outline_pad);
            HUDElements.TextColored(HUDElements.colors.sensor_header, "%s", "Unit");
        }
        if (any_cur) { ImGui::TableSetColumnIndex(col++); table_right_text(HUDElements.colors.sensor_header, "Cur", outline_pad); }
        if (any_min) { ImGui::TableSetColumnIndex(col++); table_right_text(HUDElements.colors.sensor_header, "Min", outline_pad); }
        if (any_max) { ImGui::TableSetColumnIndex(col++); table_right_text(HUDElements.colors.sensor_header, "Max", outline_pad); }
        if (any_avg) { ImGui::TableSetColumnIndex(col++); table_right_text(HUDElements.colors.sensor_header, "Avg", outline_pad); }
        if (any_graph) { ImGui::TableSetColumnIndex(col++); }
        ImGui::PopFont();
    };

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(col_sp, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(panel_gutter * 0.5f, 0.0f));
    if (ImGui::BeginTable("sensor_layout_grid", static_cast<int>(num_cols),
            ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoClip | ImGuiTableFlags_NoSavedSettings)) {
        for (unsigned c = 0; c < num_cols; ++c) {
            const std::string pcol_id = "panel_" + std::to_string(c);
            ImGui::TableSetupColumn(pcol_id.c_str(), ImGuiTableColumnFlags_WidthFixed, panel_metrics[c].panel_w);
        }
        ImGui::TableNextRow();
        for (unsigned c = 0; c < num_cols; ++c) {
            ImGui::TableSetColumnIndex(static_cast<int>(c));
            const auto& pm = panel_metrics[c];

            if (header_per_block && !columns[c].empty()) {
                const std::string blkhdr_id = "stbl_blkhdr_" + std::to_string(c) + "_" + std::to_string(start_idx);
                ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(cell_pad_x, cell_pad_y));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(col_sp, row_sp));
                if (ImGui::BeginTable(blkhdr_id.c_str(), total_table_cols,
                        ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoClip | ImGuiTableFlags_NoSavedSettings)) {
                    setup_cols(pm);
                    render_col_header_row();
                    ImGui::EndTable();
                }
                ImGui::PopStyleVar(2);
                ImGui::Dummy(ImVec2(0.0f, std::max(0.5f, row_sp * 0.15f)));
            }

            for (size_t gi = 0; gi < columns[c].size(); ++gi) {
                if (gi > 0 && grp_sp > 0.0f)
                    ImGui::Dummy(ImVec2(0.0f, grp_sp * 0.65f));

                const GroupBucket* grp = columns[c][gi];
                ImGui::PushFont(group_font);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + outline_pad);
                HUDElements.TextColored(HUDElements.colors.sensor_group, "%s", grp->upper_name.c_str());
                ImGui::PopFont();
                ImGui::Dummy(ImVec2(0.0f, std::max(1.0f, outline_pad * 0.5f + row_sp * 0.15f)));

                const std::string tbl_id = "stbl_" + grp->name + "_" + std::to_string(start_idx);
                ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(cell_pad_x, cell_pad_y));
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(col_sp, row_sp));
                if (ImGui::BeginTable(tbl_id.c_str(), total_table_cols,
                        ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoClip | ImGuiTableFlags_NoSavedSettings)) {
                    setup_cols(pm);

                    if (header_per_group)
                        render_col_header_row();

                    for (const RowItem* item : grp->rows) {
                        ImGui::TableNextRow();
                        int col = 0;
                        ImGui::TableSetColumnIndex(col++);
                        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + outline_pad);
                        HUDElements.TextColored(item->lbl_col, "%s", item->label.c_str());
                        if (unit_in_col) {
                            ImGui::TableSetColumnIndex(col++);
                            if (!item->unit_str.empty()) {
                                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + outline_pad);
                                HUDElements.TextColored(HUDElements.colors.sensor_header, "%s", item->unit_str.c_str());
                            }
                        }

                        if (any_cur) { ImGui::TableSetColumnIndex(col++); table_right_text(item->cur_col, item->cur_str, outline_pad); }
                        if (any_min) { ImGui::TableSetColumnIndex(col++); table_right_text(item->min_col, item->min_str, outline_pad); }
                        if (any_max) { ImGui::TableSetColumnIndex(col++); table_right_text(item->max_col, item->max_str, outline_pad); }
                        if (any_avg) { ImGui::TableSetColumnIndex(col++); table_right_text(item->avg_col, item->avg_str, outline_pad); }
                        if (any_graph) {
                            ImGui::TableSetColumnIndex(col++);
                            if (item->has_plot) {
                                ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                                ImGui::PushStyleColor(ImGuiCol_PlotLines, item->plot_col);
                                ImGui::PlotLines(item->plot_id.c_str(), item->plot_pts.data(),
                                    static_cast<int>(item->plot_pts.size()), 0, nullptr,
                                    item->plot_lo, item->plot_hi, ImVec2(plot_w, plot_h));
                                ImGui::PopStyleColor(2);
                            }
                        }
                    }
                    ImGui::EndTable();
                }
                ImGui::PopStyleVar(2);
            }
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    return idx;
}
#endif

void HudElements::_exec(){
    //const std::string& value = HUDElements.ordered_functions[HUDElements.place].second;
    ImGui::PushFont(HUDElements.sw_stats->font_secondary);
    ImguiNextColumnFirstItem();
    for (auto& item : HUDElements.exec_list){
        if (item.pos == HUDElements.place){
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
                HUDElements.TextColored(HUDElements.colors.text, "%s",item.ret.c_str());
            else
                right_aligned_text(HUDElements.colors.text,HUDElements.ralign_width, "%s", item.ret.c_str());
        }
    }
    ImGui::PopFont();
}

void HudElements::gamemode(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_gamemode]){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "GAMEMODE");
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", HUDElements.gamemode_bol ? "ON" : "OFF");
        ImGui::PopFont();
    }
}

void HudElements::vkbasalt(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_vkbasalt]){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "VKBASALT");
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", HUDElements.vkbasalt_bol ? "ON" : "OFF");
        ImGui::PopFont();
    }
}

void HudElements::battery(){
#ifdef __linux__
    if (Battery_Stats.batt_count > 0) {
        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_battery]) {
            ImguiNextColumnFirstItem();
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact])
                HUDElements.TextColored(HUDElements.colors.battery, "BAT");
            else
                HUDElements.TextColored(HUDElements.colors.battery, "BATT");
            ImguiNextColumnOrNewRow();
            if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_battery_icon]) {
                switch(int(Battery_Stats.current_percent)){
                    case 0 ... 33:
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_QUARTER);
                        break;
                    case 34 ... 66:
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_HALF);
                        break;
                    case 67 ... 97:
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_THREE_QUARTERS);
                        break;
                    case 98 ... 100:
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_FULL);
                        break;
                }
            }
            else {
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.0f", Battery_Stats.current_percent);
                ImGui::SameLine(0,1.0f);
                HUDElements.TextColored(HUDElements.colors.text, "%%");
            }
            if (Battery_Stats.current_watt != 0) {
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_battery_watt]){
                    ImguiNextColumnOrNewRow();
                    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact] && Battery_Stats.current_watt >= 10.0f)
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.0f", Battery_Stats.current_watt);
                    else
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", Battery_Stats.current_watt);
                    ImGui::SameLine(0,1.0f);
                    ImGui::PushFont(HUDElements.sw_stats->font_small);
                    HUDElements.TextColored(HUDElements.colors.text, "W");
                    ImGui::PopFont();
                }
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_battery_time]) {
                    float hours;
                    float minutes;
                    minutes = std::modf(Battery_Stats.remaining_time, &hours);
                    minutes *= 60;
                    char time_buffer[32];
                    snprintf(time_buffer, sizeof(time_buffer), "%02d:%02d", static_cast<int>(hours), static_cast<int>(minutes));

                    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
                        ImGui::TableNextRow();
                        ImGui::NextColumn();
                        ImGui::PushFont(HUDElements.sw_stats->font_small);
                        ImGuiTableSetColumnIndex(0);
                        HUDElements.TextColored(HUDElements.colors.text, "%s", "Remaining Time");
                        ImGui::PopFont();
                        ImGuiTableSetColumnIndex(2);
                    } else {
                        if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
                            ImguiNextColumnOrNewRow();

                        ImguiNextColumnOrNewRow();
                    }
                    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact])
                        ImGuiTableSetColumnIndex(0);

                    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", time_buffer);
                }
            } else {
                ImguiNextColumnOrNewRow();
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_PLUG);
            }
        }

    }
#endif
}

void HudElements::gamescope_fsr(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fsr] && HUDElements.g_fsrUpscale >= 0) {
        ImguiNextColumnFirstItem();
        string FSR_TEXT;
        ImVec4 FSR_COLOR;
        if (HUDElements.g_upscaling){
            FSR_TEXT = "ON";
            FSR_COLOR = HUDElements.colors.fps_value_high;
        } else {
            FSR_TEXT = "OFF";
            FSR_COLOR = HUDElements.colors.fps_value_low;
        }

        HUDElements.TextColored(HUDElements.colors.engine, "%s", HUDElements.g_wantedUpscaler.c_str());
        ImguiNextColumnOrNewRow();
        right_aligned_text(FSR_COLOR, HUDElements.ralign_width, "%s", FSR_TEXT.c_str());
        if (HUDElements.g_upscalerSharpens){
            if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hide_fsr_sharpness]) {
                ImguiNextColumnOrNewRow();
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", HUDElements.g_fsrSharpness);
                ImGui::SameLine(0,1.0f);
                ImGui::PushFont(HUDElements.sw_stats->font_small);
                HUDElements.TextColored(HUDElements.colors.text, "Sharp");
                ImGui::PopFont();
            }
        }
    }
}

void HudElements::gamescope_frame_timing(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_debug]) {
        static std::vector<float>::iterator min, max;
        static double min_time = 0.0f;
        static double max_time = 50.0f;
        if (HUDElements.gamescope_debug_app.size() > 0 && HUDElements.gamescope_debug_app.back() > -1){
            auto min = std::min_element(HUDElements.gamescope_debug_app.begin(),
                                        HUDElements.gamescope_debug_app.end());
            auto max = std::max_element(HUDElements.gamescope_debug_app.begin(),
                                        HUDElements.gamescope_debug_app.end());

            ImGui::PushFont(HUDElements.sw_stats->font_small);
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
            HUDElements.TextColored(HUDElements.colors.engine, "%s", "App");
            ImGui::TableSetColumnIndex(ImGui::TableGetColumnCount() - 1);
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width * 1.3, "min: %.1fms, max: %.1fms", min[0], max[0]);
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y / 2));
            ImguiNextColumnFirstItem();
            ImGui::PopFont();
            char hash[40];
            snprintf(hash, sizeof(hash), "##%s", overlay_param_names[OVERLAY_PARAM_ENABLED_frame_timing]);
            HUDElements.sw_stats->stat_selector = OVERLAY_PLOTS_frame_timing;
            HUDElements.sw_stats->time_dividor = 1000000.0f; /* ns -> ms */

            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            if (ImGui::BeginChild("gamescope_app_window", ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50))) {
                ImGui::PlotLines("gamescope debug lines", HUDElements.gamescope_debug_app.data(),
                        HUDElements.gamescope_debug_app.size(), 0,
                        NULL, min_time, max_time,
                            ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50));
            }
            ImGui::PopStyleColor();
            ImGui::EndChild();
        }
        if (HUDElements.gamescope_debug_latency.size() > 0 && HUDElements.gamescope_debug_latency.back() > -1){
            ImguiNextColumnOrNewRow();
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            HUDElements.TextColored(HUDElements.colors.engine, "%s", "Latency");
            ImGui::TableNextRow();
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
            min = std::min_element(HUDElements.gamescope_debug_latency.begin(),
                                   HUDElements.gamescope_debug_latency.end());
            max = std::max_element(HUDElements.gamescope_debug_latency.begin(),
                                   HUDElements.gamescope_debug_latency.end());
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width * 1.3, "min: %.1fms, max: %.1fms", min[0], max[0]);
            ImGui::PopFont();
            ImguiNextColumnFirstItem();
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_PlotLines, ImVec4(0,0,1,1));
            if (ImGui::BeginChild("gamescope_latency_window", ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50))) {
                ImGui::PlotLines("gamescope debug latency lines", HUDElements.gamescope_debug_latency.data(),
                        HUDElements.gamescope_debug_latency.size(), 0,
                        NULL, min_time, max_time,
                        ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50));
            }
            ImGui::PopStyleColor(2);
            ImGui::EndChild();
        }
    }
}

void HudElements::device_battery()
{
#ifdef __linux__
    std::unique_lock<std::mutex> l(device_lock);
    if (!HUDElements.params->device_battery.empty()) {
        if (device_found) {
            for (int i = 0; i < device_count; i++) {
                std::string battery = device_data[i].battery;
                std::string name = device_data[i].name;
                std::string battery_percent = device_data[i].battery_percent;
                bool report_percent = device_data[i].report_percent;
                bool charging = device_data[i].is_charging;

                ImguiNextColumnFirstItem();
                ImGui::PushFont(HUDElements.sw_stats->font_secondary);
                HUDElements.TextColored(HUDElements.colors.engine, "%s", name.c_str());
                ImguiNextColumnOrNewRow();
                if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_device_battery_icon]) {
                    if (charging)
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_USB);
                    else {
                        if (battery == "Full")
                            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_FULL);
                        else if (battery == "High")
                            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_THREE_QUARTERS);
                        else if (battery == "Normal")
                            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_HALF);
                        else if (battery == "Low")
                            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_BATTERY_QUARTER);
                        else if (battery == "Unknown")
                            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_USB);
                    }
                }
                else {
                    if (charging)
                        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_USB);
                    else if (report_percent) {
                        right_aligned_text(HUDElements.colors.text,HUDElements.ralign_width, "%s", battery_percent.c_str());
                        ImGui::SameLine(0,1.0f);
                        HUDElements.TextColored(HUDElements.colors.text, "%%");
                    }
                    else {
                        if (battery == "Unknown")
                            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", ICON_FK_USB);
                        else
                            right_aligned_text(HUDElements.colors.text,HUDElements.ralign_width, "%s", battery.c_str());
                    }
                }
                if (device_count > 1 && !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
                    ImGui::TableNextRow();
                ImGui::PopFont();
            }
        }
    }
#endif
}

void HudElements::frame_count(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_frame_count]){
        ImguiNextColumnFirstItem();
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        HUDElements.TextColored(HUDElements.colors.engine, "Frame Count");
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%" PRIu64, HUDElements.sw_stats->n_frames);
        ImGui::PopFont();
    }
}

void HudElements::fan(){
    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fan])
        return;

    int fan_speed = cpuStats.GetPlatformFanSpeed();
    if (fan_speed != -1) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "FAN");
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text,HUDElements.ralign_width, "%i", fan_speed);
        ImGui::SameLine(0, 1.0f);
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.text, "RPM");
        ImGui::PopFont();
    }
}

void HudElements::throttling_status(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_throttling_status] && gpus){
        auto gpu = gpus->active_gpu();
        if (!gpu)
            return;

        if ((gpu->metrics.is_power_throttled || gpu->metrics.is_current_throttled || gpu->metrics.is_temp_throttled || gpu->metrics.is_other_throttled)){
            ImguiNextColumnFirstItem();
            HUDElements.TextColored(HUDElements.colors.engine, "%s", "Throttling");
            ImguiNextColumnOrNewRow();
            ImguiNextColumnOrNewRow();
            if (gpu->metrics.is_power_throttled)
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "Power");
            if (gpu->metrics.is_current_throttled)
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "Current");
            if (gpu->metrics.is_temp_throttled)
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "Temp");
            if (gpu->metrics.is_other_throttled)
                right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "Other");
        }
    }
}

void HudElements::duration(){
    ImGui::PushFont(HUDElements.sw_stats->font_secondary);
    ImguiNextColumnFirstItem();
    HUDElements.TextColored(HUDElements.colors.engine, "%s", "Session");
    ImguiNextColumnOrNewRow();
    const auto elapsedTime = HUDElements.get_session_elapsed();
    const int total_secs = std::max(0, static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(elapsedTime).count()));
    const int hours = total_secs / 3600;
    const int minutes = (total_secs / 60) % 60;
    const int seconds = total_secs % 60;
    const float off_x = std::max(HUDElements.ralign_width * 1.5f, ImGui::CalcTextSize("00:00:00").x);
    right_aligned_text(HUDElements.colors.text, off_x, "%02d:%02d:%02d", hours, minutes, seconds);
    ImGui::PopFont();
}

void HudElements::graphs(){
    ImguiNextColumnFirstItem();
    ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
    const std::string& value = HUDElements.ordered_functions[HUDElements.place].value;
    assert(kMaxGraphEntries >= graph_data.size());
    std::vector<float> arr(kMaxGraphEntries - graph_data.size());

    ImGui::PushFont(HUDElements.sw_stats->font_small);
    if (value == "cpu_load"){
        for (auto& it : graph_data){
            arr.push_back(float(it.cpu_load));
        }
        HUDElements.max = 100;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "CPU Load");
    }

    if (value == "gpu_load"){
        for (auto& it : graph_data){
            arr.push_back(float(it.gpu_load));
        }
        HUDElements.max = 100;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "GPU Load");
    }

    if (value == "cpu_temp"){
        for (auto& it : graph_data){
            arr.push_back(float(it.cpu_temp));
        }
        if (int(arr.back()) > HUDElements.cpu_temp_max)
            HUDElements.cpu_temp_max = arr.back();

        HUDElements.max = HUDElements.cpu_temp_max;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "CPU Temp");
    }

    if (value == "gpu_temp"){
        for (auto& it : graph_data){
            arr.push_back(float(it.gpu_temp));
        }
        if (int(arr.back()) > HUDElements.gpu_temp_max)
            HUDElements.gpu_temp_max = arr.back();

        HUDElements.max = HUDElements.gpu_temp_max;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "GPU Temp");
    }

    if (value == "gpu_core_clock"){
        for (auto& it : graph_data){
            arr.push_back(float(it.gpu_core_clock));
        }
        if (int(arr.back()) > HUDElements.gpu_core_max)
            HUDElements.gpu_core_max = arr.back();

        HUDElements.max = HUDElements.gpu_core_max;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "GPU Core Clock");
    }

    if (value == "gpu_mem_clock"){
        for (auto& it : graph_data){
            arr.push_back(float(it.gpu_mem_clock));
        }
        if (int(arr.back()) > HUDElements.gpu_mem_max)
            HUDElements.gpu_mem_max = arr.back();

        HUDElements.max = HUDElements.gpu_mem_max;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "GPU Mem Clock");
    }

    if (value == "vram" && gpus){
        for (auto& it : graph_data){
            arr.push_back(float(it.gpu_vram_used));
        }

        auto gpu = gpus->active_gpu();
        if (!gpu)
            return;

        HUDElements.max = gpu->metrics.memoryTotal;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "VRAM");
    }
#ifdef __linux__
    if (value == "ram"){

        for (auto& it : graph_data){
            arr.push_back(float(it.ram_used));
        }

        HUDElements.max = memmax;
        HUDElements.min = 0;
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "RAM");
    }
#endif
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f,5.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const std::string graph_label = "##graph_" + value;
    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_histogram]){
        ImGui::PlotLines(graph_label.c_str(), arr.data(),
                arr.size(), 0,
                NULL, HUDElements.min, HUDElements.max,
                ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50));
    } else {
        ImGui::PlotHistogram(graph_label.c_str(), arr.data(),
            arr.size(), 0,
            NULL, HUDElements.min, HUDElements.max,
            ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50));
    }
    ImGui::Dummy(ImVec2(0.0f,5.0f));
    ImGui::PopStyleColor(1);
}

void HudElements::exec_name(){
    if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_exec_name]){
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "Exe name");
        ImguiNextColumnOrNewRow();
        ImVec2 text_size = ImGui::CalcTextSize(global_proc_name.c_str());
        right_aligned_text(HUDElements.colors.text, text_size.x, global_proc_name.c_str());
        ImGui::PopFont();
    }
}

void HudElements::fps_metrics(){
    if (!fpsmetrics)
        return;
    if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
        !HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_fps_only] &&
        HUDElements.params->fps_display_mode == "table")
        return;

    for (auto& metric : fpsmetrics->copy_metrics()){
        if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
            ImGui::TableNextRow();

        ImVec4 val_col = metric.milliseconds
            ? HUDElements.colors.frametime_value
            : HUDElements.colors.fps_value;

        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", metric.display_name.c_str());
        ImguiNextColumnOrNewRow();
        if (std::isfinite(metric.value)) {
            if (metric.milliseconds) {
                right_aligned_text(val_col, HUDElements.ralign_width, "%.2f", metric.value);
            } else {
                const std::string fps_str = format_fps_value(metric.value, false);
                right_aligned_text(val_col, HUDElements.ralign_width, "%s", fps_str.c_str());
            }
        } else {
            right_aligned_text(val_col, HUDElements.ralign_width, "%s", "N/A");
        }
        ImGui::SameLine(0, 1.0f);
        if(!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hide_fps_superscript]){
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            if (std::isfinite(metric.value))
                HUDElements.TextColored(val_col, "%s", metric.milliseconds ? "ms" : "FPS");
            ImGui::PopFont();
        }
        ImguiNextColumnOrNewRow();
    }
}

void HudElements::hdr() {
    if (HUDElements.hdr_status > 0) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "HDR");
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.fps_value_high, HUDElements.ralign_width, "ON");
    }
}

void HudElements::refresh_rate() {
    if (HUDElements.refresh > 0 || HUDElements.scanout_refresh > 0) {
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "Display Hz");
        ImguiNextColumnOrNewRow();
        // gamescope measures the panel's real rate, which VRR moves away from the mode's.
        if (HUDElements.scanout_refresh > 0)
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.1f", HUDElements.scanout_refresh);
        else
            right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%i", HUDElements.refresh);
        ImGui::PopFont();
    }
}

void HudElements::winesync() {
    static std::unique_ptr<WineSync> winesync_ptr = nullptr;
    if (!winesync_ptr)
        winesync_ptr = std::make_unique<WineSync>();

    if (winesync_ptr->valid()) {
        winesync_ptr->set_pid(HUDElements.g_gamescopePid);
        ImGui::PushFont(HUDElements.sw_stats->font_secondary);
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "WSYNC");
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", winesync_ptr->get_method());
        ImGui::PopFont();
    }
}

void HudElements::present_mode() {
    ImguiNextColumnFirstItem();
    ImGui::PushFont(HUDElements.sw_stats->font_secondary);
    const char* title;

    if (HUDElements.is_vulkan)
        title = "Present Mode";
    else
        title = "VSYNC";

    HUDElements.TextColored(HUDElements.colors.engine, "%s", title);
    ImguiNextColumnOrNewRow();

    // Jump a column if title is overflowing
    if (ImGuiTextOverflow(title))
        ImguiNextColumnOrNewRow();


    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width * 2.0f, "%s\n", HUDElements.get_present_mode().c_str());

    ImGui::PopFont();
}

void HudElements::network() {
#ifdef __linux__
    if (HUDElements.net && HUDElements.net->should_reset)
        HUDElements.net.reset(new Net);

    if (!HUDElements.net)
        HUDElements.net = std::make_unique<Net>();

    for (auto& iface : HUDElements.net->interfaces){
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.network, "%.8s", iface.name.c_str());
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.0f", iface.txBps / 1000.f);
        ImGui::SameLine(0,1.0f);
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.text, "KB/s %s", ICON_FK_ARROW_UP);
        ImGui::PopFont();
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%.0f", iface.rxBps / 1000.f);
        ImGui::SameLine(0,1.0f);
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.text, "KB/s %s", ICON_FK_ARROW_DOWN);
        ImGui::PopFont();
    }
#endif
}

void HudElements::_display_session() {
    if (not HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_display_server])
        return;

    ImGui::PushFont(HUDElements.sw_stats->font_secondary);
    ImguiNextColumnFirstItem();

    const char* title = "Display Server";
    HUDElements.TextColored(HUDElements.colors.engine, "%s", title);
    ImguiNextColumnOrNewRow();

    // Jump a column if title is overflowing
    if (ImGuiTextOverflow(title))
        ImguiNextColumnOrNewRow();

    static std::map<display_servers, std::string> servers {
        {WAYLAND, {"WAYLAND"}},
        {XWAYLAND, {"XWAYLAND"}},
        {XORG, {"XORG"}}
    };
    right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width * 1.5f, "%s", servers[HUDElements.display_server].c_str());
    ImGui::PopFont();
}

void HudElements::fex_stats()
{
#ifdef HAVE_FEX
    if (!HUDElements.params->fex_stats.enabled) {
        return;
    }

    auto status = fex::get_fex_status();
    if (!status) {
        // If FEX isn't found then status won't be set. Skip displaying anything.
        return;
    }

    ImGui::PushFont(HUDElements.sw_stats->font_small);

    if (HUDElements.params->fex_stats.status) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "FEX");
        ImguiNextColumnOrNewRow();
        ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", status);
    }

    if (!fex::is_fex_pid_found()) {
        ImGui::PopFont();
        return;
    }

    if (HUDElements.params->fex_stats.app_type) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "Type");
        ImguiNextColumnOrNewRow();
        ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%s", fex::get_fex_app_type());
    }

    if (HUDElements.params->fex_stats.sigbus_counts) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "SIGBUS");
        ImguiNextColumnOrNewRow();
        ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%" PRIu64 " - %.0f avg/s", fex::sigbus_counts.Count(), fex::sigbus_counts.Avg());
    }

    if (HUDElements.params->fex_stats.smc_counts) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "SMC");
        ImguiNextColumnOrNewRow();
        ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%" PRIu64 " - %.0f avg/s", fex::smc_counts.Count(), fex::smc_counts.Avg());
    }

    if (HUDElements.params->fex_stats.softfloat_counts) {
        ImguiNextColumnFirstItem();
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "Softfloat");
        ImguiNextColumnOrNewRow();
        ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
        ImguiNextColumnOrNewRow();
        right_aligned_text(HUDElements.colors.text, HUDElements.ralign_width, "%" PRIu64 " - %.0f avg/s", fex::softfloat_counts.Count(), fex::softfloat_counts.Avg());
    }

    ImGui::PopFont();

    ImguiNextColumnFirstItem();
    ImGui::Dummy(ImVec2(0.0f, real_font_size.y));

    if (HUDElements.params->fex_stats.hot_threads) {
        // Draw hot threads
        bool Warning = false;
        ImVec4 WarningColor;

        for (auto it : fex::fex_max_thread_loads){
            if (it >= 75.0) {
                Warning = true;
                WarningColor = ImVec4(1.0f, 0.0f, 0.0f, 1.0f);
            }
            else if (it >= 50.0) {
                Warning = true;
                WarningColor = ImVec4(1.0f, 1.0f, 0.0f, 1.0f);
            }
        }

        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "FEX JIT top loaded threads");
        ImGui::PopFont();

        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        if (Warning) {
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, WarningColor);
        }

        ImGui::PlotHistogram("##fex_hot_threads", fex::fex_max_thread_loads.data(),
            fex::fex_max_thread_loads.size(), 0,
            NULL, 0, 100,
            ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50));
        ImGui::PopStyleColor(1 + (Warning ? 1 : 0));
    }

    if (HUDElements.params->fex_stats.jit_load) {
        ImGui::PushFont(HUDElements.sw_stats->font_small);
        HUDElements.TextColored(HUDElements.colors.engine, "%s", "FEX JIT Load");
        ImGui::PopFont();

        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

        ImGui::PlotLines("##fex_jit_load", fex::fex_load_data.data(),
            fex::fex_load_data.size(), 0,
            NULL, 0, 100,
            ImVec2((ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x), 50));
        ImGui::PopStyleColor(1);
    }
#endif //HAVE_FEX
}

void HudElements::ftrace() {
#ifdef HAVE_FTRACE
    if (!HUDElements.params->ftrace.enabled || !FTrace::object)
        return;

    float width = (ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x);
    float height = 100;

    for (auto& tp : FTrace::object->tracepoints()) {
        switch (tp->type) {
        case FTrace::TracepointType::Histogram:
        case FTrace::TracepointType::LineGraph:
        {
            char hash[40];
            snprintf(hash, sizeof(hash), "##%s", tp->name.c_str());

            ImGui::TableNextRow();
            ImguiNextColumnFirstItem();
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
            HUDElements.TextColored(HUDElements.colors.text, "ftrace %s: %s",
                                    tp->type == FTrace::TracepointType::Histogram ? "histogram" : "line graph",
                                    tp->name.c_str());
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y / 2));
            if (tp->type == FTrace::TracepointType::LineGraph) {
               HUDElements.TextColored(HUDElements.colors.text, "    parameter: %s", tp->field_name.c_str());
               ImGui::Dummy(ImVec2(0.0f, real_font_size.y / 2));
            }
            ImGui::PopFont();
            if (ImGui::BeginChild(tp->name.c_str(), ImVec2(width, height), false, ImGuiWindowFlags_NoDecoration)) {
                if (tp->type == FTrace::TracepointType::Histogram) {
                    ImGui::PlotHistogram(hash, FTrace::FTrace::get_plot_values, tp.get(), FTrace::Tracepoint::PLOT_DATA_CAPACITY, 0,
                                         NULL, tp->data.plot.range.min, tp->data.plot.range.max, ImVec2(width, height));
                } else {
                    ImGui::PlotLines(hash, FTrace::FTrace::get_plot_values, tp.get(), FTrace::Tracepoint::PLOT_DATA_CAPACITY, 0,
                                         NULL, tp->data.plot.range.min, tp->data.plot.range.max, ImVec2(width, height));
                }
            }
            ImGui::EndChild();
            break;
        }
        case FTrace::TracepointType::Label:
        {
            ImGui::TableNextRow();
            ImguiNextColumnFirstItem();
            ImGui::PushFont(HUDElements.sw_stats->font_small);
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y));
            HUDElements.TextColored(HUDElements.colors.text, "ftrace label: %s:", tp->name.c_str());
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y / 2));
            HUDElements.TextColored(HUDElements.colors.text, "    %s=%s", tp->field_name.c_str(), tp->data.field_value.c_str());
            ImGui::Dummy(ImVec2(0.0f, real_font_size.y / 2));
            ImGui::PopFont();
            break;
        }
        default:
            UNREACHABLE("invalid tracepoint type");
        }
    }
#endif // HAVE_FTRACE
}

void HudElements::sort_elements(const std::pair<std::string, std::string>& option) {
    const auto& param = option.first;
    const auto& value = option.second;

    // Initialize a map of display parameters and their corresponding functions.
    const std::map<std::string, Function> display_params = {
        {"version", {version}},
        {"time", {time}},
        {"gpu_stats", {gpu_stats}},
        {"cpu_stats", {cpu_stats}},
        {"core_load", {core_load}},
        {"io_read", {io_stats}},
        {"io_write", {io_stats}},
        {"arch", {arch}},
        {"wine", {wine}},
        {"procmem", {procmem}},
        {"cgroup_mem", {cgroup_mem}},
        {"gamemode", {gamemode}},
        {"vkbasalt", {vkbasalt}},
        {"engine_version", {engine_version}},
        {"vulkan_driver", {vulkan_driver}},
        {"resolution", {resolution}},
        {"show_fps_limit", {show_fps_limit}},
        {"vram", {vram}},
        {"proc_vram", {proc_vram}},
        {"ram", {ram}},
        {"fps", {fps}},
        {"gpu_name", {gpu_name}},
        {"frame_timing", {frame_timing}},
        {"media_player", {media_player}},
        {"custom_text", {custom_text}},
#ifdef __linux__
        {"sensor", {hardware_sensor}},
#endif
        {"custom_text_center", {custom_text_center}},
        {"exec", {_exec}},
        {"battery", {battery}},
        {"fps_only", {fps_only}},
        {"fsr", {gamescope_fsr}},
        {"debug", {gamescope_frame_timing}},
        {"device_battery", {device_battery}},
        {"frame_count", {frame_count}},
        {"fan", {fan}},
        {"throttling_status", {throttling_status}},
        {"exec_name", {exec_name}},
        {"duration", {duration}},
        {"graphs", {graphs}},
        {"fps_metrics", {fps_metrics}},
        {"hdr", {hdr}},
        {"refresh_rate", {refresh_rate}},
        {"winesync", {winesync}},
        {"present_mode", {present_mode}},
        {"network", {network}},
        {"display_server", {_display_session}},
        {"fex_stats", {fex_stats}},
        {"ftrace", {ftrace}},
    };

    auto check_param = display_params.find(param);
    if (check_param != display_params.end()) {
        const Function& func = check_param->second;

        if (param == "debug") {
            ordered_functions.push_back({gamescope_frame_timing, "gamescope_frame_timing", value});
        } else if (param == "fsr") {
            ordered_functions.push_back({gamescope_fsr, "gamescope_fsr", value});
        } else if (param == "io_read" || param == "io_write") {
            // Don't add twice
            if (std::none_of(ordered_functions.begin(), ordered_functions.end(),
                [](const auto& a) { return a.name == "io_stats"; })) {
                ordered_functions.push_back({io_stats, "io_stats", value});
            }
        } else if (param == "sensor" && (value.empty() || value == "1" ||
                   get_params()->enabled[OVERLAY_PARAM_ENABLED_fps_only])) {
            return;
        } else if (param == "exec") {
            ordered_functions.push_back({_exec, "exec", value});
            exec_list.push_back({int(ordered_functions.size() - 1), value});
        } else if (param == "graphs") {
            auto values = str_tokenize(value);
            for (auto& val : values) {
                if (find(permitted_params.begin(), permitted_params.end(), val) != permitted_params.end()) {
                    ordered_functions.push_back({graphs, "graph: " + val, val});
                } else {
                    SPDLOG_ERROR("Unrecognized graph type: {}", val);
                }
            }
        } else {
            // Use this to always add to the front of the vector
            // ordered_functions.insert(ordered_functions.begin(), std::make_pair(param, value));
            ordered_functions.push_back({func.run, param, value});
        }
    }
    return;
}

void HudElements::legacy_elements(const overlay_params* temp_params){
    string value = "NULL";
    ordered_functions.clear();

    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_time])
        ordered_functions.push_back({time, "time", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_version])
        ordered_functions.push_back({version, "version", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_gpu_stats])
        ordered_functions.push_back({gpu_stats, "gpu_stats", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_cpu_stats])
        ordered_functions.push_back({cpu_stats, "cpu_stats", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_core_load])
        ordered_functions.push_back({core_load, "core_load", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_io_read] || temp_params->enabled[OVERLAY_PARAM_ENABLED_io_write])
        ordered_functions.push_back({io_stats, "io_stats", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_vram])
        ordered_functions.push_back({vram, "vram", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_proc_vram])
        ordered_functions.push_back({proc_vram, "proc_vram", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_ram])
        ordered_functions.push_back({ram, "ram", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_procmem])
        ordered_functions.push_back({procmem, "procmem", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_cgroup_mem])
        ordered_functions.push_back({cgroup_mem, "cgroup_mem", value});
    if (!temp_params->network.empty())
        ordered_functions.push_back({network, "network", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_battery])
        ordered_functions.push_back({battery, "battery", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_fan])
        ordered_functions.push_back({fan, "fan", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_fsr])
        ordered_functions.push_back({gamescope_fsr, "gamescope_fsr", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_hdr])
        ordered_functions.push_back({hdr, "hdr", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_throttling_status])
        ordered_functions.push_back({throttling_status, "throttling_status", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_fps])
        ordered_functions.push_back({fps, "fps", value});
    for (const auto& pair : options) {
        if (pair.first.find("graphs") != std::string::npos) {
            std::stringstream ss(pair.second);
            std::string token;
            while (std::getline(ss, token, ',')){
                ordered_functions.push_back({graphs, "graphs", token});
            }
        }
    }
    if (!temp_params->fps_metrics.empty())
        ordered_functions.push_back({fps_metrics, "fps_metrics", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_fps_only])
        ordered_functions.push_back({fps_only, "fps_only", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_engine_version])
        ordered_functions.push_back({engine_version, "engine_version", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_gpu_name])
        ordered_functions.push_back({gpu_name, "gpu_name", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_vulkan_driver])
        ordered_functions.push_back({vulkan_driver, "vulkan_driver", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_arch])
        ordered_functions.push_back({arch, "arch", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_wine])
        ordered_functions.push_back({wine, "wine", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_frame_timing])
        ordered_functions.push_back({frame_timing, "frame_timing", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_frame_count])
        ordered_functions.push_back({frame_count, "frame_count", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_debug] && !temp_params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
        ordered_functions.push_back({gamescope_frame_timing, "gamescope_frame_timing", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_gamemode])
        ordered_functions.push_back({gamemode, "gamemode", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_vkbasalt])
        ordered_functions.push_back({vkbasalt, "vkbasalt", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_show_fps_limit])
        ordered_functions.push_back({show_fps_limit, "show_fps_limit", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_resolution])
        ordered_functions.push_back({resolution, "resolution", value});
    if (!temp_params->device_battery.empty() )
        ordered_functions.push_back({device_battery, "device_battery", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_media_player])
        ordered_functions.push_back({media_player, "media_player", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_exec_name])
        ordered_functions.push_back({exec_name, "exec_name", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_duration])
        ordered_functions.push_back({duration, "duration", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_winesync])
        ordered_functions.push_back({winesync, "winesync", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_present_mode])
        ordered_functions.push_back({present_mode, "present_mode", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_refresh_rate])
        ordered_functions.push_back({refresh_rate, "refresh_rate", value});
    if (temp_params->enabled[OVERLAY_PARAM_ENABLED_display_server])
        ordered_functions.push_back({_display_session, "display_session", value});
    if (temp_params->fex_stats.enabled)
        ordered_functions.push_back({fex_stats, "fex_stats", value});
#ifdef HAVE_FTRACE
    if (temp_params->ftrace.enabled)
        ordered_functions.push_back({ftrace, "ftrace", value});
#endif
}

void HudElements::update_exec(){
#ifdef __linux__
    // TODO: exec needs a rewrite using as using fork() is not safe in multithread.
    // We should probably use posix_spawn instead.
    // This currently stalls games using feral launcher.
    // For now don't init shell unless we have some exec options.
    if (exec_list.empty())
        return;

    if (!HUDElements.shell)
        HUDElements.shell = std::make_unique<Shell>();

    for(auto& item : exec_list){
        std::string ret = HUDElements.shell->exec(item.value + "\n");
        // use the previous ret if we get bad system call
        if (ret.find("Bad system call") == std::string::npos)
            item.ret = ret;
    }
#endif
}

std::string_view HudElements::get_vulkan_present_mode_short_name(VkPresentModeKHR mode) {
    static constexpr std::string_view prefix = "VK_PRESENT_MODE_";
    static constexpr std::string_view suffix = "_KHR";

    auto name = std::string_view{string_VkPresentModeKHR(mode)};
    name = strip_prefix(name, prefix);
    name = strip_suffix(name, suffix);

    return name;
}

HudElements HUDElements;
