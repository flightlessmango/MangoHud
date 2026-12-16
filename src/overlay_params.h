#pragma once
#ifndef MANGOHUD_OVERLAY_PARAMS_H
#define MANGOHUD_OVERLAY_PARAMS_H

#include <string>
#include <vector>
#include <unordered_map>
#include <cstdint>
#include <condition_variable>
#include <mutex>
#include <map>
#include <optional>
#include <vulkan/vulkan_core.h>
#include "../mangohud-next/render/colors.h"

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#ifndef KeySym
typedef unsigned long KeySym;
#endif

#ifdef HAVE_FTRACE
namespace FTrace {
struct Tracepoint;
}
#endif

#define RGBGetBValue(rgb)   (rgb & 0x000000FF)
#define RGBGetGValue(rgb)   ((rgb >> 8) & 0x000000FF)
#define RGBGetRValue(rgb)   ((rgb >> 16) & 0x000000FF)

#define ToRGBColor(r, g, b, a) ((r << 16) | (g << 8) | (b));

#define OVERLAY_PARAMS                               \
   OVERLAY_PARAM_BOOL(fps)                           \
   OVERLAY_PARAM_BOOL(frame_timing)                  \
   OVERLAY_PARAM_BOOL(core_load)                     \
   OVERLAY_PARAM_BOOL(core_bars)                     \
   OVERLAY_PARAM_BOOL(core_type)                     \
   OVERLAY_PARAM_BOOL(cpu_temp)                      \
   OVERLAY_PARAM_CUSTOM(cpu_custom_temp_sensor)      \
   OVERLAY_PARAM_BOOL(cpu_power)                     \
   OVERLAY_PARAM_BOOL(gpu_temp)                      \
   OVERLAY_PARAM_BOOL(gpu_junction_temp)             \
   OVERLAY_PARAM_BOOL(gpu_mem_temp)                  \
   OVERLAY_PARAM_BOOL(cpu_stats)                     \
   OVERLAY_PARAM_BOOL(gpu_stats)                     \
   OVERLAY_PARAM_BOOL(ram)                           \
   OVERLAY_PARAM_BOOL(ram_temp)                      \
   OVERLAY_PARAM_BOOL(swap)                          \
   OVERLAY_PARAM_BOOL(vram)                          \
   OVERLAY_PARAM_BOOL(proc_vram)                     \
   OVERLAY_PARAM_BOOL(procmem)                       \
   OVERLAY_PARAM_BOOL(procmem_shared)                \
   OVERLAY_PARAM_BOOL(procmem_virt)                  \
   OVERLAY_PARAM_BOOL(cgroup_mem)                    \
   OVERLAY_PARAM_BOOL(time)                          \
   OVERLAY_PARAM_BOOL(full)                          \
   OVERLAY_PARAM_BOOL(read_cfg)                      \
   OVERLAY_PARAM_BOOL(io_read)                       \
   OVERLAY_PARAM_BOOL(io_write)                      \
   OVERLAY_PARAM_BOOL(gpu_mem_clock)                 \
   OVERLAY_PARAM_BOOL(gpu_core_clock)                \
   OVERLAY_PARAM_BOOL(gpu_power)                     \
   OVERLAY_PARAM_BOOL(arch)                          \
   OVERLAY_PARAM_BOOL(media_player)                  \
   OVERLAY_PARAM_BOOL(version)                       \
   OVERLAY_PARAM_BOOL(vulkan_driver)                 \
   OVERLAY_PARAM_BOOL(gpu_name)                      \
   OVERLAY_PARAM_BOOL(engine_version)                \
   OVERLAY_PARAM_BOOL(histogram)                     \
   OVERLAY_PARAM_BOOL(wine)                          \
   OVERLAY_PARAM_BOOL(gpu_load_change)               \
   OVERLAY_PARAM_BOOL(cpu_load_change)               \
   OVERLAY_PARAM_BOOL(core_load_change)              \
   OVERLAY_PARAM_BOOL(graphs)                        \
   OVERLAY_PARAM_BOOL(legacy_layout)                 \
   OVERLAY_PARAM_BOOL(cpu_mhz)                       \
   OVERLAY_PARAM_BOOL(cpu_max_core_load)             \
   OVERLAY_PARAM_BOOL(frametime)                     \
   OVERLAY_PARAM_BOOL(frame_count)                   \
   OVERLAY_PARAM_BOOL(resolution)                    \
   OVERLAY_PARAM_BOOL(show_fps_limit)                \
   OVERLAY_PARAM_BOOL(fps_color_change)              \
   OVERLAY_PARAM_BOOL(custom_text_center)            \
   OVERLAY_PARAM_BOOL(custom_text)                   \
   OVERLAY_PARAM_BOOL(sensor_diagnostics)            \
   OVERLAY_PARAM_BOOL(show_sensors)                  \
   OVERLAY_PARAM_BOOL(sensor_table)                  \
   OVERLAY_PARAM_BOOL(sensor_show_current)           \
   OVERLAY_PARAM_BOOL(sensor_show_min)               \
   OVERLAY_PARAM_BOOL(sensor_show_max)               \
   OVERLAY_PARAM_BOOL(sensor_show_avg)               \
   OVERLAY_PARAM_BOOL(sensor_show_limits)            \
   OVERLAY_PARAM_BOOL(sensor_show_alarms)            \
   OVERLAY_PARAM_BOOL(sensor_show_unavailable)       \
   OVERLAY_PARAM_BOOL(sensor_show_unverified)        \
   OVERLAY_PARAM_CUSTOM(sensor_max_rows)             \
   OVERLAY_PARAM_CUSTOM(sensor_layout)               \
   OVERLAY_PARAM_CUSTOM(sensor_columns)              \
   OVERLAY_PARAM_CUSTOM(sensor_avg_window_ms)        \
   OVERLAY_PARAM_CUSTOM(reset_sensor_metrics)        \
   OVERLAY_PARAM_BOOL(exec)                          \
   OVERLAY_PARAM_BOOL(vkbasalt)                      \
   OVERLAY_PARAM_BOOL(gamemode)                      \
   OVERLAY_PARAM_BOOL(battery)                       \
   OVERLAY_PARAM_BOOL(battery_icon)                  \
   OVERLAY_PARAM_BOOL(fps_only)                      \
   OVERLAY_PARAM_BOOL(fsr)                           \
   OVERLAY_PARAM_BOOL(mangoapp_steam)                \
   OVERLAY_PARAM_BOOL(debug)                         \
   OVERLAY_PARAM_BOOL(device_battery_icon)           \
   OVERLAY_PARAM_BOOL(hide_fsr_sharpness)            \
   OVERLAY_PARAM_BOOL(fan)                           \
   OVERLAY_PARAM_BOOL(throttling_status)             \
   OVERLAY_PARAM_BOOL(throttling_status_graph)       \
   OVERLAY_PARAM_BOOL(fcat)                          \
   OVERLAY_PARAM_BOOL(log_versioning)                \
   OVERLAY_PARAM_BOOL(horizontal)                    \
   OVERLAY_PARAM_BOOL(horizontal_stretch)            \
   OVERLAY_PARAM_BOOL(hud_no_margin)                 \
   OVERLAY_PARAM_BOOL(hud_compact)                   \
   OVERLAY_PARAM_BOOL(battery_watt)                  \
   OVERLAY_PARAM_BOOL(battery_time)                  \
   OVERLAY_PARAM_BOOL(exec_name)                     \
   OVERLAY_PARAM_BOOL(trilinear)                     \
   OVERLAY_PARAM_BOOL(bicubic)                       \
   OVERLAY_PARAM_BOOL(retro)                         \
   OVERLAY_PARAM_BOOL(gpu_fan)                       \
   OVERLAY_PARAM_BOOL(gpu_voltage)                   \
   OVERLAY_PARAM_BOOL(engine_short_names)            \
   OVERLAY_PARAM_BOOL(hide_engine_names)             \
   OVERLAY_PARAM_BOOL(hide_fps_superscript)          \
   OVERLAY_PARAM_BOOL(text_outline)                  \
   OVERLAY_PARAM_BOOL(text_shadow)                   \
   OVERLAY_PARAM_BOOL(temp_fahrenheit)               \
   OVERLAY_PARAM_BOOL(dynamic_frame_timing)          \
   OVERLAY_PARAM_BOOL(duration)                      \
   OVERLAY_PARAM_BOOL(inherit)                       \
   OVERLAY_PARAM_BOOL(hdr)                           \
   OVERLAY_PARAM_BOOL(refresh_rate)                  \
   OVERLAY_PARAM_BOOL(frame_timing_detailed)         \
   OVERLAY_PARAM_BOOL(winesync)                      \
   OVERLAY_PARAM_BOOL(present_mode)                  \
   OVERLAY_PARAM_BOOL(time_no_label)                 \
   OVERLAY_PARAM_BOOL(display_server)                \
   OVERLAY_PARAM_BOOL(cpu_efficiency)                \
   OVERLAY_PARAM_BOOL(gpu_efficiency)                \
   OVERLAY_PARAM_BOOL(flip_efficiency)               \
   OVERLAY_PARAM_BOOL(gpu_power_limit)               \
   OVERLAY_PARAM_BOOL(dx_api)                        \
   OVERLAY_PARAM_BOOL(hud_dpi_scale)                 \
   OVERLAY_PARAM_BOOL(frametime_axis)                \
   OVERLAY_PARAM_BOOL(bottom_info_visible)           \
   OVERLAY_PARAM_BOOL(reset_notification)            \
   OVERLAY_PARAM_BOOL(stats_paused)                  \
   OVERLAY_PARAM_CUSTOM(fps_sampling_period)         \
   OVERLAY_PARAM_CUSTOM(output_folder)               \
   OVERLAY_PARAM_CUSTOM(output_file)                 \
   OVERLAY_PARAM_CUSTOM(font_file)                   \
   OVERLAY_PARAM_CUSTOM(font_file_text)              \
   OVERLAY_PARAM_CUSTOM(font_glyph_ranges)           \
   OVERLAY_PARAM_CUSTOM(no_small_font)               \
   OVERLAY_PARAM_CUSTOM(font_size)                   \
   OVERLAY_PARAM_CUSTOM(font_size_text)              \
   OVERLAY_PARAM_CUSTOM(font_size_secondary)         \
   OVERLAY_PARAM_CUSTOM(sensor_font_size)            \
   OVERLAY_PARAM_CUSTOM(sensor_group_font_size)      \
   OVERLAY_PARAM_CUSTOM(sensor_header_font_size)     \
   OVERLAY_PARAM_CUSTOM(graph_font_size)             \
   OVERLAY_PARAM_CUSTOM(sensor_header_mode)          \
   OVERLAY_PARAM_CUSTOM(sensor_unit_mode)            \
   OVERLAY_PARAM_CUSTOM(fps_display_mode)            \
   OVERLAY_PARAM_CUSTOM(frametime_width)             \
   OVERLAY_PARAM_CUSTOM(frametime_height)            \
   OVERLAY_PARAM_CUSTOM(frametime_line_width)        \
   OVERLAY_PARAM_CUSTOM(frametime_bg_alpha)          \
   OVERLAY_PARAM_CUSTOM(frametime_scale_min)         \
   OVERLAY_PARAM_CUSTOM(frametime_scale_max)         \
   OVERLAY_PARAM_CUSTOM(frametime_samples)           \
   OVERLAY_PARAM_CUSTOM(font_scale)                  \
   OVERLAY_PARAM_CUSTOM(font_scale_media_player)     \
   OVERLAY_PARAM_CUSTOM(position)                    \
   OVERLAY_PARAM_CUSTOM(width)                       \
   OVERLAY_PARAM_CUSTOM(height)                      \
   OVERLAY_PARAM_CUSTOM(no_display)                  \
   OVERLAY_PARAM_CUSTOM(control)                     \
   OVERLAY_PARAM_CUSTOM(fps_limit)                   \
   OVERLAY_PARAM_CUSTOM(fps_limit_method)            \
   OVERLAY_PARAM_CUSTOM(vulkan_present_mode)         \
   OVERLAY_PARAM_CUSTOM(vsync)                       \
   OVERLAY_PARAM_CUSTOM(gl_vsync)                    \
   OVERLAY_PARAM_CUSTOM(gl_size_query)               \
   OVERLAY_PARAM_CUSTOM(gl_bind_framebuffer)         \
   OVERLAY_PARAM_CUSTOM(gl_dont_flip)                \
   OVERLAY_PARAM_CUSTOM(toggle_hud)                  \
   OVERLAY_PARAM_CUSTOM(toggle_hud_position)         \
   OVERLAY_PARAM_CUSTOM(toggle_preset)               \
   OVERLAY_PARAM_CUSTOM(toggle_fps_limit)            \
   OVERLAY_PARAM_CUSTOM(toggle_logging)              \
   OVERLAY_PARAM_CUSTOM(reset_fps_metrics)           \
   OVERLAY_PARAM_CUSTOM(reset_stats)                 \
   OVERLAY_PARAM_CUSTOM(toggle_stats_pause)          \
   OVERLAY_PARAM_CUSTOM(reload_cfg)                  \
   OVERLAY_PARAM_CUSTOM(upload_log)                  \
   OVERLAY_PARAM_CUSTOM(upload_logs)                 \
   OVERLAY_PARAM_CUSTOM(offset_x)                    \
   OVERLAY_PARAM_CUSTOM(offset_y)                    \
   OVERLAY_PARAM_CUSTOM(background_alpha)            \
   OVERLAY_PARAM_CUSTOM(time_format)                 \
   OVERLAY_PARAM_CUSTOM(io_read)                     \
   OVERLAY_PARAM_CUSTOM(io_write)                    \
   OVERLAY_PARAM_CUSTOM(cpu_color)                   \
   OVERLAY_PARAM_CUSTOM(gpu_color)                   \
   OVERLAY_PARAM_CUSTOM(vram_color)                  \
   OVERLAY_PARAM_CUSTOM(ram_color)                   \
   OVERLAY_PARAM_CUSTOM(engine_color)                \
   OVERLAY_PARAM_CUSTOM(frametime_color)             \
   OVERLAY_PARAM_CUSTOM(background_color)            \
   OVERLAY_PARAM_CUSTOM(io_color)                    \
   OVERLAY_PARAM_CUSTOM(text_color)                  \
   OVERLAY_PARAM_CUSTOM(wine_color)                  \
   OVERLAY_PARAM_CUSTOM(horizontal_separator_color)  \
   OVERLAY_PARAM_CUSTOM(battery_color)               \
   OVERLAY_PARAM_CUSTOM(network_color)               \
   OVERLAY_PARAM_CUSTOM(sensor_group_color)          \
   OVERLAY_PARAM_CUSTOM(sensor_label_color)          \
   OVERLAY_PARAM_CUSTOM(sensor_header_color)         \
   OVERLAY_PARAM_CUSTOM(sensor_cur_color)            \
   OVERLAY_PARAM_CUSTOM(sensor_min_color)            \
   OVERLAY_PARAM_CUSTOM(sensor_max_color)            \
   OVERLAY_PARAM_CUSTOM(sensor_avg_color)            \
   OVERLAY_PARAM_CUSTOM(fps_value_color)             \
   OVERLAY_PARAM_CUSTOM(frametime_value_color)       \
   OVERLAY_PARAM_CUSTOM(status_color)                \
   OVERLAY_PARAM_CUSTOM(text_shadow_color)           \
   OVERLAY_PARAM_CUSTOM(alpha)                       \
   OVERLAY_PARAM_CUSTOM(log_duration)                \
   OVERLAY_PARAM_CUSTOM(pci_dev)                     \
   OVERLAY_PARAM_CUSTOM(media_player_name)           \
   OVERLAY_PARAM_CUSTOM(media_player_color)          \
   OVERLAY_PARAM_CUSTOM(media_player_format)         \
   OVERLAY_PARAM_CUSTOM(cpu_text)                    \
   OVERLAY_PARAM_CUSTOM(gpu_text)                    \
   OVERLAY_PARAM_CUSTOM(log_interval)                \
   OVERLAY_PARAM_CUSTOM(permit_upload)               \
   OVERLAY_PARAM_CUSTOM(benchmark_percentiles)       \
   OVERLAY_PARAM_CUSTOM(help)                        \
   OVERLAY_PARAM_CUSTOM(gpu_load_value)              \
   OVERLAY_PARAM_CUSTOM(cpu_load_value)              \
   OVERLAY_PARAM_CUSTOM(gpu_load_color)              \
   OVERLAY_PARAM_CUSTOM(cpu_load_color)              \
   OVERLAY_PARAM_CUSTOM(fps_value)                   \
   OVERLAY_PARAM_CUSTOM(fps_color)                   \
   OVERLAY_PARAM_CUSTOM(cellpadding_y)               \
   OVERLAY_PARAM_CUSTOM(table_columns)               \
   OVERLAY_PARAM_CUSTOM(blacklist)                   \
   OVERLAY_PARAM_CUSTOM(autostart_log)               \
   OVERLAY_PARAM_CUSTOM(round_corners)               \
   OVERLAY_PARAM_CUSTOM(fsr_steam_sharpness)         \
   OVERLAY_PARAM_CUSTOM(fcat_screen_edge)            \
   OVERLAY_PARAM_CUSTOM(fcat_overlay_width)          \
   OVERLAY_PARAM_CUSTOM(picmip)                      \
   OVERLAY_PARAM_CUSTOM(af)                          \
   OVERLAY_PARAM_CUSTOM(text_outline_color)          \
   OVERLAY_PARAM_CUSTOM(text_outline_thickness)      \
   OVERLAY_PARAM_CUSTOM(sensor_background_alpha)     \
   OVERLAY_PARAM_CUSTOM(sensor_row_spacing)          \
   OVERLAY_PARAM_CUSTOM(sensor_col_spacing)          \
   OVERLAY_PARAM_CUSTOM(sensor_group_spacing)        \
   OVERLAY_PARAM_CUSTOM(fps_text)                    \
   OVERLAY_PARAM_CUSTOM(device_battery)              \
   OVERLAY_PARAM_CUSTOM(fps_metrics)                 \
   OVERLAY_PARAM_CUSTOM(network)                     \
   OVERLAY_PARAM_CUSTOM(gpu_list)                    \
   OVERLAY_PARAM_CUSTOM(fex_stats)                   \
   OVERLAY_PARAM_CUSTOM(ftrace)                      \

