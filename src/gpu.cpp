#include <set>
#include "gpu.h"
#include "file_utils.h"
#include "hud_elements.h"

namespace fs = ghc::filesystem;

GPUS::GPUS(const overlay_params* early_params) {
    std::error_code ec;
    std::set<std::string> gpu_entries;
    auto params = early_params ? early_params : get_params().get();

    std::error_code iterator_ec;
    for (fs::directory_iterator it("/sys/class/drm", iterator_ec), end;
         !iterator_ec && it != end; it.increment(iterator_ec)) {
        const auto& entry = *it;
        if (!entry.is_directory(ec))
            continue;

        std::string node_name = entry.path().filename().string();

        // Check if the directory is a render node (e.g., renderD128, renderD129, etc.)
        if (node_name.find("renderD") == 0 && node_name.length() > 7) {
            // Ensure the rest of the string after "renderD" is numeric
            std::string render_number = node_name.substr(7);
            if (std::all_of(render_number.begin(), render_number.end(), ::isdigit)) {
                gpu_entries.insert(node_name);  // Store the render entry
            }
        }
    }
    if (iterator_ec)
        SPDLOG_DEBUG("Failed to iterate {}: {}", fs::path("/sys/class/drm").string(), iterator_ec.message());

    // Now process the sorted GPU entries
    uint8_t idx = 0, total_active = 0;
    const auto add_gpu = [&](const std::string& node_name, uint32_t vendor_id,
                             uint32_t device_id, const std::string& address,
                             const std::string& driver) {
        auto ptr = std::make_shared<GPU>(node_name, vendor_id, device_id, address.c_str(), driver);

        if (params->gpu_list.size() == 1 && params->gpu_list[0] == idx)
            ptr->is_active = true;

        ++idx;
        if (!params->pci_dev.empty() && address == params->pci_dev)
            ptr->is_active = true;

        available_gpus.emplace_back(ptr);

        SPDLOG_DEBUG(
            "GPU Found: node_name: {}, driver: {}, vendor_id: {:x} device_id: {:x} pci_dev: {}",
            node_name, driver, vendor_id, device_id, address
        );

        if (ptr->is_active) {
            SPDLOG_DEBUG(
                "Set {} as active GPU (driver={} id={:x}:{:x} pci_dev={})",
                node_name, driver, vendor_id, device_id, address
            );
            total_active++;
        }
    };

    for (const auto& node_name : gpu_entries) {
        const std::string driver = get_driver(node_name);

        if (driver.empty()) {
            SPDLOG_DEBUG("Failed to query driver name of node \"{}\"", node_name);
            continue;
        }

        {
            const std::string* d =
                std::find(std::begin(supported_drivers), std::end(supported_drivers), driver);

            if (d == std::end(supported_drivers)) {
                SPDLOG_WARN(
                    "node \"{}\" is using driver \"{}\" which is unsupported by MangoHud. Skipping...",
                    node_name, driver
                );
                continue;
            }
        }

        std::string path = "/sys/class/drm/" + node_name;
        std::string device_address = get_pci_device_address(path);  // Store the result

        uint32_t vendor_id = 0;
        uint32_t device_id = 0;

        if (!device_address.empty())
        {
            try {
                vendor_id = std::stoul(read_line("/sys/bus/pci/devices/" + device_address + "/vendor"), nullptr, 16);
            } catch(...) {
                SPDLOG_ERROR("stoul failed on: {}", "/sys/bus/pci/devices/" + device_address + "/vendor");
            }

            try {
                device_id = std::stoul(read_line("/sys/bus/pci/devices/" + device_address + "/device"), nullptr, 16);
            } catch (...) {
                SPDLOG_ERROR("stoul failed on: {}", "/sys/bus/pci/devices/" + device_address + "/device");
            }
        }

        add_gpu(node_name, vendor_id, device_id, device_address, driver);
    }

#ifdef HAVE_NVML
    // An NVIDIA GPU can provide NVML metrics without a DRM render node.
    const auto has_pci_device = [&](const std::string& address) {
        return std::any_of(available_gpus.begin(), available_gpus.end(),
            [&](const auto& gpu) { return gpu->pci_dev == address; });
    };
    const bool has_nvidia = std::any_of(available_gpus.begin(), available_gpus.end(),
        [](const auto& gpu) { return gpu->vendor_id == 0x10de; });
    if (!has_nvidia || (!params->pci_dev.empty() && !has_pci_device(params->pci_dev))) {
        const std::string pci_devices = "/sys/bus/pci/devices";
        std::set<std::string> pci_addresses;
        iterator_ec.clear();
        for (fs::directory_iterator it(pci_devices, iterator_ec), end;
             !iterator_ec && it != end; it.increment(iterator_ec)) {
            const auto address = it->path().filename().string();
            if ((!has_nvidia || address == params->pci_dev) && !has_pci_device(address))
                pci_addresses.insert(address);
        }

        for (const auto& address : pci_addresses) {
            const auto path = pci_devices + "/" + address;
            if (read_line(path + "/vendor") != "0x10de")
                continue;

            const auto pci_class = read_line(path + "/class");
            if (pci_class != "0x030000" && pci_class != "0x030200")
                continue;

            const auto driver = fs::read_symlink(path + "/driver", ec).filename().string();
            if (ec || driver != "nvidia")
                continue;

            uint32_t device_id;
            try {
                device_id = std::stoul(read_line(path + "/device"), nullptr, 16);
            } catch (...) {
                SPDLOG_ERROR("stoul failed on: {}", path + "/device");
                continue;
            }

            add_gpu("", 0x10de, device_id, address, driver);
        }
    }
#endif

    if (total_active < 2)
        return;

    for (auto& gpu : available_gpus) {
        if (!gpu->is_active)
            continue;

        SPDLOG_WARN(
            "You have more than 1 active GPU, check if you use both pci_dev "
            "and gpu_list. If you use fps logging, MangoHud will log only "
            "this GPU: name = {}, driver = {}, vendor = {:x}, pci_dev = {}",
            gpu->drm_node, gpu->driver, gpu->vendor_id, gpu->pci_dev
        );

        break;
    }

}

