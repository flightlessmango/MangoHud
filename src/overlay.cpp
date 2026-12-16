#include <sstream>
#include <iomanip>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
#include <condition_variable>
#include <spdlog/spdlog.h>
#include <spdlog/cfg/env.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <filesystem.h>
// #include <sys/stat.h>
#include "overlay.h"
#include "cpu.h"
#include "gpu.h"
#include "hud_elements.h"
#ifdef __linux__
#include "sensor_catalog.h"
#endif
#include "memory.h"
#include "timing.hpp"
#include "fcat.h"
#include "mesa/util/macros.h"
#include "battery.h"
#include "device.h"
#include "string_utils.h"
#include "file_utils.h"
#include "pci_ids.h"
#include "iostats.h"
#include "amdgpu.h"
#include "fps_metrics.h"
#include "net.h"
#include "fex.h"
#include "ftrace.h"
#include <IconsForkAwesome.h>

#ifdef __linux__
#include <libgen.h>
#include <unistd.h>
#endif

namespace fs = ghc::filesystem;
using namespace std;

string gpuString,wineVersion,wineProcess;
uint32_t deviceID;
bool gui_open = false;
bool fcat_open = false;
struct benchmark_stats benchmark;
ImVec2 real_font_size;
std::deque<logData> graph_data;
overlay_params *_params {};
double min_frametime, max_frametime;
bool gpu_metrics_exists = false;
bool steam_focused = false;
vector<float> frametime_data(200,0.f);
size_t frametime_valid_count = 0;
fcatoverlay fcatstatus;
std::string drm_dev;
int current_preset;

void init_spdlog()
{
   if (spdlog::get("MANGOHUD"))
      return;

   spdlog::set_default_logger(spdlog::stderr_color_mt("MANGOHUD")); // Just to get the name in log
   if (getenv("MANGOHUD_USE_LOGFILE"))
   {
      try
      {
         // Not rotating when opening log as proton/wine create multiple (sub)processes
         auto log = std::make_shared<spdlog::sinks::rotating_file_sink_mt> (get_config_dir() + "/MangoHud/MangoHud.log", 10*1024*1024, 5, false);
         spdlog::get("MANGOHUD")->sinks().push_back(log);
      }
      catch (const spdlog::spdlog_ex &ex)
      {
         SPDLOG_ERROR("{}", ex.what());
      }
   }
#ifdef DEBUG
   spdlog::set_level(spdlog::level::level_enum::debug);
#endif
   spdlog::cfg::load_env_levels();

   // Use MANGOHUD_LOG_LEVEL to correspond to SPDLOG_LEVEL
   if (getenv("MANGOHUD_LOG_LEVEL")) {
      std::string log_level = getenv("MANGOHUD_LOG_LEVEL");
      vector<string> levels;
      levels = {"trace","debug","info","warning","error","critical","off"};
      for (auto & element : levels) {
         transform(log_level.begin(), log_level.end(), log_level.begin(), ::tolower);
         if(log_level == element ) {
            spdlog::set_level(spdlog::level::from_str(log_level));
         }
      }
#ifndef DEBUG
   } else {
      std::string log_level = "info";
      transform(log_level.begin(), log_level.end(), log_level.begin(), ::tolower);
      spdlog::set_level(spdlog::level::from_str(log_level));
#endif
   }

}

void update_hw_info(const struct overlay_params& params, uint32_t vendorID)
{
   auto real_params = get_params();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_stats] || logger->is_active()) {
      cpuStats.UpdateCPUData();

#ifdef __linux__
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_core_load] || real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_mhz] || logger->is_active())
         cpuStats.UpdateCoreMhz();
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_temp] || logger->is_active() || real_params->enabled[OVERLAY_PARAM_ENABLED_graphs])
         cpuStats.UpdateCpuTemp();
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_cpu_power] || logger->is_active())
         cpuStats.UpdateCpuPower();
#endif
   }
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_gpu_stats] || logger->is_active()) {
      if (gpus)
         gpus->get_metrics();
   }

#ifdef __linux__
   const bool diag_or_extra =
      real_params->enabled[OVERLAY_PARAM_ENABLED_sensor_diagnostics] ||
      real_params->enabled[OVERLAY_PARAM_ENABLED_sensor_show_limits] ||
      real_params->enabled[OVERLAY_PARAM_ENABLED_sensor_show_alarms] ||
      real_params->enabled[OVERLAY_PARAM_ENABLED_sensor_show_unavailable] ||
      real_params->enabled[OVERLAY_PARAM_ENABLED_sensor_show_unverified];
   hardware_sensors::update(real_params->hardware_sensors,
                            diag_or_extra,
                            real_params->sensor_avg_window_ms);
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_fan])
      cpuStats.UpdatePlatformFanSpeed();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_battery])
      Battery_Stats.update();
   if (!real_params->device_battery.empty()) {
      device_update(params);
      if (device_found) {
            device_info();
      }
   }
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_ram] || real_params->enabled[OVERLAY_PARAM_ENABLED_swap] || logger->is_active())
      update_meminfo();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_ram_temp])
      update_mem_temp();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_procmem])
      update_procmem();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_cgroup_mem])
      update_cgroup_mem();
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_io_read] || real_params->enabled[OVERLAY_PARAM_ENABLED_io_write])
      getIoStats(g_io_stats);
#endif
   if (gpus && gpus->active_gpu()) {
      currentLogData.gpu_load = gpus->active_gpu()->metrics.load;
      currentLogData.gpu_temp = gpus->active_gpu()->metrics.temp;
      currentLogData.gpu_core_clock = gpus->active_gpu()->metrics.CoreClock;
      currentLogData.gpu_mem_clock = gpus->active_gpu()->metrics.MemClock;
      currentLogData.gpu_vram_used = gpus->active_gpu()->metrics.sys_vram_used;
      currentLogData.gpu_power = gpus->active_gpu()->metrics.powerUsage;
   }
#ifdef __linux__
   currentLogData.ram_used = memused;
   currentLogData.swap_used = swapused;
   currentLogData.process_rss = proc_mem_resident / float((2 << 29)); // GiB, consistent w/ other mem stats
#endif

   currentLogData.cpu_load = cpuStats.GetCPUDataTotal().percent;
   currentLogData.cpu_temp = cpuStats.GetCPUDataTotal().temp;
   currentLogData.cpu_power = cpuStats.GetCPUDataTotal().power;
   currentLogData.cpu_mhz = cpuStats.GetCPUDataTotal().cpu_mhz;

   // Save data for graphs
   if (graph_data.size() >= kMaxGraphEntries)
      graph_data.pop_front();
   graph_data.push_back(currentLogData);
   if (logger) logger->notify_data_valid();
   HUDElements.update_exec();
}

struct hw_info_updater
{
   bool quit = false;
   std::thread thread {};
   const struct overlay_params* params = nullptr;
   uint32_t vendorID;
   bool update_hw_info_thread = false;

   std::condition_variable cv_hwupdate;
   std::mutex m_cv_hwupdate, m_hw_updating;

   hw_info_updater()
   {
      thread = std::thread(&hw_info_updater::run, this);
      // Anything longer than this wouldn't fit in the 15 byte limit
      pthread_setname_np(thread.native_handle(), "mangohud-hwinfo");
   }

