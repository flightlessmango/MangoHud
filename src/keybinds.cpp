#include <cstdint>
#include <cstring>
#include <array>
#include <algorithm>
#include <unistd.h>
#include "hud_elements.h"
#include "overlay.h"
#include "timing.hpp"
#include "logging.h"
#include "keybinds.h"
#include "fps_metrics.h"
#include "fps_limiter.h"
#ifdef __linux__
#include "sensor_catalog.h"
#endif

struct KeybindEdgeState {
   bool was_pressed = false;
   Clock::time_point last_trigger{};
};

static KeybindEdgeState edge_f2, edge_fps_limit, edge_preset, edge_f12, edge_hud_pos,
   edge_reset_fps, edge_reset_stats, edge_reset_sensor, edge_pause_stats,
   edge_reload_cfg, edge_upload, edge_uploads;

static void reset_sensor_and_graph_extrema() {
   HUDElements.min = 0;
   HUDElements.max = 0;
   HUDElements.cpu_temp_max = 0;
   HUDElements.gpu_temp_max = 0;
   HUDElements.gpu_core_max = 0;
   HUDElements.gpu_mem_max = 0;
#ifdef __linux__
   hardware_sensors::reset_stats();
#endif
}

static bool poll_edge_keybind(KeybindEdgeState& state,
                              const std::vector<KeySym>& bind,
                              const char* keymap,
                              Clock::time_point now)
{
   using namespace std::chrono_literals;
   if (bind.empty()) {
      state.was_pressed = false;
      return false;
   }
   const bool pressed = keys_are_pressed(bind, keymap);
   const bool triggered = pressed && !state.was_pressed && (now - state.last_trigger >= 120ms);
   state.was_pressed = pressed;
   if (triggered)
      state.last_trigger = now;
   return triggered;
}

void check_keybinds(struct overlay_params& params, const char* keymap){
   auto real_params = get_params();
   using namespace std::chrono_literals;
   auto now = Clock::now(); /* us */

   static Clock::time_point last_check;
   if (!keymap && now - last_check < 50ms)
      return;
   last_check = now;

   if (poll_edge_keybind(edge_f2, real_params->toggle_logging, keymap, now)) {
      if (logger->is_active()) {
         logger->stop_logging();
      } else {
         logger->start_logging();
         benchmark.fps_data.clear();
      }
   }

   if (poll_edge_keybind(edge_fps_limit, real_params->toggle_fps_limit, keymap, now)) {
      fps_limiter->next_limit();
   }

   if (poll_edge_keybind(edge_preset, real_params->toggle_preset, keymap, now)) {
     size_t size = real_params->preset.size();
     for (size_t i = 0; i < size; i++){
       if(real_params->preset[i] == current_preset) {
         current_preset = real_params->preset[++i%size];
         parse_overlay_config(&params, getenv("MANGOHUD_CONFIG"), true);
         break;
       }
     }
   }

   if (poll_edge_keybind(edge_f12, real_params->toggle_hud, keymap, now)) {
      real_params->no_display = !real_params->no_display;
   }

   if (poll_edge_keybind(edge_reload_cfg, real_params->reload_cfg, keymap, now)) {
      parse_overlay_config(&params, getenv("MANGOHUD_CONFIG"), false);
   }

   if (real_params->permit_upload &&
       poll_edge_keybind(edge_upload, real_params->upload_log, keymap, now)) {
      logger->upload_last_log();
   }

   if (real_params->permit_upload &&
       poll_edge_keybind(edge_uploads, real_params->upload_logs, keymap, now)) {
      logger->upload_last_logs();
   }

   if (poll_edge_keybind(edge_hud_pos, real_params->toggle_hud_position, keymap, now)) {
      next_hud_position();
   }

   const bool trig_reset_stats = poll_edge_keybind(edge_reset_stats, real_params->reset_stats, keymap, now);
   const bool trig_reset_fps = poll_edge_keybind(edge_reset_fps, real_params->reset_fps_metrics, keymap, now);
   if (trig_reset_stats || trig_reset_fps) {
      perform_full_stats_reset();
   }

   if (poll_edge_keybind(edge_pause_stats, real_params->toggle_stats_pause, keymap, now)) {
      set_stats_paused(!HUDElements.stats_paused);
   }

#ifdef __linux__
   if (poll_edge_keybind(edge_reset_sensor, real_params->reset_sensor_metrics, keymap, now)) {
      reset_sensor_and_graph_extrema();
   }
#endif
}
