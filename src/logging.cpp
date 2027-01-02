#include <sstream>
#include <iomanip>
#include <array>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <spdlog/spdlog.h>
#include "logging.h"
#include "overlay.h"
#include "config.h"
#include "file_utils.h"
#include "string_utils.h"
#include "version.h"
#include "fps_metrics.h"

using namespace std;

string os, cpu, gpu, ram, kernel, driver, cpusched;
bool sysInfoFetched = false;

string exec(string command) {
#ifndef _WIN32
    command = "unset LD_PRELOAD; " + command;
#endif
    std::array<char, 128> buffer;
    std::string result;
    auto deleter = [](FILE* ptr){ pclose(ptr); };
    std::unique_ptr<FILE, decltype(deleter)> pipe(popen(command.c_str(), "r"), deleter);
    if (!pipe) {
      return "popen failed!";
    }
    while (fgets(buffer.data(), buffer.size(), pipe.get()) != nullptr) {
      result += buffer.data();
    }
    return result;
}

static void upload_file(std::string logFile){
  std::string command = "curl --include --request POST https://flightlessmango.com/logs -F 'log[game_id]=26506' -F 'log[user_id]=176' -F 'attachment=true' -A 'mangohud' ";
  command += " -F 'log[uploads][]=@" + logFile + "'";

  command += " | grep Location | cut -c11-";
  std::string url = exec(command);
  std::cout << "upload url: " << url;
  exec("xdg-open " + url);
}

static void upload_files(const std::vector<std::string>& logFiles){
  std::string command = "curl --include --request POST https://flightlessmango.com/logs -F 'log[game_id]=26506' -F 'log[user_id]=176' -F 'attachment=true' -A 'mangohud' ";
  for (auto& file : logFiles)
    command += " -F 'log[uploads][]=@" + file + "'";

  command += " | grep Location | cut -c11-";
  std::string url = exec(command);
  std::cout << "upload url: " << url;
  exec("xdg-open " + url);
}

static bool compareByFps(const logData &a, const logData &b)
{
    return a.fps < b.fps;
}