   ~hw_info_updater()
   {
      quit = true;
      cv_hwupdate.notify_all();
      if (thread.joinable())
         thread.join();
   }

   void update(const struct overlay_params* params_, uint32_t vendorID_)
   {
      std::unique_lock<std::mutex> lk_hw_updating(m_hw_updating, std::try_to_lock);
      if (lk_hw_updating.owns_lock())
      {
         params = params_;
         vendorID = vendorID_;
         update_hw_info_thread = true;
         cv_hwupdate.notify_all();
      }
   }

   void run(){
      while (!quit){
         std::unique_lock<std::mutex> lk_cv_hwupdate(m_cv_hwupdate);
         cv_hwupdate.wait(lk_cv_hwupdate, [&]{ return update_hw_info_thread || quit; });
         if (quit) break;

         if (params)
         {
            std::unique_lock<std::mutex> lk_hw_updating(m_hw_updating);
            update_hw_info(*params, vendorID);
         }
         update_hw_info_thread = false;
      }
   }
};

static std::unique_ptr<hw_info_updater> hw_update_thread;

void stop_hw_updater()
{
   if (hw_update_thread)
      hw_update_thread.reset();
}

static std::atomic<uint64_t> g_stats_reset_seq{0};

static inline bool is_valid_frametime_ms(float ms)
{
   return std::isfinite(ms) && ms > 0.0f && ms <= 100000.0f;
}

static inline void sync_swapchain_reset_state(struct swapchain_stats& sw_stats, uint64_t now)
{
   const uint64_t cur_seq = g_stats_reset_seq.load(std::memory_order_acquire);
   if (sw_stats.reset_seq != cur_seq) {
      std::memset(sw_stats.frames_stats, 0, sizeof(sw_stats.frames_stats));
      sw_stats.fps = 0.0;
      sw_stats.n_frames_since_update = 0;
      sw_stats.last_fps_update = now;
      sw_stats.last_present_time = 0;
      sw_stats.reset_seq = cur_seq;
   }
}

void update_hud_info_with_frametime(struct swapchain_stats& sw_stats, const struct overlay_params& params, uint32_t vendorID, uint64_t frametime_ns){
   auto real_params = get_params();
   uint64_t now = os_time_get_nano(); /* ns */
   sync_swapchain_reset_state(sw_stats, now);
   if (sw_stats.last_fps_update == 0)
      sw_stats.last_fps_update = now;
   if (!hw_update_thread) {
      hw_update_thread = std::make_unique<hw_info_updater>();
      hw_update_thread->update(&params, vendorID);
   }
   auto elapsed = now - sw_stats.last_fps_update; /* ns */
   float frametime_ms = frametime_ns / 1000000.f;
   const bool paused = HUDElements.stats_paused;
   const bool valid_sample = (frametime_ns > 0) && is_valid_frametime_ms(frametime_ms);

   if (valid_sample && !paused) {
      uint32_t f_idx = sw_stats.n_frames % ARRAY_SIZE(sw_stats.frames_stats);
      sw_stats.frames_stats[f_idx].stats[OVERLAY_PLOTS_frame_timing] = frametime_ns;
      frametime_data.push_back(frametime_ms);
      frametime_data.erase(frametime_data.begin());
      frametime_valid_count = std::min(frametime_valid_count + 1, frametime_data.size());
      sw_stats.n_frames++;
      sw_stats.n_frames_since_update++;
   }
#ifdef __linux__
   if (gpus)
      gpus->update_throttling();
#endif
#ifdef HAVE_FEX
   fex::update_fex_stats();
#endif
#ifdef HAVE_FTRACE
   if (real_params->ftrace.enabled) {
      if (!FTrace::object)
         FTrace::object = std::make_unique<FTrace::FTrace>(real_params->ftrace);
      FTrace::object->update();
   }
#endif
   if (valid_sample && !paused) {
      frametime = frametime_ms;
      fps = double(1000.0f / frametime_ms);
      if (fpsmetrics)
         fpsmetrics->update(frametime_ms);
   } else if (!paused && frametime_valid_count == 0) {
      frametime = 0.f;
      fps = 0.0;
   }

   if (elapsed >= real_params->fps_sampling_period) {
      if (!hw_update_thread)
         hw_update_thread = std::make_unique<hw_info_updater>();
      hw_update_thread->update(&params, vendorID);

      if (fpsmetrics && !paused) fpsmetrics->update_thread();
#ifdef __linux__
      if (HUDElements.net) HUDElements.net->update();
#endif

      if (sw_stats.n_frames_since_update > 0)
         sw_stats.fps = 1000000000.0 * sw_stats.n_frames_since_update / elapsed;

      if (real_params->enabled[OVERLAY_PARAM_ENABLED_time]) {
         std::time_t t = std::time(nullptr);
         std::stringstream time;
         time << std::put_time(std::localtime(&t), real_params->time_format.c_str());
         sw_stats.time = time.str();
      }

      if (real_params->autostart_log && logger && !logger->autostart_init) {
         if ((std::chrono::steady_clock::now() - HUDElements.overlay_start) > std::chrono::seconds(real_params->autostart_log)){
            logger->start_logging();
            logger->autostart_init = true;
         }
      }

      sw_stats.n_frames_since_update = 0;
      sw_stats.last_fps_update = now;

   }
   if (!paused) {
      if (frametime_valid_count > 0) {
         const size_t n = std::min(frametime_valid_count, frametime_data.size());
         auto begin_it = frametime_data.end() - static_cast<std::ptrdiff_t>(n);
         auto [min_it, max_it] = std::minmax_element(begin_it, frametime_data.end());
         min_frametime = *min_it;
         max_frametime = *max_it;
      } else {
         min_frametime = 0.0;
         max_frametime = 0.0;
      }
   }
   if (real_params->log_interval == 0){
      logger->try_log();
   }

   sw_stats.last_present_time = now;
}

void update_hud_info(struct swapchain_stats& sw_stats, const struct overlay_params& params, uint32_t vendorID){
   uint64_t now = os_time_get_nano(); /* ns */
   sync_swapchain_reset_state(sw_stats, now);
   uint64_t frametime_ns = sw_stats.last_present_time ? (now - sw_stats.last_present_time) : 0;
   // autostart_log is started from update_hud_info_with_frametime(), so keep updating while it is pending
   if (!get_params()->no_display || logger->is_active() || (get_params()->autostart_log && !logger->autostart_init)) {
      update_hud_info_with_frametime(sw_stats, params, vendorID, frametime_ns);
   } else {
      sw_stats.last_present_time = now;
      sw_stats.last_fps_update = now;
      sw_stats.n_frames_since_update = 0;
      sw_stats.reset_seq = g_stats_reset_seq.load(std::memory_order_acquire);
   }
}

float get_time_stat(void *_data, int _idx)
{
   struct swapchain_stats *data = (struct swapchain_stats *) _data;
   if ((ARRAY_SIZE(data->frames_stats) - _idx) > data->n_frames)
      return 0.0f;
   int idx = ARRAY_SIZE(data->frames_stats) +
      data->n_frames < ARRAY_SIZE(data->frames_stats) ?
      _idx - data->n_frames :
      _idx + data->n_frames;
   idx %= ARRAY_SIZE(data->frames_stats);
   /* Time stats are in us. */
   return data->frames_stats[idx].stats[data->stat_selector] / data->time_dividor;
}

