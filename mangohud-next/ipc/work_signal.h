#pragma once

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <poll.h>
#include <sd-bus.h>
#include <sys/eventfd.h>
#include <time.h>
#include "../server/common/helpers.hpp"

class WorkSignal {
    unique_fd fd = unique_fd::adopt(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));

public:
    void notify() {
        if (!fd)
            return;
        uint64_t value = 1;
        while (write(fd.get(), &value, sizeof(value)) < 0 && errno == EINTR) {}
    }

    int wait(sd_bus* bus, uint64_t timeout_us) {
        if (!fd)
            return sd_bus_wait(bus, timeout_us);
        int bus_fd = sd_bus_get_fd(bus);
        if (bus_fd < 0)
            return bus_fd;
        int events = sd_bus_get_events(bus);
        if (events < 0)
            return events;
        uint64_t deadline;
        int r = sd_bus_get_timeout(bus, &deadline);
        if (r < 0)
            return r;
        if (r > 0) {
            timespec now{};
            if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
                return -errno;
            uint64_t now_us = uint64_t(now.tv_sec) * 1000000 + now.tv_nsec / 1000;
            timeout_us = std::min(timeout_us, deadline > now_us ? deadline - now_us : 0);
        }
        pollfd fds[] = {{bus_fd, static_cast<short>(events), 0}, {fd.get(), POLLIN, 0}};
        timespec timeout{static_cast<time_t>(timeout_us / 1000000),
                         static_cast<long>((timeout_us % 1000000) * 1000)};
        r = ppoll(fds, 2, &timeout, nullptr);
        if (r < 0)
            return -errno;
        if (fds[1].revents & POLLIN) {
            uint64_t value;
            while (read(fd.get(), &value, sizeof(value)) < 0 && errno == EINTR) {}
        }
        return r;
    }
};