static void writeSummary(string filename, const std::vector<logData>& logArray){
  // if the log is stopped/started too fast we might end up with an empty vector.
  // in that case, just bail.
  if (logArray.empty())
    return;

  filename = filename.substr(0, filename.size() - 4);
  filename += "_summary.csv";
  SPDLOG_INFO("{}", filename);
  SPDLOG_DEBUG("Writing summary log file [{}]", filename);
  std::ofstream out(filename, ios::out | ios::app);
  if (out){
    out << "0.1% Min FPS," << "1% Min FPS," << "97% Percentile FPS," 
        << "Average FPS," << "GPU Load," << "CPU Load," << "Average Frame Time,"
        << "Average GPU Temp," << "Average CPU Temp," << "Average VRAM Used,"
        << "Average RAM Used," << "Average Swap Used," << "Peak GPU Load,"
        << "Peak CPU Load," << "Peak GPU Temp," << "Peak CPU Temp,"
        << "Peak VRAM Used," << "Peak RAM Used," << "Peak Swap Used" << "\n";
    std::vector<logData> sorted = logArray;
    std::sort(sorted.begin(), sorted.end(), compareByFps);
    float total = 0.0f;
    float total_gpu = 0.0f;
    float total_cpu = 0.0f;
    int total_gpu_temp = 0.0f;
    int total_cpu_temp = 0.0f;
    float total_vram = 0.0f;
    float total_ram = 0.0f;
    float total_swap = 0.0f;
    int peak_gpu = 0.0f;
    float peak_cpu = 0.0f;
    int peak_gpu_temp = 0.0f;
    int peak_cpu_temp = 0.0f;
    float peak_vram = 0.0f;
    float peak_ram = 0.0f;
    float peak_swap = 0.0f;
    float result;
    std::vector<float> fps_values;
    for (auto& data : sorted)
      fps_values.push_back(data.frametime);

    std::unique_ptr<fpsMetrics> fpsmetrics;
    std::vector<std::string> metrics {"0.001", "0.01", "0.97"};
    fpsmetrics = std::make_unique<fpsMetrics>(metrics, fps_values);
    auto metrics_copy = fpsmetrics->copy_metrics();
    for (auto& metric : metrics_copy)
      out << metric.value << ",";

    fpsmetrics.reset();

    total = 0;
    for (auto input : sorted){
      total = total + input.frametime;
      total_gpu = total_gpu + input.gpu_load;
      total_cpu = total_cpu + input.cpu_load;
      total_gpu_temp = total_gpu_temp + input.gpu_temp;
      total_cpu_temp = total_cpu_temp + input.cpu_temp;
      total_vram = total_vram + input.gpu_vram_used;
      total_ram = total_ram + input.ram_used;
      total_swap = total_swap + input.swap_used;
      peak_gpu = std::max(peak_gpu, input.gpu_load);
      peak_cpu = std::max(peak_cpu, input.cpu_load);
      peak_gpu_temp = std::max(peak_gpu_temp, input.gpu_temp);
      peak_cpu_temp = std::max(peak_cpu_temp, input.cpu_temp);
      peak_vram = std::max(peak_vram, input.gpu_vram_used);
      peak_ram = std::max(peak_ram, input.ram_used);
      peak_swap = std::max(peak_swap, input.swap_used);
    }
    // Average FPS
    result = 1000 / (total / sorted.size());
    out << fixed << setprecision(1) << result << ",";
    // GPU Load (Average)
    result = total_gpu / sorted.size();
    out << result << ",";
    // CPU Load (Average)
    result = total_cpu / sorted.size();
    out << result << ",";
    // Average Frame Time
    result = total / sorted.size();
    out << result << ",";
    // Average GPU Temp
    result = total_gpu_temp / sorted.size();
    out << result << ",";
    // Average CPU Temp
    result = total_cpu_temp / sorted.size();
    out << result << ",";
    // Average VRAM Used
    result = total_vram / sorted.size();
    out << result << ",";
    // Average RAM Used
    result = total_ram / sorted.size();
    out << result << ",";
    // Average Swap Used
    result = total_swap / sorted.size();
    out << result << ",";
    // Peak GPU Load
    out << peak_gpu << ",";
    // Peak CPU Load
    out << peak_cpu << ",";
    // Peak GPU Temp
    out << peak_gpu_temp << ",";
    // Peak CPU Temp
    out << peak_cpu_temp << ",";
    // Peak VRAM Used
    out << peak_vram << ",";
    // Peak RAM Used
    out << peak_ram << ",";
    // Peak Swap Used
    out << peak_swap;
  } else {
    SPDLOG_ERROR("Failed to write log file");
  }
  out.close();
}

static void writeFileHeaders(ofstream& out, bool log_versioning, const std::string& system_info){
    if (log_versioning){
      printf("log versioning");
      out << "v1" << endl;
      out << MANGOHUD_VERSION << endl;
      out << "---------------------SYSTEM INFO---------------------" << endl;
    }

    out << "os," << "cpu," << "gpu," << "ram," << "kernel," << "driver," << "cpuscheduler" << endl;
    out << system_info << endl;

    if (log_versioning)
      out << "--------------------FRAME METRICS--------------------" << endl;

    out << "fps," << "frametime," << "cpu_load," << "cpu_power," << "gpu_load,"
        << "cpu_temp," << "gpu_temp," << "gpu_core_clock," << "gpu_mem_clock,"
        << "gpu_vram_used," << "gpu_power," << "ram_used," << "swap_used,"
        << "process_rss," << "cpu_mhz," << "elapsed" << endl;

}

