#pragma once
#ifndef MANGOHUD_LOGGING_H
#define MANGOHUD_LOGGING_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "timing.hpp"

#include "overlay_params.h"

struct logData{
  double fps;
  float frametime;
  float cpu_load;
  float cpu_power;
  int cpu_mhz;
  int gpu_load;
  int cpu_temp;
  int gpu_temp;
  int gpu_core_clock;
  int gpu_mem_clock;
  int gpu_power;
  float gpu_vram_used;
  float ram_used;
  float swap_used;
  float process_rss;

  Clock::duration previous;
};

class Logger {
public:
  explicit Logger(const overlay_params& params);
  ~Logger();

  void start_logging();
  void stop_logging();
  void retire();

  bool is_active() const { return m_logging_on.load(std::memory_order_relaxed); }

  void record_frame(float frametime);
  void update_metrics(const logData& data);

  void upload_last_log();
  void upload_last_logs();

  struct Benchmark {
    Clock::time_point start;
    Clock::time_point end;
    std::vector<std::pair<std::string, float>> percentiles;
  };
  std::optional<Benchmark> get_benchmark(Clock::time_point now) const;
  std::atomic<bool> autostart_init{false};

private:
  void logging();
  void log_sample(logData sample, float frametime);
  void finish_logging();
  void write_sample(const logData& sample);
  void calculate_benchmark_data();

  std::string m_output_folder;
  const int64_t m_log_interval;
  const int64_t m_log_duration;
  const bool m_log_versioning;
  const std::vector<std::string> m_fps_metrics;
  const int m_control;

  mutable std::mutex m_mutex;
  std::mutex m_sample_mutex;
  std::condition_variable m_cv;
  std::thread m_log_thread;
  std::atomic<bool> m_logging_on{false};
  // Session changes take m_mutex before m_sample_mutex.
  bool m_retired = false;
  uint64_t m_session = 0;
  std::optional<float> m_frametime;
  double m_frametime_sum = 0;
  uint64_t m_frame_count = 0;
  bool m_skip_first_frame = false;
  std::optional<logData> m_latest_metrics;
  std::string m_system_info;
  std::string m_device_name;
  std::vector<logData> m_log_array;
  std::vector<std::string> m_log_files;
  Clock::time_point m_log_start;
  std::optional<Benchmark> m_benchmark;
  std::ofstream m_output_file;
};

std::shared_ptr<Logger> get_logger();

extern std::string os, cpu, gpu, ram, kernel, driver, cpusched;
extern bool sysInfoFetched;

std::string exec(std::string command);

#endif //MANGOHUD_LOGGING_H
