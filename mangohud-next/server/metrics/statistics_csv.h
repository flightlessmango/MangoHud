#pragma once

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <unistd.h>

class StatisticsCsv {
public:
    bool open(const std::string& directory, const std::string& prefix, const char* header) {
        close();
        if (directory.empty())
            return false;
        const auto pattern = (std::filesystem::path(directory) / (prefix + "-XXXXXX.csv")).string();
        std::vector<char> filename(pattern.begin(), pattern.end());
        filename.push_back('\0');
        const int fd = mkstemps(filename.data(), 4);
        if (fd < 0)
            return false;
        auto* stream = fdopen(fd, "w");
        if (!stream) {
            ::close(fd);
            ::unlink(filename.data());
            return false;
        }
        file.reset(stream);
        std::fputs(header, file.get());
        return true;
    }

    FILE* configure(bool enabled, const std::string& directory,
                    const std::string& prefix, const char* header) {
        const auto requested = enabled ? directory : std::string{};
        if (requested != destination) {
            destination = requested;
            open(destination, prefix, header);
        }
        if (file && std::ferror(file.get()))
            close();
        return get();
    }

    void close() { file.reset(); }
    FILE* get() const { return file.get(); }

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
    std::unique_ptr<FILE, CloseFile> file;
};
