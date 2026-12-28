#pragma once

#include <mutex>
#include <vector>
#include <memory>
#include <string>
#include "gpu.hpp"

class GPUS {
private:
    mutable std::mutex available_gpus_m;
    std::vector<std::shared_ptr<GPU>> available_gpus;

    std::string get_pci_device_address(const std::string& drm_card_path);
    std::string get_driver(const std::string& drm_card_path);

    const std::array<std::string, 7> supported_drivers = {
        "amdgpu", "nvidia", "i915", "xe", "panfrost", "msm_dpu", "msm_drm"
    };

public:
    GPUS();
    ~GPUS() {
        for (const auto& gpu : available_gpus)
            gpu->stop_polling();
    }

    std::vector<std::shared_ptr<GPU>> available() const;
};