void overlay_new_frame(const struct overlay_params& params)
{
   ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
   ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(4,4));
   ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8,-3));
   ImGui::PushStyleVar(ImGuiStyleVar_Alpha, params.alpha);
   if (!params.enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5,5));
   }
   else {
      ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0,0));
   }
}

void overlay_end_frame()
{
   ImGui::PopStyleVar(5);
}

void position_layer(struct swapchain_stats& data, const struct overlay_params& params, const ImVec2& window_size)
{
   auto real_params = get_params();
   unsigned width = ImGui::GetIO().DisplaySize.x;
   unsigned height = ImGui::GetIO().DisplaySize.y;
   float margin = 10.0f;
   if (real_params->offset_x > 0 || real_params->offset_y > 0 || real_params->enabled[OVERLAY_PARAM_ENABLED_hud_no_margin])
      margin = 0.0f;

   ImGui::SetNextWindowBgAlpha(real_params->background_alpha);
   // Width 0 lets ImGui fit the horizontal HUD to its content
   bool fit_width = real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal_stretch];
   ImGui::SetNextWindowSize(ImVec2(fit_width ? 0.0f : window_size.x, window_size.y), ImGuiCond_Always);

   ImVec2 pos(margin + real_params->offset_x, margin + real_params->offset_y);
   ImVec2 pivot(0.0f, 0.0f);
   switch (real_params->position) {
   case LAYER_POSITION_TOP_LEFT:
      pos = ImVec2(margin + real_params->offset_x, margin + real_params->offset_y);
      pivot = ImVec2(0.0f, 0.0f);
      break;
   case LAYER_POSITION_TOP_RIGHT:
      pos = ImVec2(float(width) - margin - real_params->offset_x, margin + real_params->offset_y);
      pivot = ImVec2(1.0f, 0.0f);
      break;
   case LAYER_POSITION_MIDDLE_LEFT:
      pos = ImVec2(margin + real_params->offset_x, float(height) * 0.5f - window_size.y * 0.5f + real_params->offset_y);
      pivot = ImVec2(0.0f, 0.0f);
      break;
   case LAYER_POSITION_MIDDLE_RIGHT:
      pos = ImVec2(float(width) - margin - real_params->offset_x, float(height) * 0.5f - window_size.y * 0.5f + real_params->offset_y);
      pivot = ImVec2(1.0f, 0.0f);
      break;
   case LAYER_POSITION_BOTTOM_LEFT:
      pos = ImVec2(margin + real_params->offset_x, float(height) - window_size.y - margin - real_params->offset_y);
      pivot = ImVec2(0.0f, 0.0f);
      break;
   case LAYER_POSITION_BOTTOM_RIGHT:
      pos = ImVec2(float(width) - margin - real_params->offset_x, float(height) - window_size.y - margin - real_params->offset_y);
      pivot = ImVec2(1.0f, 0.0f);
      break;
   case LAYER_POSITION_TOP_CENTER:
      pos = ImVec2(float(width) * 0.5f + real_params->offset_x, margin + real_params->offset_y);
      pivot = ImVec2(0.5f, 0.0f);
      break;
   case LAYER_POSITION_BOTTOM_CENTER:
      pos = ImVec2(float(width) * 0.5f + real_params->offset_x, float(height) - window_size.y - margin - real_params->offset_y);
      pivot = ImVec2(0.5f, 0.0f);
      break;
   case LAYER_POSITION_COUNT:
      break;
   }

   if (!fit_width && width > 0 && height > 0 && window_size.x > 0.0f && window_size.y > 0.0f) {
      float min_x = pos.x - pivot.x * window_size.x;
      float min_y = pos.y - pivot.y * window_size.y;
      min_x = std::clamp(min_x, 0.0f, std::max(0.0f, float(width) - window_size.x));
      min_y = std::clamp(min_y, 0.0f, std::max(0.0f, float(height) - window_size.y));
      ImGui::SetNextWindowPos(ImVec2(min_x, min_y), ImGuiCond_Always);
   } else {
      if (height > 0 && window_size.y > 0.0f)
         pos.y = std::clamp(pos.y, 0.0f, std::max(0.0f, float(height) - window_size.y));
      ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
   }
}

void RenderOutlinedText(const char* text, ImU32 textColor) {
   ImGuiWindow* window = ImGui::GetCurrentWindow();
   ImGuiContext& g = *GImGui;
   const ImGuiStyle& style = g.Style;

   float outlineThickness = HUDElements.params->text_outline_thickness;
   ImVec2 textSize = ImGui::CalcTextSize(text);
   ImU32 outlineColor = ImGui::ColorConvertFloat4ToU32(HUDElements.colors.text_outline);
   ImVec2 pos = window->DC.CursorPos;

   ImDrawList* drawList = ImGui::GetWindowDrawList();

   if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_text_shadow]) {
      ImVec4 shadow_v4 = HUDElements.colors.text_shadow;
      shadow_v4.w = 0.78f * std::clamp(style.Alpha, 0.0f, 1.0f) * std::clamp(HUDElements.params->alpha, 0.0f, 1.0f);
      const ImU32 shadowColor = ImGui::ColorConvertFloat4ToU32(shadow_v4);
      const float shadowOffset = std::max(1.0f, 1.25f * HUDElements.params->font_scale * HUDElements.dpi_scale);
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                        ImVec2(pos.x + shadowOffset, pos.y + shadowOffset), shadowColor, text);
   }

   if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_text_outline] && outlineThickness > 0.0f) {
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x - outlineThickness, pos.y), outlineColor, text);
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x + outlineThickness, pos.y), outlineColor, text);
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x, pos.y - outlineThickness), outlineColor, text);
      drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(pos.x, pos.y + outlineThickness), outlineColor, text);
   }

   drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), pos, textColor, text);

   ImGui::ItemSize(textSize, style.FramePadding.y);
}

void right_aligned_text(ImVec4& col, float off_x, const char *fmt, ...)
{
   ImVec2 pos = ImGui::GetCursorPos();
   char buffer[32] {};

   va_list args;
   va_start(args, fmt);
   vsnprintf(buffer, sizeof(buffer), fmt, args);
   va_end(args);

   if (!HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]){
      ImVec2 sz = ImGui::CalcTextSize(buffer);
      ImGui::SetCursorPosX(pos.x + off_x - sz.x);
   }
   RenderOutlinedText(buffer, ImGui::ColorConvertFloat4ToU32(col));
   // ImGui::TextColored(col,"%s", buffer);
}

void center_text(const std::string& text)
{
   ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(text.c_str()).x / 2));
}

