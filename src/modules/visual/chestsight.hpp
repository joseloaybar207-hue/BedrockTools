#pragma once
#include "../Module.hpp"
#include <atomic>

class ChestSightModule : public Module {
public:
    ChestSightModule();
    void onEnable() override;
    void onDisable() override;
    void onFrame() override;
    void loadConfig(const nlohmann::json& j) override;
    void saveConfig(nlohmann::json& j) override;
};

// Shared hooks: Motion Blur already installs these even when its effect is disabled.
void ChestSightCaptureCamera(void* camera, void* player);
void ChestSightCaptureWorld(void* renderer, float fov);

void ChestSightTrackWorld(void* nativeClient);
void ChestSightContainerAttempt(const void* position);
void ChestSightContainerOpened();
