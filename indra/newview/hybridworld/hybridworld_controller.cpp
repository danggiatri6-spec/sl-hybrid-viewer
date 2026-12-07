#include "hybridworld_controller.h"
#include "llselectmgr.h"
#include <chrono>

namespace hybridworld
{

HybridWorldController::HybridWorldController()
    : mSceneProvider(std::make_unique<HybridWorldScene>())
    , mLocomotionProvider(std::make_unique<HybridWorldCharacterController>())
    , mSyncProvider(std::make_unique<HybridWorldSyncClient>())
{
}

HybridWorldController& HybridWorldController::instance()
{
    static HybridWorldController sInstance;
    return sInstance;
}

void HybridWorldController::setSceneProvider(std::unique_ptr<IWorldSceneProvider> provider)
{
    if (mState.getMode() != HybridModeState::Disabled)
    {
        exitHybridWorld();
    }
    if (mSceneProvider)
    {
        mSceneProvider->unloadScene();
    }
    mSceneProvider = provider ? std::move(provider) : std::make_unique<HybridWorldScene>();
}

void HybridWorldController::setLocomotionProvider(std::unique_ptr<ILocomotionProvider> provider)
{
    if (mState.getMode() != HybridModeState::Disabled)
    {
        exitHybridWorld();
    }
    mLocomotionProvider = provider ? std::move(provider) : std::make_unique<HybridWorldCharacterController>();
}

void HybridWorldController::setSyncProvider(std::unique_ptr<ISyncProvider> provider)
{
    if (mSyncProvider)
    {
        mSyncProvider->disconnect();
    }
    mSyncProvider = provider ? std::move(provider) : std::make_unique<HybridWorldSyncClient>();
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

    if (!mSceneProvider->loadScene(scene_path, mSettings.convert_gltf_y_up_to_z_up, out_error))
    {
        mState.fail(out_error);
        mInputRouter.setHybridModeActive(false);
        return false;
    }

    mSettings.scene_path = scene_path;
    HWVec3 resolved_spawn = spawn_pos;
    auto* package_scene = dynamic_cast<HybridWorldScene*>(mSceneProvider.get());
    if (package_scene && package_scene->hasPackageGroundZ())
        resolved_spawn = package_scene->getPackageSpawn();

    const float resolved_spawn_yaw = package_scene && package_scene->hasPackageGroundZ()
        ? package_scene->getPackageSpawnYaw()
        : 0.0f;
    mLocomotionProvider->reset(resolved_spawn, resolved_spawn_yaw);
    // Package collision and spawn data are scene-local; they never write to the SL agent transform.
    if (auto* cc = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
    {
        cc->setGroundZ(package_scene && package_scene->hasPackageGroundZ()
                           ? package_scene->getPackageGroundZ()
                           : resolved_spawn.z);
        cc->setColliders(package_scene ? package_scene->getPackageColliders()
                                       : std::vector<AABBCollider>{});
        if (package_scene && package_scene->hasPackageHeightField())
            cc->setHeightField(package_scene->getPackageHeightField());
        else
            cc->clearHeightField();
    }
    mState.setWorldPose(self_avatar_id, mLocomotionProvider->getTransform(), true);
    mInputRouter.setHybridModeActive(true);

    if (!mState.completeEnter())
    {
        mSceneProvider->unloadScene();
        mInputRouter.setHybridModeActive(false);
        mState.fail("Failed to transition to Active state");
        out_error = "State transition failure";
        return false;
    }

    // The native SL selection is not a HybridWorld selection. Clear it locally on entry.
    LLSelectMgr::getInstance()->clearSelections();

    return true;
}

void HybridWorldController::exitHybridWorld()
{
    if (!mState.beginExit())
    {
        return;
    }

    mInputRouter.setHybridModeActive(false);
    mSyncProvider->disconnect();
    mOutgoingSeq = 0;
    mSceneProvider->unloadScene();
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
    mSyncProvider->disconnect();
    mOutgoingSeq = 0;
    mSceneProvider->unloadScene();
    mState.resetToDisabled();
}

bool HybridWorldController::startSync(const std::string& host, uint16_t port)
{
    mOutgoingSeq = 0;
    return mSyncProvider->connectAsync(host, port);
}

void HybridWorldController::stopSync()
{
    mSyncProvider->disconnect();
}

void HybridWorldController::pollRemoteSyncStates(const std::string& self_avatar_id)
{
    auto packets = mSyncProvider->pollIncoming();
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
            mState.updateRemoteSyncPose(pkt.avatar_instance_id, pose, pkt.sequence, pkt.timestamp_ms);
        }
    }
}

void HybridWorldController::stepFrame(float dt_sec, const std::string& self_avatar_id)
{
    if (!isActive())
    {
        return;
    }

    mLocomotionProvider->step(dt_sec, mInputRouter.getMovementInput());
    HybridTransform pose = mLocomotionProvider->getTransform();
    mState.setWorldPose(self_avatar_id, pose, true);

    if (mSyncProvider->isConnected())
    {
        pollRemoteSyncStates(self_avatar_id);

        SyncStatePacket pkt;
        pkt.protocol_version = 1;
        pkt.type = (mOutgoingSeq == 0) ? "join" : "state_update";
        pkt.world_id = mSettings.world_id;
        pkt.session_id = "sl_hybrid_sess";
        pkt.otherlife_user_id = self_avatar_id;
        pkt.avatar_instance_id = self_avatar_id;
        pkt.sequence = ++mOutgoingSeq;
        pkt.timestamp_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        pkt.position = pose.position;
        pkt.rotation = pose.rotation;
        pkt.motion_state = mLocomotionProvider->getMotionState();
        pkt.grounded = mLocomotionProvider->isGrounded();
        mSyncProvider->sendState(pkt);
    }
}

bool HybridWorldController::shouldRenderViewerObject(const ObjectOwnershipDescriptor& desc) const
{
    return HybridWorldRenderAdapter::shouldRenderObject(isActive(), mSettings, desc);
}

} // namespace hybridworld