#ifdef HAVE_DBUS
static float get_ticker_limited_pos(float pos, float tw, float& left_limit, float& right_limit)
{
   //float cw = ImGui::GetContentRegionAvailWidth() * 3; // only table cell worth of width
   float cw = ImGui::GetWindowContentRegionMax().x - ImGui::GetStyle().WindowPadding.x;
   float new_pos_x = ImGui::GetCursorPosX();
   left_limit = cw - tw + new_pos_x;
   right_limit = new_pos_x;

   if (cw < tw) {
      new_pos_x += pos;
      // acts as a delay before it starts scrolling again
      if (new_pos_x < left_limit)
         return left_limit;
      else if (new_pos_x > right_limit)
         return right_limit;
      else
         return new_pos_x;
   }
   return new_pos_x;
}

void render_mpris_metadata(const struct overlay_params& params, mutexed_metadata& meta, uint64_t frame_timing)
{
   static const float overflow = 50.f /* 3333ms * 0.5 / 16.6667 / 2 (to edge and back) */;

   if (meta.meta.valid) {
      auto color = ImGui::ColorConvertU32ToFloat4(params.media_player_color);
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8,0));

      if (!params.enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
         ImGui::Dummy(ImVec2(0.0f, 20.0f));
      }

      if (meta.ticker.needs_recalc) {
         meta.ticker.formatted.clear();
         meta.ticker.longest = 0;
         for (const auto& f : params.media_player_format)
         {
            std::string str;
            try
            {
               str = fmt::format(fmt::runtime(f),
                                   fmt::arg("artist", meta.meta.artists),
                                   fmt::arg("title", meta.meta.title),
                                   fmt::arg("album", meta.meta.album));
            }
            catch (const fmt::format_error& err)
            {
               SPDLOG_ERROR("formatting error in '{}': {}", f, err.what());
            }
            float w = ImGui::CalcTextSize(str.c_str()).x;
            meta.ticker.longest = std::max(meta.ticker.longest, w);
            meta.ticker.formatted.push_back({str, w});
         }
         meta.ticker.needs_recalc = false;
      }

      float new_pos, left_limit = 0, right_limit = 0;
      get_ticker_limited_pos(meta.ticker.pos, meta.ticker.longest, left_limit, right_limit);

      if (meta.ticker.pos < left_limit - overflow * .5f) {
         meta.ticker.dir = -1;
         meta.ticker.pos = (left_limit - overflow * .5f) + 1.f /* random */;
      } else if (meta.ticker.pos > right_limit + overflow) {
         meta.ticker.dir = 1;
         meta.ticker.pos = (right_limit + overflow) - 1.f /* random */;
      }

      meta.ticker.pos -= .5f * (frame_timing / 16666666.7f /* ns */) * meta.ticker.dir;

      for (const auto& fmt : meta.ticker.formatted)
      {
         if (fmt.text.empty()) continue;
         new_pos = get_ticker_limited_pos(meta.ticker.pos, fmt.width, left_limit, right_limit);
         ImGui::SetCursorPosX(new_pos);
         HUDElements.TextColored(color, "%s", fmt.text.c_str());
      }

      ImGui::PopStyleVar();
   }
}
#endif

static void render_benchmark(swapchain_stats& data, const struct overlay_params& params, const ImVec2& window_size, unsigned height, Clock::time_point now){
   // TODO, FIX LOG_DURATION FOR BENCHMARK
   int benchHeight = (2 + benchmark.percentile_data.size()) * real_font_size.x + 10.0f + 58;
   ImGui::SetNextWindowSize(ImVec2(window_size.x, benchHeight), ImGuiCond_Always);
   if (height - (window_size.y + data.main_window_pos.y + 5) < benchHeight)
      ImGui::SetNextWindowPos(ImVec2(data.main_window_pos.x, data.main_window_pos.y - benchHeight - 5), ImGuiCond_Always);
   else
      ImGui::SetNextWindowPos(ImVec2(data.main_window_pos.x, data.main_window_pos.y + window_size.y + 5), ImGuiCond_Always);
#ifdef MANGOAPP
   ImGui::SetNextWindowPos(ImVec2(data.main_window_pos.x, data.main_window_pos.y + window_size.y + 5), ImGuiCond_Always);
#endif
   float display_time = std::chrono::duration<float>(now - logger->last_log_end()).count();
   static float display_for = 10.0f;
   float fade = (display_for >= display_time)
      ? std::clamp(display_time, 0.0f, 1.0f)
      : std::clamp(6.0f - display_time, 0.0f, 1.0f);
   const float bg_alpha = std::clamp(params.background_alpha, 0.0f, 1.0f) * fade;
   const float text_alpha = std::clamp(params.alpha, 0.0f, 1.0f) * fade;
   ImGui::SetNextWindowBgAlpha(bg_alpha);

   ImGuiWindowFlags bench_flags = ImGuiWindowFlags_NoDecoration;
   if (bg_alpha <= 0.0f)
      bench_flags |= ImGuiWindowFlags_NoBackground;
   ImGui::Begin("Benchmark", &gui_open, bench_flags);
   static const char* finished = "Logging Finished";
   ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(finished).x / 2));
   ImGui::TextColored(ImVec4(1.0, 1.0, 1.0, text_alpha), "%s", finished);
   ImGui::Dummy(ImVec2(0.0f, 8.0f));

   char duration[20];
   snprintf(duration, sizeof(duration), "Duration: %.1fs", std::chrono::duration<float>(logger->last_log_end() - logger->last_log_begin()).count());
   ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(duration).x / 2));
   ImGui::TextColored(ImVec4(1.0, 1.0, 1.0, text_alpha), "%s", duration);
   for (auto& data_ : benchmark.percentile_data){
      char buffer[20];
      snprintf(buffer, sizeof(buffer), "%s %.1f", data_.first.c_str(), data_.second);
      ImGui::SetCursorPosX((ImGui::GetWindowSize().x / 2 )- (ImGui::CalcTextSize(buffer).x / 2));
      ImGui::TextColored(ImVec4(1.0, 1.0, 1.0, text_alpha), "%s %.1f", data_.first.c_str(), data_.second);
   }

   float max = benchmark.fps_data.empty() ? 0.0f : *max_element(benchmark.fps_data.begin(), benchmark.fps_data.end());
   ImVec4 plotColor = HUDElements.colors.frametime;
   plotColor.w = text_alpha;
   ImGui::PushStyleColor(ImGuiCol_PlotLines, plotColor);
   ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0, 0.0, 0.0, 0.0));
   ImGui::Dummy(ImVec2(0.0f, 8.0f));
   if (params.enabled[OVERLAY_PARAM_ENABLED_histogram])
      ImGui::PlotHistogram("##plot_histogram", benchmark.fps_data.data(), benchmark.fps_data.size(), 0, "", 0.0f, max + 10, ImVec2(ImGui::GetContentRegionAvail().x, 50));
   else
      ImGui::PlotLines("##plot_lines", benchmark.fps_data.data(), benchmark.fps_data.size(), 0, "", 0.0f, max + 10, ImVec2(ImGui::GetContentRegionAvail().x, 50));
   ImGui::PopStyleColor(2);
   ImGui::End();
}