bool GPU::is_steam_frame() {
    if (driver != "msm_dpu" && driver != "msm_drm")
        return false;

    return drm_node_is_steam_frame(drm_node);
}

std::string GPUS::get_driver(const std::string& node) {
    std::error_code ec;
    std::string path = "/sys/class/drm/" + node + "/device/driver";

    if (!fs::exists(path, ec)) {
        SPDLOG_ERROR("{} doesn't exist", path);
        return "";
    }

    if (!fs::is_symlink(path, ec)) {
        SPDLOG_ERROR("{} is not a symlink (it should be)", path);
        return "";
    }

    std::string driver = fs::read_symlink(path, ec).string();
    if (ec)
        return "";
    driver = driver.substr(driver.rfind("/") + 1);

    return driver;
}

std::string GPUS::get_pci_device_address(const std::string& drm_card_path) {
    std::error_code ec;
    // /sys/class/drm/renderD128/device/subsystem -> /sys/bus/pci
    auto subsystem = fs::canonical(drm_card_path + "/device/subsystem", ec).string();
    if (ec)
        return "";
    auto idx = subsystem.rfind("/") + 1; // /sys/bus/pci
                                         //         ^
                                         //         |- find this guy
    if (subsystem.substr(idx) != "pci")
        return "";

    // /sys/class/drm/renderD128/device -> /sys/devices/pci0000:00/0000:00:01.0/0000:01:00.0/0000:02:01.0/0000:03:00.0
    auto pci_addr = fs::read_symlink(drm_card_path + "/device", ec).string();
    if (ec)
        return "";
    idx = pci_addr.rfind("/") + 1; // /sys/.../0000:03:00.0
                                   //         ^
                                   //         |- find this guy

    return pci_addr.substr(idx); // 0000:03:00.0
}

int GPU::index_in_selected_gpus() {
    auto selected_gpus = gpus->selected_gpus();
    auto it = std::find_if(selected_gpus.begin(), selected_gpus.end(),
                        [this](const std::shared_ptr<GPU>& gpu) {
                            return gpu.get() == this;
                        });
    if (it != selected_gpus.end()) {
        return std::distance(selected_gpus.begin(), it);
    }
    return -1;
}

std::string GPU::gpu_text() {
    std::string gpu_text;
    size_t index = this->index_in_selected_gpus();

    if (gpus->selected_gpus().size() == 1) {
        // When there's exactly one selected GPU, return "GPU" without index
        gpu_text = "GPU";
        if (gpus->params()->gpu_text.size() > 0) {
            gpu_text = gpus->params()->gpu_text[0];
        }
    } else if (gpus->selected_gpus().size() > 1) {
        // When there are multiple selected GPUs, use GPU+index or matching gpu_text
        gpu_text = "GPU" + std::to_string(index);
        if (gpus->params()->gpu_text.size() > index) {
            gpu_text = gpus->params()->gpu_text[index];
        }
    } else {
        // Default case for no selected GPUs
        gpu_text = "GPU";
    }

    return gpu_text;
}

std::string GPU::vram_text() {
    std::string vram_text;
    size_t index = this->index_in_selected_gpus();
    if (gpus->selected_gpus().size() > 1)
        vram_text = "VRAM" + std::to_string(index);
    else
        vram_text = "VRAM";
    return vram_text;
}

std::shared_ptr<const overlay_params> GPUS::params() {
    return get_params();
}