enum overlay_param_position {
   LAYER_POSITION_TOP_LEFT,
   LAYER_POSITION_TOP_CENTER,
   LAYER_POSITION_TOP_RIGHT,
   LAYER_POSITION_MIDDLE_LEFT,
   LAYER_POSITION_MIDDLE_RIGHT,
   LAYER_POSITION_BOTTOM_LEFT,
   LAYER_POSITION_BOTTOM_CENTER,
   LAYER_POSITION_BOTTOM_RIGHT,
   // Count must always be the last entry
   LAYER_POSITION_COUNT,
};

enum overlay_plots {
    OVERLAY_PLOTS_frame_timing,
    OVERLAY_PLOTS_MAX,
};

enum font_glyph_ranges {
   FG_KOREAN                  = (1u << 0),
   FG_CHINESE_FULL            = (1u << 1),
   FG_CHINESE_SIMPLIFIED      = (1u << 2),
   FG_JAPANESE                = (1u << 3),
   FG_CYRILLIC                = (1u << 4),
   FG_THAI                    = (1u << 5),
   FG_VIETNAMESE              = (1u << 6),
   FG_LATIN_EXT_A             = (1u << 7),
   FG_LATIN_EXT_B             = (1u << 8),
};

enum gl_size_query {
   GL_SIZE_DRAWABLE,
   GL_SIZE_VIEWPORT,
   GL_SIZE_SCISSORBOX, // needed?
};