ImVec4 change_on_load_temp(LOAD_DATA& data, unsigned current)
{
   if (current >= data.high_load){
      return data.color_high;
   }
   else if (current >= data.med_load){
      float diff = float(current - data.med_load) / float(data.high_load - data.med_load);
      float x = (data.color_high.x - data.color_med.x) * diff;
      float y = (data.color_high.y - data.color_med.y) * diff;
      float z = (data.color_high.z - data.color_med.z) * diff;
      return ImVec4(data.color_med.x + x, data.color_med.y + y, data.color_med.z + z, HUDElements.params->alpha);
   } else {
      float diff = float(current) / float(data.med_load);
      float x = (data.color_med.x - data.color_low.x) * diff;
      float y = (data.color_med.y - data.color_low.y) * diff;
      float z = (data.color_med.z - data.color_low.z) * diff;
      return ImVec4(data.color_low.x + x, data.color_low.y + y, data.color_low.z + z, HUDElements.params->alpha);
   }
}

void horizontal_separator(struct overlay_params& params) {
    ImGui::SameLine();
    ImGui::Spacing();
    ImGui::SameLine();

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImVec2 cursorPos = ImGui::GetCursorScreenPos();
    ImVec2 startPos(cursorPos.x - 5, cursorPos.y + 2);
    ImVec2 endPos(startPos.x, cursorPos.y + params.font_size * 0.85);

    float outlineThickness = 1.0f;

   if (HUDElements.params->enabled[OVERLAY_PARAM_ENABLED_text_outline]){
      // Draw the black outline
      drawList->AddLine(ImVec2(startPos.x - outlineThickness, startPos.y), ImVec2(startPos.x - outlineThickness, endPos.y), IM_COL32_BLACK, outlineThickness + 2);
      drawList->AddLine(ImVec2(startPos.x + outlineThickness, startPos.y), ImVec2(startPos.x + outlineThickness, endPos.y), IM_COL32_BLACK, outlineThickness + 2);
      drawList->AddLine(ImVec2(startPos.x - outlineThickness, startPos.y - outlineThickness/2), ImVec2(startPos.x + outlineThickness, startPos.y - outlineThickness/2), IM_COL32_BLACK, outlineThickness + 2);
      drawList->AddLine(ImVec2(startPos.x - outlineThickness, endPos.y + outlineThickness/2), ImVec2(startPos.x + outlineThickness, endPos.y + outlineThickness/2), IM_COL32_BLACK, outlineThickness + 2);
   } else {
      outlineThickness *= 2;
   }

    // Draw the separator line
    ImU32 separator_color = ImGui::ColorConvertFloat4ToU32(HUDElements.colors.horizontal_separator);
    drawList->AddLine(startPos, endPos, separator_color, outlineThickness);

    ImGui::SameLine();
    ImGui::Spacing();
}

