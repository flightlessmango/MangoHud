#pragma once

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <spdlog/spdlog.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

class StatisticsCsv {
public:
    static std::string resolve_log_directory(std::string_view configured) {
        while (!configured.empty() && std::isspace(static_cast<unsigned char>(configured.front())))
            configured.remove_prefix(1);
        while (!configured.empty() && std::isspace(static_cast<unsigned char>(configured.back())))
            configured.remove_suffix(1);

        if (configured.empty()) {
            if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
                return std::string(xdg) + "/MangoHud/logs";
            if (const char* home = std::getenv("HOME"); home && *home)
                return std::string(home) + "/.local/share/MangoHud/logs";
            return {};
        }

        if (configured == "~") {
            if (const char* home = std::getenv("HOME"); home && *home)
                return std::string(home);
        } else if (configured.starts_with("~/")) {
            if (const char* home = std::getenv("HOME"); home && *home)
                return std::string(home) + std::string(configured.substr(1));
        }
        return std::string(configured);
    }

    static std::string sanitize_prefix_part(std::string_view raw) {
        std::string out;
        out.reserve(raw.size());
        for (char ch : raw) {
            const unsigned char uch = static_cast<unsigned char>(ch);
            if (std::isalnum(uch) || ch == '-' || ch == '_' || ch == '.')
                out.push_back(ch);
            else if (ch == ' ')
                out.push_back('_');
        }
        if (out.empty())
            out = "client";
        return out;
    }

    static std::string utc_iso_timestamp(std::chrono::system_clock::time_point tp = std::chrono::system_clock::now()) {
        const auto secs = std::chrono::time_point_cast<std::chrono::seconds>(tp);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(tp - secs).count();
        const std::time_t tt = std::chrono::system_clock::to_time_t(secs);
        std::tm tm{};
        gmtime_r(&tt, &tm);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03lldZ",
                      tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                      tm.tm_hour, tm.tm_min, tm.tm_sec,
                      static_cast<long long>(ms));
        return std::string(buf);
    }

    static std::string local_filename_timestamp(std::chrono::system_clock::time_point tp = std::chrono::system_clock::now()) {
        const std::time_t tt = std::chrono::system_clock::to_time_t(tp);
        std::tm tm{};
        localtime_r(&tt, &tm);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d_%02d-%02d-%02d",
                      tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                      tm.tm_hour, tm.tm_min, tm.tm_sec);
        return std::string(buf);
    }

    bool open(const std::string& directory, const std::string& prefix, const char* header) {
        close();
        const std::string resolved_dir = resolve_log_directory(directory);
        if (resolved_dir.empty()) {
            SPDLOG_ERROR("CSV logging skipped: cannot resolve log directory");
            return false;
        }

        std::error_code ec;
        std::filesystem::create_directories(resolved_dir, ec);
        if (ec) {
            SPDLOG_ERROR("CSV logging failed to create directory '{}': {}", resolved_dir, ec.message());
            return false;
        }

        const std::string stamp = local_filename_timestamp();
        const std::filesystem::path dir_path(resolved_dir);
        int fd = -1;
        std::filesystem::path candidate;
        for (int attempt = 0; attempt < 1000; ++attempt) {
            const std::string suffix = attempt == 0 ? "" : ("-" + std::to_string(attempt));
            candidate = dir_path / (prefix + "-" + stamp + suffix + ".csv");
            fd = ::open(candidate.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
            if (fd >= 0)
                break;
            if (errno != EEXIST)
                break;
        }
        if (fd < 0) {
            SPDLOG_ERROR("CSV logging failed to open file in '{}': {}", resolved_dir, strerror(errno));
            return false;
        }

        FILE* stream = ::fdopen(fd, "w");
        if (!stream) {
            ::close(fd);
            std::filesystem::remove(candidate, ec);
            SPDLOG_ERROR("CSV logging fdopen failed for '{}': {}", candidate.string(), strerror(errno));
            return false;
        }
        file.reset(stream);
        active_path = candidate.string();
        std::string sum = active_path;
        if (sum.ends_with(".csv"))
            sum.resize(sum.size() - 4);
        active_summary_path = sum + "_summary.csv";
        started_steady = std::chrono::steady_clock::now();
        started_system = std::chrono::system_clock::now();
        row_count = 0;
        std::fputs(header, file.get());
        std::fflush(file.get());
        SPDLOG_INFO("CSV logging started: {}", active_path);
        return true;
    }

    FILE* configure(bool enabled, const std::string& directory,
                    const std::string& prefix, const char* header) {
        const std::string requested = enabled ? resolve_log_directory(directory) : std::string{};
        if (requested != destination) {
            destination = requested;
            if (!destination.empty())
                open(destination, prefix, header);
            else
                close();
        }
        if (file && std::ferror(file.get()))
            close();
        return get();
    }

    void close() {
        if (file) {
            std::fflush(file.get());
            file.reset();
        }
        active_path.clear();
        active_summary_path.clear();
        row_count = 0;
    }

    bool is_open() const { return file != nullptr; }
    FILE* get() const { return file.get(); }
    const std::string& path() const { return active_path; }
    const std::string& summary_path() const { return active_summary_path; }
    std::chrono::steady_clock::time_point started_at() const { return started_steady; }
    void increment_rows() { ++row_count; }
    uint64_t rows() const { return row_count; }

    static void field(FILE* out, std::string_view value) {
        std::fputc('"', out);
        for (const char ch : value) {
            if (ch == '"')
                std::fputc('"', out);
            std::fputc(ch, out);
        }
        std::fputc('"', out);
    }

private:
    struct CloseFile {
        void operator()(FILE* file) const { std::fclose(file); }
    };
    std::string destination;
    std::string active_path;
    std::string active_summary_path;
    std::chrono::steady_clock::time_point started_steady{};
    std::chrono::system_clock::time_point started_system{};
    uint64_t row_count = 0;
    std::unique_ptr<FILE, CloseFile> file;
};