void Logger::write_sample(const logData& sample){
  if (!m_output_file.is_open()){
    m_output_file.open(m_log_files.back(), ios::out | ios::app);
    if (m_output_file)
      writeFileHeaders(m_output_file, m_log_versioning, m_system_info);
  }

  if (m_output_file){
    m_output_file << sample.fps << ",";
    m_output_file << sample.frametime << ",";
    m_output_file << sample.cpu_load << ",";
    m_output_file << sample.cpu_power << ",";
    m_output_file << sample.gpu_load << ",";
    m_output_file << sample.cpu_temp << ",";
    m_output_file << sample.gpu_temp << ",";
    m_output_file << sample.gpu_core_clock << ",";
    m_output_file << sample.gpu_mem_clock << ",";
    m_output_file << sample.gpu_vram_used << ",";
    m_output_file << sample.gpu_power << ",";
    m_output_file << sample.ram_used << ",";
    m_output_file << sample.swap_used << ",";
    m_output_file << sample.process_rss << ",";
    m_output_file << sample.cpu_mhz << ",";
    m_output_file << std::chrono::duration_cast<std::chrono::nanoseconds>(sample.previous).count() << "\n";
    m_output_file.flush();
  } else {
    printf("MANGOHUD: Failed to write log file\n");
  }
}

static string get_log_suffix(){
  time_t now_log = time(0);
  tm *log_time = localtime(&now_log);
  std::ostringstream buffer;
  buffer << std::put_time(log_time, "%Y-%m-%d_%H-%M-%S") << ".csv";
  string log_name = buffer.str();
  return log_name;
}

Logger::Logger(const overlay_params& params)
  : m_output_folder(params.output_folder),
    m_log_interval(params.log_interval),
    m_log_duration(params.log_duration),
    m_log_versioning(params.enabled[OVERLAY_PARAM_ENABLED_log_versioning]),
    m_fps_metrics(params.fps_metrics),
    m_control(params.control)
{
  if(m_output_folder.empty()) m_output_folder = std::getenv("HOME");
  SPDLOG_DEBUG("Logger constructed!");
}

Logger::~Logger() {
  {
    std::lock_guard lock(m_mutex);
    std::lock_guard samples_lock(m_sample_mutex);
    m_retired = true;
  }
  m_cv.notify_all();
  if (m_log_thread.joinable())
    m_log_thread.join();
}

void Logger::start_logging() {
  std::lock_guard lock(m_mutex);
  if (m_retired || is_active())
    return;

  std::string program = get_wine_exe_name();

  if (program.empty())
      program = get_program_name();

  m_device_name = gpu;
  m_system_info = os + "," + cpu + "," + m_device_name + "," + ram + "," + kernel + "," + driver + "," + cpusched;
  if (m_log_interval != 0 && !m_log_thread.joinable()) {
    m_log_thread = std::thread(&Logger::logging, this);
    pthread_setname_np(m_log_thread.native_handle(), "mangohud-log");
  }
  m_log_files.emplace_back(m_output_folder + "/" + program + "_" + get_log_suffix());
  m_log_start = Clock::now();

  std::lock_guard samples_lock(m_sample_mutex);
  m_latest_metrics.reset();
  m_frametime.reset();
  m_frametime_sum = 0;
  m_frame_count = 0;
  m_skip_first_frame = true;
  ++m_session;
  m_logging_on.store(true, std::memory_order_relaxed);
}

void Logger::stop_logging() {
  std::lock_guard lock(m_mutex);
  if (is_active())
    finish_logging();
}

void Logger::retire() {
  {
    std::lock_guard lock(m_mutex);
    if (is_active())
      finish_logging();
    std::lock_guard samples_lock(m_sample_mutex);
    m_retired = true;
  }
  m_cv.notify_all();
}

void Logger::finish_logging() {
  m_benchmark = Benchmark{m_log_start, Clock::now(), {}};
  calculate_benchmark_data();
  try {
      if (m_output_file.is_open()) {
          m_output_file.close();
      }
  } catch (...) {
    SPDLOG_INFO("Something went wrong when closing output_file");
  }

  writeSummary(m_log_files.back(), m_log_array);

  m_log_array.clear();
#ifdef __linux__
  control_client_check(m_control, global_control_client, m_device_name);
  const char * cmd = "LoggingFinished";
  control_send(global_control_client, cmd, strlen(cmd), 0, 0);
#endif
  {
    std::lock_guard samples_lock(m_sample_mutex);
    m_logging_on.store(false, std::memory_order_relaxed);
  }
  m_cv.notify_all();
}