void render_imgui(swapchain_stats& data, struct overlay_params& params, ImVec2& window_size, bool is_vulkan)
{
   {
      std::unique_lock<std::mutex> lock(config_mtx);
      config_cv.wait(lock, []{ return config_ready; });
   }
   // data.engine = EngineTypes::GAMESCOPE;
   HUDElements.sw_stats = &data;
   auto real_params = get_params();
   if (real_params)
      HUDElements.params = real_params;

   HUDElements.is_vulkan = is_vulkan;
   auto io = ImGui::GetIO();
   const float dpi = (real_params->enabled[OVERLAY_PARAM_ENABLED_hud_dpi_scale] && io.DisplaySize.y > 0.0f)
      ? std::clamp(io.DisplaySize.y / 1080.0f, 0.75f, 2.5f)
      : 1.0f;
   HUDElements.dpi_scale = dpi;
   const float effective_scale = real_params->font_scale * dpi;
   ImGui::GetIO().FontGlobalScale = effective_scale;
   real_font_size = ImVec2(real_params->font_size * effective_scale, real_params->font_size * effective_scale * 0.5f);

   static float ralign_width = 0, old_scale = 0;
   if (real_params->enabled[OVERLAY_PARAM_ENABLED_fps_only]){
      window_size = ImVec2((to_string(int(HUDElements.sw_stats->fps)).length() * ImGui::CalcTextSize("A").x) + 15.f, get_params()->height);
   } else if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
      window_size = ImVec2(io.DisplaySize.x, real_params->height);
   } else {
      const float initial_w = (real_params->auto_width && window_size.x > 0.0f)
         ? window_size.x
         : static_cast<float>(real_params->width) * dpi;
      window_size = ImVec2(initial_w, real_params->height);
   }
   unsigned height = io.DisplaySize.y;
   auto now = Clock::now();

   if (old_scale != effective_scale) {
      HUDElements.ralign_width = ralign_width = ImGui::CalcTextSize("A").x * 4 /* characters */;
      old_scale = effective_scale;
   }
   ImGuiTableFlags table_flags = ImGuiTableFlags_NoClip;
   if(real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal])
      table_flags = ImGuiTableFlags_NoClip | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoHostExtendX;

   if (!real_params->no_display && !steam_focused && get_params()->table_columns){
#ifdef __linux__
      const bool use_sensor_table =
          !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
          (real_params->sensor_layout == "table" ||
           real_params->enabled[OVERLAY_PARAM_ENABLED_sensor_table]);
      const float scaled_classic_w = static_cast<float>(real_params->classic_width) * dpi;
      const bool constrain_classic =
          use_sensor_table &&
          !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
          real_params->classic_width > 0 &&
          scaled_classic_w < window_size.x;
#else
      const float scaled_classic_w = static_cast<float>(real_params->classic_width) * dpi;
      const bool constrain_classic = false;
#endif
      const float classic_bg_alpha = std::clamp(real_params->background_alpha, 0.0f, 1.0f);
      const float sensor_bg_alpha = real_params->sensor_background_alpha >= 0.0f
          ? std::clamp(real_params->sensor_background_alpha, 0.0f, 1.0f)
          : classic_bg_alpha;
      const bool all_transparent = (classic_bg_alpha <= 0.0f && sensor_bg_alpha <= 0.0f);
      const bool custom_bg = !all_transparent && (constrain_classic || sensor_bg_alpha != classic_bg_alpha);
      ImGuiWindowFlags main_flags = ImGuiWindowFlags_NoDecoration;
      if (all_transparent || custom_bg)
         main_flags |= ImGuiWindowFlags_NoBackground;
      ImGui::Begin("Main", &gui_open, main_flags);
      data.main_window_pos = ImGui::GetWindowPos();
      ImDrawList* dl = custom_bg ? ImGui::GetWindowDrawList() : nullptr;
      struct BgSpan {
         float y0;
         float y1;
         float x1;
         float alpha;
      };
      std::vector<BgSpan> bg_spans;
      if (dl) {
         dl->ChannelsSplit(2);
         dl->ChannelsSetCurrent(1);
      }
      const float win_x0 = data.main_window_pos.x;
      const float win_y0 = data.main_window_pos.y;
      const float pad_x = ImGui::GetStyle().WindowPadding.x;
      const float win_x1_limit = win_x0 + window_size.x;
      bool classic_span_active = false;
      float classic_span_y0 = win_y0;
      float classic_span_x1 = std::min(win_x1_limit, win_x0 + scaled_classic_w);
      float max_sensor_block_w = 0.0f;
      float max_classic_w = 0.0f;
      float max_extra_w = 0.0f;
      bool had_classic_elements = false;
      const bool want_perf_table =
#ifdef __linux__
         !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
         !real_params->enabled[OVERLAY_PARAM_ENABLED_fps_only] &&
         real_params->fps_display_mode != "classic" &&
         (real_params->enabled[OVERLAY_PARAM_ENABLED_fps] ||
          real_params->enabled[OVERLAY_PARAM_ENABLED_frametime] ||
          real_params->enabled[OVERLAY_PARAM_ENABLED_duration] ||
          !real_params->fps_metrics.empty());
#else
         false;
#endif
      {
         HUDElements.place = 0;
#ifdef __linux__
         unsigned sensor_rows = 0;
         bool perf_table_rendered = false;
#endif
         bool table_open = false;
         unsigned table_seq = 0;
         const ImVec2 table_outer_size = constrain_classic
             ? ImVec2(scaled_classic_w, 0.0f)
             : ImVec2(0.0f, 0.0f);

         auto open_classic_table = [&]() -> bool {
            if (table_open)
               return true;
            const std::string tbl_id = (table_seq == 0) ? "hud" : ("hud_post_" + std::to_string(table_seq));
            ++table_seq;
            table_open = ImGui::BeginTable(tbl_id.c_str(), real_params->table_columns, table_flags, table_outer_size);
            if (table_open && custom_bg && !classic_span_active) {
               classic_span_active = true;
               classic_span_y0 = bg_spans.empty() ? win_y0 : bg_spans.back().y1;
               classic_span_x1 = constrain_classic
                   ? std::min(win_x1_limit, win_x0 + scaled_classic_w)
                   : win_x1_limit;
            }
            return table_open;
         };

         auto close_classic_table = [&]() {
            if (table_open) {
               ImGui::EndTable();
               table_open = false;
               if (custom_bg && classic_span_active) {
                  const float cur_y = ImGui::GetCursorScreenPos().y;
                  bg_spans.push_back({classic_span_y0, std::max(classic_span_y0, cur_y), classic_span_x1, classic_bg_alpha});
                  classic_span_active = false;
               }
            }
         };

         auto is_suppressed_bottom_info = [&](const std::string& name) -> bool {
            if (real_params->enabled[OVERLAY_PARAM_ENABLED_bottom_info_visible])
               return false;
            return name == "time" || name == "version" || name == "engine_version" ||
                   name == "vulkan_driver" || name == "gpu_name" || name == "arch" ||
                   name == "wine" || name == "winesync" || name == "present_mode" ||
                   name == "resolution" || name == "display_server" || name == "refresh_rate" ||
                   name == "hdr" || name == "frame_count" || name == "gamemode" ||
                   name == "vkbasalt" || name == "show_fps_limit" || name == "exec_name" ||
                   name == "exec" || name == "media_player" || name == "custom_text" ||
                   name == "custom_text_center" || name == "throttling_status" ||
                   name == "device_battery" || name == "fex_stats" || name == "ftrace";
         };

         auto is_suppressed_classic_fps = [&](const std::string& name) -> bool {
            if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] ||
                real_params->enabled[OVERLAY_PARAM_ENABLED_fps_only] ||
                real_params->fps_display_mode == "classic")
               return false;
            if (want_perf_table && name == "duration")
               return true;
            if (real_params->fps_display_mode != "table")
               return false;
            return name == "fps" || name == "fps_metrics";
         };

         for (size_t idx = 0; idx < HUDElements.ordered_functions.size(); ) {
            auto& func = HUDElements.ordered_functions[idx];
#ifdef __linux__
            if (func.name == "sensor") {
               if (!real_params->enabled[OVERLAY_PARAM_ENABLED_show_sensors]) {
                  while (idx < HUDElements.ordered_functions.size() &&
                         HUDElements.ordered_functions[idx].name == "sensor") {
                     ++HUDElements.place;
                     ++idx;
                  }
                  continue;
               }
               if (use_sensor_table) {
                  const bool had_classic_above = table_open || had_classic_elements;
                  close_classic_table();
                  const float sensor_y0 = bg_spans.empty() ? win_y0 : bg_spans.back().y1;
                  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 0.0f));
                  if (had_classic_above) {
                     const float pre_gap = std::max(1.0f, real_params->sensor_group_spacing * effective_scale * 0.45f);
                     ImGui::Dummy(ImVec2(0.0f, pre_gap));
                  }
                  float sensor_block_w = 0.0f;
                  const bool include_perf = want_perf_table && !perf_table_rendered;
                  const size_t next_idx = HudElements::render_sensor_table_block(idx, sensor_rows, &sensor_block_w, include_perf);
                  if (include_perf && sensor_block_w > 0.0f)
                     perf_table_rendered = true;
                  max_sensor_block_w = std::max(max_sensor_block_w, sensor_block_w);
                  if (next_idx > idx || (include_perf && sensor_block_w > 0.0f)) {
                     const float post_gap = std::max(1.0f, real_params->sensor_group_spacing * effective_scale * 0.25f);
                     ImGui::Dummy(ImVec2(0.0f, post_gap));
                     if (custom_bg) {
                        const float cur_y = ImGui::GetCursorScreenPos().y;
                        const float span_w = sensor_block_w > 0.0f
                           ? std::ceil(sensor_block_w + pad_x * 2.0f)
                           : window_size.x;
                        if (cur_y > sensor_y0)
                           bg_spans.push_back({sensor_y0, cur_y, win_x0 + span_w, sensor_bg_alpha});
                     }
                  }
                  ImGui::PopStyleVar();
                  HUDElements.place = static_cast<int>(next_idx);
                  idx = next_idx;
                  continue;
               }
               const bool at_limit = real_params->sensor_max_rows != 0 &&
                                     sensor_rows >= real_params->sensor_max_rows;
               if (at_limit || !HudElements::is_sensor_visible(*real_params, func.value)) {
                  ++HUDElements.place;
                  ++idx;
                  continue;
               }
               ++sensor_rows;
            }
#endif
            if (is_suppressed_bottom_info(func.name) || is_suppressed_classic_fps(func.name)) {
               ++HUDElements.place;
               ++idx;
               continue;
            }

            if (!open_classic_table())
               break;
            if(!real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && func.name != "exec" && func.name != "fps_metrics")
               ImGui::TableNextRow();
            const int cols_before = HUDElements.table_columns_count;
            func.run();
            if (HUDElements.table_columns_count != cols_before || func.name == "frame_timing" || func.name == "graphs" || func.name == "duration")
               had_classic_elements = true;
            const ImVec2 item_min = ImGui::GetItemRectMin();
            const ImVec2 item_max = ImGui::GetItemRectMax();
            if (item_max.x > win_x0)
               max_classic_w = std::max(max_classic_w, item_max.x - win_x0 + pad_x);
            if (custom_bg && classic_span_active) {
               if (item_min.y >= classic_span_y0 - 1.0f && item_max.x + pad_x > classic_span_x1)
                  classic_span_x1 = std::min(win_x1_limit, item_max.x + pad_x);
            }
            HUDElements.place += 1;
            ++idx;
            if(!HUDElements.ordered_functions.empty() && real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && HUDElements.ordered_functions.size() != (size_t)HUDElements.place)
               horizontal_separator(params);
         }

         if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal]) {
            if (HUDElements.table_columns_count > 0 && HUDElements.table_columns_count < 65 )
               real_params->table_columns = HUDElements.table_columns_count;
         }
         if (table_open) {
            close_classic_table();
            if (real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] && !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal_stretch])
               window_size = ImVec2(ImGui::GetWindowWidth(), real_params->height);
         }
         HUDElements.table_columns_count = 0;

