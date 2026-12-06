#include "hybridworld_controller.h"

namespace hybridworld
{

HybridWorldController& HybridWorldController::instance()
{
    static HybridWorldController sInstance;
    return sInstance;
}

bool HybridWorldController::enterHybridWorld(const std::string& scene_path,
                                             const std::string& self_avatar_id,
                                             const HWVec3& spawn_pos,
                                             std::string& out_error)
{
    if (!mState.beginEnter())
    {
        out_error = "Cannot enter Hybrid World from current state";
        return false;
    }

    if (!mScene.loadScene(scene_path, mSettings.convert_gltf_y_up_to_z_up, out_error))
    {
        mState.fail(out_error);
        mInputRouter.setHybridModeActive(false);
        return false;
    }

    mSettings.scene_path = scene_path;
    mCharacter.reset(spawn_pos, 0.0f);
    mState.setWorldPose(self_avatar_id, mCharacter.getTransform(), true);
    mInputRouter.setHybridModeActive(true);

    if (!mState.completeEnter())
    {
        mScene.unloadScene();
        mInputRouter.setHybridModeActive(false);
        mState.fail("Failed to transition to Active state");
        out_error = "State transition failure";
        return false;
    }

    return true;
}

void HybridWorldController::exitHybridWorld()
{
    if (!mState.beginExit())
    {
        return;
    }

    mInputRouter.setHybridModeActive(false);
    mSyncClient.disconnect();
    mScene.unloadScene();
    mState.clearAvatars();
    mState.completeExit();
}

void HybridWorldController::onTeleportOrRegionChange()
{
    if (mState.getMode() != HybridModeState::Disabled)
    {
        exitHybridWorld();
    }
}

void HybridWorldController::onSLDisconnect()
{
    mInputRouter.setHybridModeActive(false);
    mSyncClient.disconnect();
    mScene.unloadScene();
    mState.resetToDisabled();
}

bool HybridWorldController::startSync(const std::string& host, uint16_t port)
{
    mOutgoingSeq = 0;
    return mSyncClient.connectAsync(host, port);
}

void HybridWorldController::stopSync()
{
    mSyncClient.disconnect();
}

void HybridWorldController::pollRemoteSyncStates(const std::string& self_avatar_id)
{
    auto packets = mSyncClient.pollIncoming();
    for (const auto& pkt : packets)
    {
        if (pkt.avatar_instance_id == self_avatar_id || pkt.avatar_instance_id.empty())
        {
            continue;
        }
        if (pkt.type == "peer_remove")
        {
            mState.removeAvatar(pkt.avatar_instance_id);
            continue;
        }
        AvatarWorldState existing;
        uint64_t last_seq = mState.getAvatarState(pkt.avatar_instance_id, existing) ? existing.last_sync_sequence : 0;
        std::string err;
        if (HybridWorldSyncProtocol::validatePacket(pkt, last_seq, err))
        {
            HybridTransform pose{pkt.position, pkt.rotation};
            mState.setWorldPose(pkt.avatar_instance_id, pose, true);
        }
    }
}

void HybridWorldController::stepFrame(float dt_sec, const std::string& self_avatar_id)
{
    if (!isActive())
    {
        return;
    }

    mCharacter.step(dt_sec, mInputRouter.getMovementInput());
    mState.setWorldPose(self_avatar_id, mCharacter.getTransform(), true);
}

bool HybridWorldController::shouldRenderViewerObject(const ObjectOwnershipDescriptor& desc) const
{
    return HybridWorldRenderAdapter::shouldRenderObject(isActive(), mSettings, desc);
}

} // namespace hybridworld
