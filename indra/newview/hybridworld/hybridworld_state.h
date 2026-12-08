#pragma once

#include "hybridworld_types.h"
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace hybridworld
{

class HybridWorldState
{
public:
    HybridModeState getMode() const;
    bool isActive() const { return getMode() == HybridModeState::Active; }
    const std::string& getLastError() const { return mLastError; }

    bool beginEnter();
    bool completeEnter();
    bool beginExit();
    bool completeExit();
    void fail(const std::string& reason);
    void resetToDisabled();

    // Dual-coordinate registry (SL authoritative vs Hybrid presentation)
    void updateSLAuthoritativePose(const std::string& avatar_id, const HybridTransform& sl_pose, bool presence_valid);
    void setWorldPose(const std::string& avatar_id, const HybridTransform& world_pose, bool use_world);
    void setPresentationPose(const std::string& avatar_id, const HybridTransform& presentation_pose);
    void updateRemoteSyncPose(const std::string& avatar_id,
                              const HybridTransform& world_pose,
                              uint64_t sequence,
                              uint64_t timestamp_ms,
                              MotionState motion_state = MotionState::Idle,
                              bool grounded = true);
    void interpolateRemotePoses(uint64_t now_ms, uint64_t interpolation_delay_ms = 100);
    void markSLPresenceInvalid(const std::string& avatar_id);
    bool getAvatarState(const std::string& avatar_id, AvatarWorldState& out_state) const;
    std::vector<AvatarWorldState> getAllAvatarStates() const;
    void removeAvatar(const std::string& avatar_id);
    void clearAvatars();

private:
    mutable std::mutex mMutex;
    HybridModeState mMode = HybridModeState::Disabled;
    std::string mLastError;
    std::unordered_map<std::string, AvatarWorldState> mAvatars;
};

} // namespace hybridworld