enum fps_limit_method {
   FPS_LIMIT_METHOD_EARLY,
   FPS_LIMIT_METHOD_LATE
};

enum overlay_param_enabled {
#define OVERLAY_PARAM_BOOL(name) OVERLAY_PARAM_ENABLED_##name,
#define OVERLAY_PARAM_CUSTOM(name)
   OVERLAY_PARAMS
#undef OVERLAY_PARAM_BOOL
#undef OVERLAY_PARAM_CUSTOM
   OVERLAY_PARAM_ENABLED_MAX
};

struct overlay_params {
   bool enabled[OVERLAY_PARAM_ENABLED_MAX];
   enum overlay_param_position position;
   int control;
   uint32_t fps_sampling_period; /* ns */
   std::vector<float> fps_limit;
   enum fps_limit_method fps_limit_method;
   bool help;
   bool no_display;
   bool full;
   bool io_read, io_write, io_stats;
   unsigned width;
   unsigned classic_width;
   bool auto_width;
   unsigned height;
   int offset_x, offset_y;
   float round_corners;
   unsigned vsync;
   std::string vulkan_present_mode;
   std::optional<VkPresentModeKHR> m_vulkan_present_mode;
   int gl_vsync;
   int gl_bind_framebuffer {0};
   enum gl_size_query gl_size_query {GL_SIZE_DRAWABLE};
   bool gl_dont_flip {false};
   int64_t log_duration, log_interval;
   unsigned cpu_color, gpu_color, vram_color, ram_color,
            engine_color, io_color, frametime_color, background_color,
            text_color, wine_color, battery_color, network_color,
            horizontal_separator_color;
   unsigned sensor_group_color, sensor_label_color, sensor_header_color,
            sensor_cur_color, sensor_min_color, sensor_max_color, sensor_avg_color,
            fps_value_color, frametime_value_color, status_color, text_shadow_color;
   bool has_sensor_group_color, has_sensor_label_color, has_sensor_header_color,
        has_sensor_cur_color, has_sensor_min_color, has_sensor_max_color,
        has_sensor_avg_color, has_fps_value_color, has_frametime_value_color;
   std::vector<unsigned> gpu_load_color;
   std::vector<unsigned> cpu_load_color;
   std::vector<unsigned> gpu_load_value;
   std::vector<unsigned> cpu_load_value;
   std::vector<unsigned> fps_color;
   std::vector<unsigned> fps_value;
   unsigned media_player_color;
   unsigned table_columns;
   bool no_small_font;
   float font_size, font_scale;
   float font_size_text, font_size_secondary;
   float sensor_font_size;
   float sensor_group_font_size;
   float sensor_header_font_size;
   float graph_font_size;
   float font_scale_media_player;
   float background_alpha, alpha;
   float sensor_background_alpha;
   float sensor_row_spacing;
   float sensor_col_spacing;
   float sensor_group_spacing;
   std::string sensor_header_mode;
   std::string sensor_unit_mode;
   std::string fps_display_mode;
   unsigned frametime_width;
   unsigned frametime_height;
   float frametime_line_width;
   float frametime_bg_alpha;
   float frametime_scale_min;
   float frametime_scale_max;
   unsigned frametime_samples;
   float cellpadding_y;
   std::vector<KeySym> toggle_hud;
   std::vector<KeySym> toggle_preset;
   std::vector<KeySym> toggle_fps_limit;
   std::vector<KeySym> toggle_logging;
   std::vector<KeySym> reload_cfg;
   std::vector<KeySym> upload_log;
   std::vector<KeySym> upload_logs;
   std::vector<KeySym> toggle_hud_position;
   std::vector<KeySym> reset_fps_metrics;
   std::vector<KeySym> reset_sensor_metrics;
   std::vector<KeySym> reset_stats;
   std::vector<KeySym> toggle_stats_pause;
   std::string time_format, output_folder, output_file;
   std::string pci_dev;
   std::string media_player_name;
   std::string cpu_text, fps_text;
   std::map<std::string, std::string> cpu_custom_temp_sensor;
   std::vector<std::string> blacklist;
   unsigned autostart_log;
   std::vector<std::string> media_player_format;
   std::vector<std::string> benchmark_percentiles;
   std::vector<std::string> gpu_text;
   std::string font_file, font_file_text;
   uint32_t font_glyph_ranges;
   std::string custom_text_center;
   std::string custom_text;
   std::vector<std::string> hardware_sensors;
   unsigned sensor_max_rows;
   std::string sensor_layout;
   unsigned sensor_columns;
   unsigned sensor_avg_window_ms;
   std::string config_file_path;
   std::unordered_map<std::string,std::string> options;
   int permit_upload;
   int fsr_steam_sharpness;
   unsigned short fcat_screen_edge;
   unsigned short fcat_overlay_width;
   int picmip;
   int af;
   std::vector<int> preset;
   size_t font_params_hash;
   unsigned text_outline_color;
   float text_outline_thickness;
   std::vector<std::string> device_battery;
   std::vector<std::string> fps_metrics;
   std::vector<std::string> network;
   std::vector<unsigned> gpu_list;

   struct fex_stats_options {
      bool enabled {false};

      // Enabled Texts
      bool status {true};
      bool app_type {true};

      // Graphs
      bool hot_threads {true};
      bool jit_load {true};

      // Counts
      bool sigbus_counts {true};
      bool smc_counts {true};
      bool softfloat_counts {true};
   };
   fex_stats_options fex_stats{};

   struct ftrace_options {
      bool enabled {false};
#ifdef HAVE_FTRACE
      std::vector<std::shared_ptr<FTrace::Tracepoint>> tracepoints;
#endif
   };
   ftrace_options ftrace {};
};

const extern char *overlay_param_names[];

void parse_overlay_config(struct overlay_params *params,
                       const char *env, bool ignore_preset);
void presets(int preset, struct overlay_params *params, bool inherit=false);
bool parse_preset_config(int preset, struct overlay_params *params);
void add_to_options(struct overlay_params *params, std::string option, std::string value);
#ifdef __cplusplus
}
#endif
extern std::mutex config_mtx;
extern std::condition_variable config_cv;
extern bool config_ready;
std::shared_ptr<overlay_params> get_params();

#endif /* MANGOHUD_OVERLAY_PARAMS_H */
