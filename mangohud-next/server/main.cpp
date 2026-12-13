#include "server.h"
#include "config.h"
#include "stdio.h"
#include "egl_ctx.h"
#include "vulkan_ctx.h"
#include "../render/renderer.h"
#include <cstdlib>
#include <cstring>
#include <utility>
#include <cerrno>
#include <linux/capability.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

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
  // Open RAPL counters before dropping capabilities; existing descriptors stay readable.
  CPU cpu;
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) {
    fprintf(stderr, "Failed to prevent privilege escalation: %s\n", strerror(errno));
    return 1;
  }
  struct __user_cap_header_struct header = {};
  header.version = _LINUX_CAPABILITY_VERSION_3;
  struct __user_cap_data_struct caps[_LINUX_CAPABILITY_U32S_3] = {};
  if (syscall(SYS_capset, &header, caps) < 0) {
    fprintf(stderr, "Failed to drop capabilities: %s\n", strerror(errno));
    return 1;
  }
  MangoHudServer server(cpu, stop_on_idle);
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
