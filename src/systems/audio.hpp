#pragma once

#include "core/interfaces.hpp"

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace helios {

class AudioSystem final : public IAudioSystem {
public:
    AudioSystem();
    ~AudioSystem() override;

    AudioSystem(const AudioSystem&) = delete;
    AudioSystem& operator=(const AudioSystem&) = delete;

    bool init() override;
    void shutdown() override;
    void update(
        Registry& registry,
        const glm::vec3& listenerPos,
        const glm::vec3& listenerForward,
        const glm::vec3& listenerUp,
        float dt) override;
    void playOneShot(const std::string& clipName, float volume = 1.0f, float pitch = 1.0f) override;
    void playSpatialOneShot(const std::string& clipName, const glm::vec3& position, float volume = 1.0f, float pitch = 1.0f) override;
    void setMasterVolume(float volume) override;
    void setOcclusionCallback(std::function<bool(const glm::vec3& from, const glm::vec3& to)> cb) override {
        occlusionCb_ = std::move(cb);
    }

private:
    void generateProceduralClips();
    const std::vector<float>* findClip(const std::string& name) const;

    struct Impl;
    std::unique_ptr<Impl> impl_;

    bool initialized_ = false;
    bool deviceAvailable_ = false;
    float masterVolume_ = 0.85f;
    std::function<bool(const glm::vec3&, const glm::vec3&)> occlusionCb_{};
    std::unordered_map<std::string, std::vector<float>> clips_;
    std::unordered_map<std::string, std::string> aliases_;
};

} // namespace helios