#ifdef __linux__
         if (want_perf_table && !perf_table_rendered) {
            const float sensor_y0 = bg_spans.empty() ? win_y0 : bg_spans.back().y1;
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 0.0f));
            if (had_classic_elements) {
               const float pre_gap = std::max(1.0f, real_params->sensor_group_spacing * effective_scale * 0.45f);
               ImGui::Dummy(ImVec2(0.0f, pre_gap));
            }
            float perf_w = 0.0f;
            unsigned dummy_rows = 0;
            HudElements::render_sensor_table_block(HUDElements.ordered_functions.size(), dummy_rows, &perf_w, true);
            if (perf_w > 0.0f) {
               perf_table_rendered = true;
               max_sensor_block_w = std::max(max_sensor_block_w, perf_w);
               const float post_gap = std::max(1.0f, real_params->sensor_group_spacing * effective_scale * 0.25f);
               ImGui::Dummy(ImVec2(0.0f, post_gap));
               if (custom_bg) {
                  const float cur_y = ImGui::GetCursorScreenPos().y;
                  const float span_w = std::ceil(perf_w + pad_x * 2.0f);
                  if (cur_y > sensor_y0)
                     bg_spans.push_back({sensor_y0, cur_y, win_x0 + span_w, sensor_bg_alpha});
               }
            }
            ImGui::PopStyleVar();
         }
#endif
      }

      const auto steady_now = std::chrono::steady_clock::now();
      const bool show_toast = HUDElements.reset_toast_until > steady_now;
      if (!real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
          (HUDElements.stats_paused || show_toast)) {
         ImFont* badge_font = data.font_sensor ? data.font_sensor
            : (data.font_secondary ? data.font_secondary : data.font_small);
         if (badge_font)
            ImGui::PushFont(badge_font);
         if (HUDElements.stats_paused) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 2.0f);
            HUDElements.TextColored(HUDElements.colors.engine, "%s", "STATS PAUSED");
            max_extra_w = std::max(max_extra_w, ImGui::CalcTextSize("STATS PAUSED").x + pad_x * 2.0f + 4.0f);
         }
         if (show_toast) {
            ImFontBaked* baked = ImGui::GetFontBaked();
            const bool has_check = baked && baked->FindGlyphNoFallback(0x2713) != nullptr;
            const char* toast_txt = has_check ? "Statistics reset \xE2\x9C\x93" : "Statistics reset " ICON_FK_CHECK;
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 2.0f);
            HUDElements.TextColored(HUDElements.colors.status, "%s", toast_txt);
            max_extra_w = std::max(max_extra_w, ImGui::CalcTextSize(toast_txt).x + pad_x * 2.0f + 4.0f);
         }
         if (badge_font)
            ImGui::PopFont();
      }

      float bottom = 6.0f;
      if (real_params->enabled[OVERLAY_PARAM_ENABLED_hud_compact]) {
         // end at the last line box; imgui's rounding puts descenders up to 2 font px below it
         bottom = 2.0f * effective_scale - ImGui::GetStyle().ItemSpacing.y - ImMin(ImGui::GetStyle().CellPadding.y, 0.0f);
         if (real_params->enabled[OVERLAY_PARAM_ENABLED_text_outline] && real_params->text_outline_thickness > 0.0f)
            bottom += ceilf(real_params->text_outline_thickness);
      }
      if (!real_params->enabled[OVERLAY_PARAM_ENABLED_fps_only] &&
          !real_params->enabled[OVERLAY_PARAM_ENABLED_horizontal] &&
          real_params->auto_width) {
         float measured_w = had_classic_elements ? std::max(scaled_classic_w, max_classic_w) : 0.0f;
         if (max_sensor_block_w > 0.0f)
            measured_w = std::max(measured_w, std::ceil(max_sensor_block_w + pad_x * 2.0f));
         if (max_extra_w > 0.0f)
            measured_w = std::max(measured_w, std::ceil(max_extra_w));
         if (measured_w > 0.0f)
            window_size.x = measured_w;
      }
      window_size = ImVec2(window_size.x, ImGui::GetCursorPosY() + bottom);
      if (dl) {
         if (!bg_spans.empty()) {
            const float final_y1 = win_y0 + window_size.y;
            if (final_y1 > bg_spans.back().y1)
               bg_spans.back().y1 = final_y1;
         }
         dl->ChannelsSetCurrent(0);
         for (size_t i = 0; i < bg_spans.size(); ++i) {
            const auto& span = bg_spans[i];
            if (span.alpha <= 0.0f || span.y1 <= span.y0 || span.x1 <= win_x0)
               continue;
            ImVec4 bg_v4 = HUDElements.colors.background;
            bg_v4.w = span.alpha;
            const ImU32 bg_col = ImGui::ColorConvertFloat4ToU32(bg_v4);
            ImDrawFlags rflags = ImDrawFlags_None;
            if (real_params->round_corners > 0.0f && bg_spans.size() > 1) {
               if (i == 0) rflags = ImDrawFlags_RoundCornersTop;
               else if (i + 1 == bg_spans.size()) rflags = ImDrawFlags_RoundCornersBottom;
               else rflags = ImDrawFlags_RoundCornersNone;
            }
            dl->AddRectFilled(ImVec2(win_x0, span.y0), ImVec2(span.x1, span.y1),
                              bg_col, real_params->round_corners, rflags);
         }
         dl->ChannelsMerge();
      }
      if(logger->is_active())
         ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(data.main_window_pos.x + window_size.x - 15, data.main_window_pos.y + 15), 10, real_params->engine_color, 20);
      ImGui::End();
      if((now - logger->last_log_end()) < 12s && !logger->is_active())
         render_benchmark(data, params, window_size, height, now);
   }

   if(real_params->enabled[OVERLAY_PARAM_ENABLED_fcat])
     {
       fcatstatus.update(&params);
       auto window_corners = fcatstatus.get_overlay_corners();
       auto p_min=window_corners[0];
       auto p_max=window_corners[1];
       auto window_size= window_corners[2];
       ImGui::SetNextWindowPos(p_min, ImGuiCond_Always);
       ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0,0));
       ImGui::SetNextWindowSize(window_size);
       ImGui::Begin("FCAT", &fcat_open, ImGuiWindowFlags_NoDecoration| ImGuiWindowFlags_NoBackground);
       ImGui::GetWindowDrawList()->AddRectFilled(p_min,p_max,fcatstatus.get_next_color(data),0.0);
       ImGui::End();
       ImGui::PopStyleVar();
     }
}

void init_cpu_stats(overlay_params& params)
{
#ifdef __linux__
   auto& enabled = params.enabled;
   enabled[OVERLAY_PARAM_ENABLED_cpu_stats] = cpuStats.Init()
                           && enabled[OVERLAY_PARAM_ENABLED_cpu_stats];
   enabled[OVERLAY_PARAM_ENABLED_cpu_temp] = cpuStats.GetCpuFile()
                           && enabled[OVERLAY_PARAM_ENABLED_cpu_temp];
#endif
}

