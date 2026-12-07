#include <signal.h>
#include <cstdint>
#include <algorithm>
#include <vector>
#include <drm/drm_fourcc.h>
#include <thread>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vulkan/vulkan.h>
#include <sys/socket.h>
#include "ipc.h"
#include "ipc_client.h"
#include "ipc_abi_hash.h"
#include "../server/config.h"
#include "../server/server.h"
#include "../server/common/helpers.hpp"

IPCServer::IPCServer(MangoHudServer* server_) : server(server_) {
    SPDLOG_DEBUG("init IPCServer");
    int r = sd_id128_randomize(&server_id);
    if (r < 0) {
        SPDLOG_ERROR("sd_id128_randomize {} ({})", r, strerror(-r));
        server_id = SD_ID128_NULL;
    }
}

void IPCServer::record_server_request() {
    std::lock_guard lock(clients_mtx);
    server_request_time = os_time_get_nano();
}

void IPCServer::start() {
    idle_since = os_time_get_nano();
    thread = std::thread(&IPCServer::dbus_thread, this);
}

bool IPCServer::should_stop(bool stop_on_idle) {
    if (stop.load())
        return true;

    prune_clients();
    std::lock_guard lock(clients_mtx);
    const auto now = os_time_get_nano();
    if (!stop_on_idle || !clients.empty()) {
        idle_since = now;
        return false;
    }
    if (now - std::max(idle_since, server_request_time) < 5'000'000'000LL)
        return false;

    SPDLOG_DEBUG("No clients remain; stopping server");
    return true;
}

int IPCServer::on_preflight(sd_bus_message* message, void* userdata, sd_bus_error*)
{
    auto* self = static_cast<IPCServer*>(userdata);
    self->record_server_request();
    const char* name = nullptr;
    int result = sd_bus_message_read(message, "s", &name);
    if (result <= 0)
        return result < 0 ? result : -EINVAL;

    const bool excluded = self->server->config->is_blacklisted(name);
    return sd_bus_reply_method_return(message, "bt", static_cast<int>(excluded), uint64_t(MANGOHUD_IPC_ABI_HASH));
}

std::shared_ptr<Client> IPCServer::focused_client(std::string_view display)
{
    const auto candidates = snapshot(clients, clients_mtx);
    std::shared_ptr<Client> only_client;
    size_t client_count = 0;

    for (const auto& client : candidates) {
        std::lock_guard lock(client->m);
        if (!client->active.load() || client->output_mode != OutputMode::Layer ||
            client->wayland_display != display)
            continue;
        if (client->focused())
            return client;
        only_client = client;
        ++client_count;
    }
    if (client_count == 1)
        return only_client;
    return nullptr;
}

IPCServer::~IPCServer() {
    stop.store(true);
    if (thread.joinable())
        thread.join();

    std::vector<std::shared_ptr<Client>> clients_;
    {
        std::lock_guard lock(clients_mtx);
        clients_.swap(clients);
    }

    for (auto& client : clients_)
        client->stop_and_join();
    clients_.clear();

    if (slot) sd_bus_slot_unref(slot);
    if (bus) sd_bus_unref(bus);
}

void IPCServer::prune_clients() {
    const auto candidates = snapshot(clients, clients_mtx);

    for (const auto& client : candidates) {
        if (kill(client->pid, 0) != 0)
            client->active.store(false);
    }

    std::vector<std::shared_ptr<Client>> retired;
    {
        std::lock_guard lock(clients_mtx);
        std::erase_if(clients, [&](const auto& client) {
            if (client->active.load())
                return false;
            retired.push_back(client);
            return true;
        });
    }

    for (const auto& client : retired) {
        SPDLOG_DEBUG("Client disconnected {}", client->pid);
        client->stop_and_join();
    }
}

int IPCServer::on_request_fd(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);

    sd_bus_creds *creds = nullptr;
    int r = sd_bus_query_sender_creds(m, SD_BUS_CREDS_PID, &creds);
    if (r < 0) {
        return r;
    }

    pid_t pid = 0;
    (void)sd_bus_creds_get_pid(creds, &pid);
    sd_bus_creds_unref(creds);

    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) {
        return -errno;
    }

    int server_fd = sv[0];
    int client_fd = sv[1];

    sd_bus *client_bus = nullptr;
    r = sd_bus_new(&client_bus);
    if (r < 0) {
        close(server_fd);
        close(client_fd);
        return r;
    }

    r = sd_bus_set_fd(client_bus, server_fd, server_fd);
    if (r < 0) {
        sd_bus_unref(client_bus);
        close(server_fd);
        close(client_fd);
        return r;
    }

    r = sd_bus_set_server(client_bus, 1, self->server_id);
    if (r < 0) {
        sd_bus_unref(client_bus);
        close(client_fd);
        return r;
    }

    r = sd_bus_start(client_bus);
    if (r < 0) {
        sd_bus_unref(client_bus);
        close(client_fd);
        return r;
    }

    {
        self->prune_clients();
        std::lock_guard lock(self->clients_mtx);
        auto client = std::make_shared<Client>(pid, self, self->server, client_bus);
        client->init(client);
        self->clients.push_back(client);
        SPDLOG_DEBUG("Client connected {}", client->pid);
    }

    r = sd_bus_reply_method_return(m, "h", client_fd);
    close(client_fd);
    return r;
}

