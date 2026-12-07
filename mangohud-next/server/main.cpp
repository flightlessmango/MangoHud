#include "server.h"
#include "config.h"
#include "stdio.h"
#include "egl_ctx.h"
#include "vulkan_ctx.h"
#include "../render/renderer.h"
#include <cstdlib>
#include <cstring>
#include <utility>

int main(int argc, char** argv) {
  bool stop_on_idle = false;
  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--stop-on-idle") == 0) {
      stop_on_idle = true;
    } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
      printf("Usage: %s [--stop-on-idle]\n"
             "  --stop-on-idle  Exit after five seconds without clients or server requests\n", argv[0]);
      return 0;
    } else {
      fprintf(stderr, "Unknown argument: %s\n", argv[i]);
      return 1;
    }
  }

  // Prevent the MangoHud client from injecting into the server.
  setenv("DISABLE_MANGOHUD_NEXT", "1", 1);
  unsetenv("MANGOHUD_NEXT");
  unsetenv("LD_PRELOAD");
  MangoHudServer server(stop_on_idle);
  return 0;
}

void MangoHudServer::loop(bool stop_on_idle) {
    while (!ipc->should_stop(stop_on_idle)) {
        if (config->maybe_reload_config()) {
            update_visibility();
            std::vector<std::shared_ptr<Client>> clients;
            {
                std::lock_guard lock(ipc->clients_mtx);
                clients = ipc->clients;
            }
            for (auto& client : clients)
                client->send_config();
        }

        sleep(1);
    }
}

void MangoHudServer::update_visibility() {
    std::vector<std::shared_ptr<Client>> clients;
    {
        std::lock_guard lock(ipc->clients_mtx);
        clients = ipc->clients;
    }
    for (auto& client : clients) {
        std::lock_guard lock(client->m);
        if (client->renderer)
            client->renderer->set_hidden(config->hide_hud.load());
    }
}

void MangoHudServer::broadcast_config() {
    std::vector<std::shared_ptr<Client>> clients;
    {
        std::lock_guard lock(ipc->clients_mtx);
        clients = ipc->clients;
    }
    for (auto& client : clients)
        client->send_config();
}

std::string MangoHudServer::execute_action(std::string_view action) {
    if (action == "toggle_hud") {
        auto& hidden = config->hide_hud;
        bool previous = hidden.load();
        while (!hidden.compare_exchange_weak(previous, !previous)) {}
        update_visibility();
        return !previous ? "true" : "false";
    }
    if (action == "toggle_hud_position") {
        const std::string next_pos = config->cycle_hud_position();
        broadcast_config();
        return next_pos;
    }
    if (action == "toggle_logging") {
        const bool next = !(config->get<bool>("log_hardware_csv") ||
                            config->get<bool>("log_frame_csv"));
        const std::string val = next ? "true" : "false";
        config->set_option("log_hardware_csv", val);
        config->set_option("log_frame_csv", val);
        return val;
    }
    if (action == "reset_stats") {
        config->bump_reset_token("statistics_reset_token");
        return "ok";
    }
    if (action == "reset_sensor_metrics") {
        config->bump_reset_token("sensor_stats_reset_token");
        return "ok";
    }
    if (action == "reset_fps_metrics") {
        config->bump_reset_token("benchmark_reset_token");
        return "ok";
    }
    if (action == "pause_stats") {
        const bool next = !(config->get<bool>("sensor_stats_paused") ||
                            config->get<bool>("benchmark_paused"));
        const std::string val = next ? "true" : "false";
        config->set_option("sensor_stats_paused", val);
        config->set_option("benchmark_paused", val);
        if (metrics)
            metrics->sync_pause_state();
        return val;
    }
    if (action == "reload_cfg") {
        const bool reloaded = config->force_reload_config();
        update_visibility();
        broadcast_config();
        return reloaded ? "true" : "false";
    }
    SPDLOG_WARN("Unknown server action '{}'", action);
    return "unknown";
}

std::shared_ptr<VkCtx> MangoHudServer::vk(int64_t renderer) {
    std::lock_guard lock(vk_ctx_m);

    if (auto ctx = vk_ctx[renderer].lock())
        return ctx;

    auto ctx = std::make_shared<VkCtx>(renderer);
    vk_ctx[renderer] = ctx;
    return ctx;
}

std::shared_ptr<EglCtx> MangoHudServer::egl(int64_t renderer) {
    return std::make_shared<EglCtx>(renderer);
}

std::vector<std::shared_ptr<GPU>> MangoHudServer::available_gpus() const {
    return metrics->available_gpus();
}

std::shared_ptr<Wayland> MangoHudServer::wayland(std::string_view display) {
    if (display.empty())
        return nullptr;

    std::lock_guard lock(waylands_m);
    const std::string display_name(display);
    if (auto it = waylands.find(display_name); it != waylands.end()) {
        if (it->second->connected())
            return it->second;
        waylands.erase(it);
    }

    auto next = std::make_shared<Wayland>(ipc.get(), display_name);
    if (!next->connected())
        return nullptr;

    waylands[display_name] = next;
    return next;
}

std::vector<std::shared_ptr<Client>> MangoHudServer::clients_for_wayland(std::string_view display) {
    std::vector<std::shared_ptr<Client>> out;
    if (display.empty())
        return out;

    const std::string display_name(display);
    std::vector<std::shared_ptr<Client>> clients;
    {
        std::lock_guard lock(ipc->clients_mtx);
        clients = ipc->clients;
    }

    for (auto& client : clients) {
        std::lock_guard lock(client->m);
        if (client->wayland_display == display_name)
            out.push_back(client);
    }

    return out;
}