struct pci_bus {
   int domain;
   int bus;
   int slot;
   int func;
};

#ifdef __linux__
static void parse_proton_version(std::string wineProcess, std::string postfix)
{
   stringstream ss;
   ss << dirname((char*)wineProcess.c_str()) << postfix;
   string protonVersion = ss.str();
   ss.str(""); ss.clear();
   ss << read_line(protonVersion);
   std::getline(ss, wineVersion, ' '); // skip first number string
   std::getline(ss, wineVersion, ' ');
   trim(wineVersion);
   string toReplace = "proton-";
   size_t pos = wineVersion.find(toReplace);
   if (pos != std::string::npos) {
      // If found replace
      wineVersion.replace(pos, toReplace.length(), "Proton ");
   }
   else {
      // If not found insert for non official proton builds
      wineVersion.insert(0, "Proton ");
   }
}
#endif

void init_system_info(){
   #ifdef __linux__
      const char* ld_preload = getenv("LD_PRELOAD");
      if (ld_preload)
         unsetenv("LD_PRELOAD");

      ram =  exec("sed -n 's/^MemTotal: *\\([0-9]*\\).*/\\1/p' /proc/meminfo");
      trim(ram);
      cpu =  exec("sed -n 's/^model name.*: \\(.*\\)/\\1/p' /proc/cpuinfo | sed 's/([^)]*)//g' | tail -n1");
      trim(cpu);
      kernel = exec("uname -r");
      trim(kernel);
      os = exec("sed -n 's/PRETTY_NAME=\\(.*\\)/\\1/p' /etc/os-release");
      os.erase(remove(os.begin(), os.end(), '\"' ), os.end());
      trim(os);
      cpusched = read_line("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");

      const char* mangohud_recursion = getenv("MANGOHUD_RECURSION");
      if (!mangohud_recursion) {
         setenv("MANGOHUD_RECURSION", "1", 1);
         // driver = exec("glxinfo -B | sed -n 's/^OpenGL version.*: \\(.*\\)/\\1/p' | sed 's/([^)]*)//g;s/  / /g'");
         // trim(driver);
         unsetenv("MANGOHUD_RECURSION");
      } else {
         driver = "MangoHud glxinfo recursion detected";
      }

// Get WINE version

      wineProcess = get_exe_path();
      auto n = wineProcess.find_last_of('/');
      string preloader = wineProcess.substr(n + 1);
      if (preloader == "wine-preloader" || preloader == "wine64-preloader") {
         // Check if using Proton
         if (wineProcess.find("/dist/bin/wine") != std::string::npos
            || wineProcess.find("/files/bin/wine") != std::string::npos
            || wineProcess.find("/dist/bin-wow64/wine") != std::string::npos
            || wineProcess.find("/files/bin-wow64/wine") != std::string::npos)
         {
            parse_proton_version(wineProcess, "/../../version");
         }
         else if (wineProcess.find("/files/lib/wine") != std::string::npos)
         {
            parse_proton_version(wineProcess, "/../../../../version");
         }
         else {
            char *dir = dirname((char*)wineProcess.c_str());
            stringstream findVersion;
            if (preloader == "wine-preloader")
               findVersion << "\"" << dir << "/wine\" --version";
            else
               findVersion << "\"" << dir << "/wine64\" --version";
            const char *wine_env = getenv("WINELOADERNOEXEC");
            if (wine_env)
               unsetenv("WINELOADERNOEXEC");
            wineVersion = exec(findVersion.str());
            trim(wineVersion);
            SPDLOG_DEBUG("WINE version: {}", wineVersion);
            if (wine_env)
               setenv("WINELOADERNOEXEC", wine_env, 1);
         }
      }
      else {
           wineVersion = "";
      }

      check_for_vkbasalt_and_gamemode();

      if (ld_preload)
         setenv("LD_PRELOAD", ld_preload, 1);

      SPDLOG_DEBUG("Ram:{}", ram);
      SPDLOG_DEBUG("Cpu:{}", cpu);
      SPDLOG_DEBUG("Kernel:{}", kernel);
      SPDLOG_DEBUG("Os:{}", os);
      SPDLOG_DEBUG("Driver:{}", driver);
      SPDLOG_DEBUG("CPU Scheduler:{}", cpusched);
#endif
}

void check_for_vkbasalt_and_gamemode() {
#ifdef __linux__
   static bool checked = false;
   if (checked)
      return;

   if (lib_loaded("gamemode", HUDElements.g_gamescopePid))
      HUDElements.gamemode_bol = true;

   if (lib_loaded("vkbasalt", HUDElements.g_gamescopePid))
      HUDElements.vkbasalt_bol = true;

   checked = true;
#endif
}

void next_hud_position(){
   auto params = get_params();
   if (params->position < (overlay_param_position::LAYER_POSITION_COUNT - 1)){
      params->position = static_cast<overlay_param_position>(params->position + 1);
   } else {
      params->position = static_cast<overlay_param_position>(0);
   }
}

void set_stats_paused(bool paused)
{
   HUDElements.set_stats_paused_state(paused);
   if (fpsmetrics)
      fpsmetrics->set_paused(paused);
#ifdef __linux__
   hardware_sensors::set_paused(paused);
#endif
   if (auto params = get_params())
      params->enabled[OVERLAY_PARAM_ENABLED_stats_paused] = paused;
}

void perform_full_stats_reset()
{
   const uint64_t seq = g_stats_reset_seq.fetch_add(1, std::memory_order_acq_rel) + 1;
   if (fpsmetrics)
      fpsmetrics->reset_metrics();
   std::fill(frametime_data.begin(), frametime_data.end(), 0.f);
   frametime_valid_count = 0;
   min_frametime = 0.0;
   max_frametime = 0.0;
   frametime = 0.f;
   fps = 0.0;
   HUDElements.reset_session_timer();
   if (HUDElements.sw_stats) {
      std::memset(HUDElements.sw_stats->frames_stats, 0, sizeof(HUDElements.sw_stats->frames_stats));
      HUDElements.sw_stats->fps = 0.0;
      HUDElements.sw_stats->n_frames_since_update = 0;
      HUDElements.sw_stats->last_fps_update = os_time_get_nano();
      HUDElements.sw_stats->last_present_time = 0;
      HUDElements.sw_stats->reset_seq = seq;
   }
   HUDElements.min = 0;
   HUDElements.max = 0;
   HUDElements.cpu_temp_max = 0;
   HUDElements.gpu_temp_max = 0;
   HUDElements.gpu_core_max = 0;
   HUDElements.gpu_mem_max = 0;
#ifdef __linux__
   hardware_sensors::reset_stats();
#endif
   auto params = HUDElements.params ? HUDElements.params : get_params();
   if (params && params->enabled[OVERLAY_PARAM_ENABLED_reset_notification]) {
      HUDElements.reset_toast_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
   } else {
      HUDElements.reset_toast_until = std::chrono::steady_clock::time_point{};
   }
}