void Logger::logging() {
  std::unique_lock samples_lock(m_sample_mutex);
  for (;;) {
    m_cv.wait(samples_lock, [this] {
      return m_retired || (is_active() && m_latest_metrics && m_frametime);
    });
    if (m_retired)
      return;

    const auto session = m_session;
    // wait out the interval before reading, so the first row also covers a full interval
    m_cv.wait_for(samples_lock, std::chrono::milliseconds(m_log_interval), [this, session] {
      return m_retired || !is_active() || m_session != session;
    });
    if (m_retired)
      return;
    if (!is_active() || m_session != session)
      continue;

    const auto metrics = *m_latest_metrics;
    // m_frametime only holds the latest frame, so log the mean of every frame since the last row
    const float frametime = m_frame_count ? m_frametime_sum / m_frame_count : *m_frametime;
    m_frametime_sum = 0;
    m_frame_count = 0;
    samples_lock.unlock();
    {
      std::lock_guard lock(m_mutex);
      if (!m_retired && is_active() && m_session == session)
        log_sample(metrics, frametime);
    }

    samples_lock.lock();
  }
}

void Logger::record_frame(float frametime) {
  if (!is_active() || !std::isfinite(frametime) || frametime <= 0.0f)
    return;

  if (m_log_interval != 0) {
    std::lock_guard samples_lock(m_sample_mutex);
    if (is_active()) {
      // last_present_time isn't updated while the HUD is hidden, so the first frame can span that whole gap
      if (m_skip_first_frame) {
        m_skip_first_frame = false;
        return;
      }
      m_frametime_sum += frametime;
      ++m_frame_count;
      const bool first_frame = !m_frametime;
      m_frametime = frametime;
      if (first_frame)
        m_cv.notify_one();
    }
    return;
  }

  std::lock_guard lock(m_mutex);
  if (!is_active())
    return;

  std::optional<logData> metrics;
  {
    std::lock_guard samples_lock(m_sample_mutex);
    metrics = m_latest_metrics;
  }
  if (metrics)
    log_sample(*metrics, frametime);
}

void Logger::log_sample(logData sample, float frametime) {
  const auto elapsed = Clock::now() - m_log_start;
  sample.previous = elapsed;
  sample.frametime = frametime;
  sample.fps = 1000.0f / frametime;
  m_log_array.push_back(sample);
  write_sample(sample);

  if (m_log_duration && elapsed >= std::chrono::seconds(m_log_duration))
    finish_logging();
}

void Logger::update_metrics(const logData& data) {
  if (!is_active())
    return;

  std::lock_guard samples_lock(m_sample_mutex);
  if (!is_active())
    return;

  const bool first_metrics = !m_latest_metrics;
  m_latest_metrics = data;
  if (first_metrics)
    m_cv.notify_one();
}

std::optional<Logger::Benchmark> Logger::get_benchmark(Clock::time_point now) const {
  std::lock_guard lock(m_mutex);
  if (is_active() || !m_benchmark || now - m_benchmark->end >= 12s)
    return std::nullopt;
  return m_benchmark;
}

void Logger::upload_last_log() {
  std::lock_guard lock(m_mutex);
  if(m_log_files.empty()) return;
  std::thread(upload_file, m_log_files.back()).detach();
}

void Logger::upload_last_logs() {
  std::lock_guard lock(m_mutex);
  if(m_log_files.empty()) return;
  std::thread(upload_files, m_log_files).detach();
}

void Logger::calculate_benchmark_data(){
  vector<float> fps_values {};
  for (auto& point : m_log_array)
    fps_values.push_back(point.frametime);

  const std::vector<std::string> defaults{"0.97", "avg", "0.01", "0.001"};
  fpsMetrics fpsmetrics(m_fps_metrics.empty() ? defaults : m_fps_metrics, fps_values);
  for (const auto& metric : fpsmetrics.copy_metrics())
    m_benchmark->percentiles.emplace_back(metric.display_name, metric.value);
}