int IPCServer::on_get_clients(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();

    auto json = self->server->metrics->clients_json_snapshot();
    return sd_bus_reply_method_return(m, "s", json.c_str());
}

int IPCServer::on_get_system(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();

    auto json = self->server->metrics->system_json_snapshot();
    return sd_bus_reply_method_return(m, "s", json.c_str());
}

int IPCServer::on_set_option(sd_bus_message* message, void* userdata, sd_bus_error* error) {
    auto* self = static_cast<IPCServer*>(userdata);
    self->record_server_request();
    const char* key = nullptr;
    const char* value = nullptr;
    int result = sd_bus_message_read(message, "ss", &key, &value);
    if (result <= 0)
        return result < 0 ? result : -EINVAL;

    if (auto reason = self->server->config->set_option(key, value)) {
        SPDLOG_ERROR("{}", *reason);
        return sd_bus_error_setf(error, SD_BUS_ERROR_INVALID_ARGS, "%s", reason->c_str());
    }
    if (std::string_view(key) == "no_display")
        self->server->update_visibility();
    for (const auto& client : snapshot(self->clients, self->clients_mtx))
        client->send_config();
    return sd_bus_reply_method_return(message, "");
}

int IPCServer::on_hide_hud(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    int hidden = 0;
    int r = sd_bus_message_read(m, "b", &hidden);
    if (r <= 0)
        return r < 0 ? r : -EINVAL;
    self->server->config->hide_hud.store(hidden != 0);
    self->server->update_visibility();
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_toggle_hud(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    const bool now_hidden = self->server->execute_action("toggle_hud") == "true";
    return sd_bus_reply_method_return(m, "b", static_cast<int>(now_hidden));
}

int IPCServer::on_reset_stats(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    self->server->execute_action("reset_stats");
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_reset_sensor_metrics(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    self->server->execute_action("reset_sensor_metrics");
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_reset_fps_metrics(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    self->server->execute_action("reset_fps_metrics");
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_pause_stats(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    int paused = 1;
    int r = sd_bus_message_read(m, "b", &paused);
    if (r <= 0)
        return r < 0 ? r : -EINVAL;
    const std::string val = paused ? "true" : "false";
    self->server->config->set_option("sensor_stats_paused", val);
    self->server->config->set_option("benchmark_paused", val);
    self->server->metrics->sync_pause_state();
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_resume_stats(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    self->server->config->set_option("sensor_stats_paused", "false");
    self->server->config->set_option("benchmark_paused", "false");
    self->server->metrics->sync_pause_state();
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_toggle_pause_stats(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    const bool paused = self->server->execute_action("pause_stats") == "true";
    return sd_bus_reply_method_return(m, "b", static_cast<int>(paused));
}

int IPCServer::on_pause_sensor_stats(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    int paused = 1;
    int r = sd_bus_message_read(m, "b", &paused);
    if (r <= 0)
        return r < 0 ? r : -EINVAL;
    self->server->config->set_option("sensor_stats_paused", paused ? "true" : "false");
    self->server->metrics->sync_pause_state();
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_pause_benchmark(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    int paused = 1;
    int r = sd_bus_message_read(m, "b", &paused);
    if (r <= 0)
        return r < 0 ? r : -EINVAL;
    self->server->config->set_option("benchmark_paused", paused ? "true" : "false");
    self->server->metrics->sync_pause_state();
    return sd_bus_reply_method_return(m, "");
}

int IPCServer::on_get_stats_state(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    auto json = self->server->metrics->stats_state_json_snapshot();
    return sd_bus_reply_method_return(m, "s", json.c_str());
}

int IPCServer::on_reload_cfg(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    const bool reloaded = self->server->execute_action("reload_cfg") == "true";
    return sd_bus_reply_method_return(m, "b", static_cast<int>(reloaded));
}

int IPCServer::on_toggle_hud_position(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    const std::string pos = self->server->execute_action("toggle_hud_position");
    return sd_bus_reply_method_return(m, "s", pos.c_str());
}

int IPCServer::on_start_logging(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    self->server->config->set_option("log_hardware_csv", "true");
    self->server->config->set_option("log_frame_csv", "true");
    return sd_bus_reply_method_return(m, "b", 1);
}

int IPCServer::on_stop_logging(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    self->server->config->set_option("log_hardware_csv", "false");
    self->server->config->set_option("log_frame_csv", "false");
    return sd_bus_reply_method_return(m, "b", 0);
}

int IPCServer::on_toggle_logging(sd_bus_message *m, void *userdata, sd_bus_error *) {
    auto *self = static_cast<IPCServer *>(userdata);
    self->record_server_request();
    const bool active = self->server->execute_action("toggle_logging") == "true";
    return sd_bus_reply_method_return(m, "b", static_cast<int>(active));
}

void IPCServer::dbus_thread() {
    static const sd_bus_vtable vtable[] = {
        SD_BUS_VTABLE_START(0),
        SD_BUS_METHOD("request_fd", "", "h", IPCServer::on_request_fd, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("preflight", "s", "bt", IPCServer::on_preflight, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("get_clients", "", "s", IPCServer::on_get_clients, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("get_system", "", "s", IPCServer::on_get_system, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("set_option", "ss", "", IPCServer::on_set_option, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("hide_hud", "b", "", IPCServer::on_hide_hud, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("toggle_hud", "", "b", IPCServer::on_toggle_hud, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("reset_stats", "", "", IPCServer::on_reset_stats, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("reset_sensor_metrics", "", "", IPCServer::on_reset_sensor_metrics, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("reset_fps_metrics", "", "", IPCServer::on_reset_fps_metrics, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("pause_stats", "b", "", IPCServer::on_pause_stats, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("resume_stats", "", "", IPCServer::on_resume_stats, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("toggle_pause_stats", "", "b", IPCServer::on_toggle_pause_stats, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("pause_sensor_stats", "b", "", IPCServer::on_pause_sensor_stats, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("pause_benchmark", "b", "", IPCServer::on_pause_benchmark, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("get_stats_state", "", "s", IPCServer::on_get_stats_state, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("reload_cfg", "", "b", IPCServer::on_reload_cfg, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("toggle_hud_position", "", "s", IPCServer::on_toggle_hud_position, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("start_logging", "", "b", IPCServer::on_start_logging, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("stop_logging", "", "b", IPCServer::on_stop_logging, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_METHOD("toggle_logging", "", "b", IPCServer::on_toggle_logging, SD_BUS_VTABLE_UNPRIVILEGED),
        SD_BUS_VTABLE_END
    };

    int r = sd_bus_open_user(&bus);
    if (r >= 0)
        r = sd_bus_add_object_vtable(bus, &slot, kObjPath, kIface, vtable, this);
    if (r >= 0)
        r = sd_bus_request_name(bus, kBusName, 0);
    if (r < 0) {
        SPDLOG_ERROR("server bus setup failed: {} ({})", r, strerror(-r));
        stop.store(true);
        return;
    }

    while (!stop.load()) {
        r = sd_bus_process(bus, nullptr);
        if (r < 0)
            break;

        if (r > 0)
            continue;
        r = sd_bus_wait(bus, 1000000);
        if (r < 0)
            break;
    }
    bus = sd_bus_flush_close_unref(bus);
    stop.store(true);
}
