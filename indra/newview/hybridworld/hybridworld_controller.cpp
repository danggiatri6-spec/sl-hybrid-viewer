#include "hybridworld_controller.h"
#include "../llselectmgr.h"
#include <chrono>
#include <cmath>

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
                                             const EntryContext& entry,
                                             std::string& out_error)
{
    HybridWorldSpaceTransform candidate_space(entry.sl_anchor, entry.world_to_sl_scale);
    if (!candidate_space.isValid())
    {
        out_error = "Invalid SL anchor transform or world scale";
        return false;
    }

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
    HybridTransform resolved_spawn = entry.realm_spawn;
    float ground_z = resolved_spawn.position.z;
    auto* package_scene = dynamic_cast<HybridWorldScene*>(mSceneProvider.get());
    if (package_scene && package_scene->hasPackageGroundZ())
    {
        resolved_spawn.position = package_scene->getPackageSpawn();
        const float yaw = package_scene->getPackageSpawnYaw();
        resolved_spawn.rotation = {0.0f, 0.0f, std::sin(yaw * 0.5f), std::cos(yaw * 0.5f)};
        ground_z = package_scene->getPackageGroundZ();
    }
    HybridTransform spawn_in_sl;
    if (!candidate_space.realmToSL(resolved_spawn, spawn_in_sl))
    {
        mSceneProvider->unloadScene();
        mState.fail("Invalid InRealm spawn transform from scene package");
        out_error = "Invalid InRealm spawn transform from scene package";
        return false;
    }

    mSpaceTransform = candidate_space;
    mHasSpaceTransform = true;
    const HWQuat& q = resolved_spawn.rotation;
    const float spawn_yaw = std::atan2(2.0f * (q.w * q.z + q.x * q.y),
                                       1.0f - 2.0f * (q.y * q.y + q.z * q.z));
    const HWVec3& spawn_pos = resolved_spawn.position;
    mLocomotionProvider->reset(spawn_pos, spawn_yaw);
    if (auto* cc = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
    {
        cc->setGroundZ(ground_z);
        cc->setColliders(package_scene ? package_scene->getPackageColliders() : std::vector<AABBCollider>{});
        if (package_scene && package_scene->hasPackageHeightField())
            cc->setHeightField(package_scene->getPackageHeightField());
        else
            cc->clearHeightField();
    }
    const HybridTransform local_spawn_pose = mLocomotionProvider->getTransform();
    mState.setWorldPose(self_avatar_id, local_spawn_pose, true);
    HybridTransform presentation_spawn_pose;
    if (!mSpaceTransform.realmToSL(local_spawn_pose, presentation_spawn_pose))
    {
        mSceneProvider->unloadScene();
        mSpaceTransform = HybridWorldSpaceTransform();
        mHasSpaceTransform = false;
        mState.fail("Failed to map InRealm spawn into SL presentation coordinates");
        out_error = "Failed to map InRealm spawn into SL presentation coordinates";
        return false;
    }
    mState.setPresentationPose(self_avatar_id, presentation_spawn_pose);
    mCameraRig.reset(spawn_yaw);
    mCameraPose = mCameraRig.buildPose(local_spawn_pose);
    mHasCameraPose = true;
    mInputRouter.setHybridModeActive(true);

    if (!mState.completeEnter())
    {
        mSceneProvider->unloadScene();
        mInputRouter.setHybridModeActive(false);
        mSpaceTransform = HybridWorldSpaceTransform();
        mHasSpaceTransform = false;
        mState.fail("Failed to transition to Active state");
        out_error = "State transition failure";
        return false;
    }

    // The native SL selection is not a HybridWorld selection. Clear it locally on entry.
    LLSelectMgr::getInstance()->clearSelections();

    return true;
}

bool HybridWorldController::enterHybridWorld(const std::string& scene_path,
                                             const std::string& self_avatar_id,
                                             const HWVec3& spawn_pos,
                                             std::string& out_error)
{
    // Compatibility path: retain the historical spawn behavior, but do not
    // advertise a valid SL<->InRealm transform because this caller supplied
    // neither a distinct SL anchor nor an explicit realm-local spawn contract.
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
    mSpaceTransform = HybridWorldSpaceTransform();
    mHasSpaceTransform = false;
    mLocomotionProvider->reset(spawn_pos, 0.0f);
    if (auto* cc = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
    {
        cc->setGroundZ(spawn_pos.z);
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
    mSpaceTransform = HybridWorldSpaceTransform();
    mHasSpaceTransform = false;
    mCameraRig.reset();
    mCameraPose = HybridWorldCameraPose{};
    mHasCameraPose = false;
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
    mSpaceTransform = HybridWorldSpaceTransform();
    mHasSpaceTransform = false;
    mCameraRig.reset();
    mCameraPose = HybridWorldCameraPose{};
    mHasCameraPose = false;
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
            HybridTransform presentation_pose;
            if (mHasSpaceTransform && mSpaceTransform.realmToSL(pose, presentation_pose))
                mState.setPresentationPose(pkt.avatar_instance_id, presentation_pose);
        }
    }
}

void HybridWorldController::orbitCamera(float yaw_delta, float pitch_delta)
{
    if (!isActive()) return;
    mCameraRig.orbit(yaw_delta, pitch_delta);
}

void HybridWorldController::zoomCamera(float distance_delta)
{
    if (!isActive()) return;
    mCameraRig.zoom(distance_delta);
}

void HybridWorldController::setCameraMode(HybridWorldCameraMode mode)
{
    if (!isActive()) return;
    mCameraRig.setMode(mode);
}

void HybridWorldController::stepFrame(float dt_sec, const std::string& self_avatar_id)
{
    if (!isActive())
    {
        return;
    }

    const HybridTransform pre_step_pose = mLocomotionProvider->getTransform();
    if (auto* character = dynamic_cast<HybridWorldCharacterController*>(mLocomotionProvider.get()))
        character->setMovementHeading(mCameraRig.getViewYaw(pre_step_pose));
    mLocomotionProvider->step(dt_sec, mInputRouter.getMovementInput());
    HybridTransform pose = mLocomotionProvider->getTransform();
    // Start each sweep at the desired boom length; otherwise a previous
    // obstruction would permanently clamp the camera after the wall clears.
    mCameraRig.setCollisionDistance(mCameraRig.getDesiredDistance());
    mCameraPose = mCameraRig.buildPose(pose);
    if (mCameraRig.getMode() == HybridWorldCameraMode::ThirdPerson)
    {
        // Sweep from the avatar focus toward the desired camera position.
        // Use scene-local units and leave a small skin to avoid clipping into
        // the intersected surface. Recompute every frame so the camera can
        // smoothly recover when the obstruction disappears.
        const HWVec3 boom = mCameraPose.position - mCameraPose.focus;
        const float desired_distance = boom.length();
        HybridWorldScene* scene = getHybridWorldScene();
        if (scene && desired_distance > 0.001f)
        {
            HybridWorldRay ray;
            ray.origin = mCameraPose.focus;
            ray.direction = boom * (1.0f / desired_distance);
            HybridWorldRayHit hit;
            const float safe_distance = scene->raycast(ray, hit, desired_distance)
                ? std::max(0.0f, hit.distance - 0.20f)
                : desired_distance;
            mCameraRig.setCollisionDistance(safe_distance);
        }
        else
        {
            mCameraRig.setCollisionDistance(desired_distance);
        }
        mCameraPose = mCameraRig.buildPose(pose);
    }
    mHasCameraPose = true;
    mState.setWorldPose(self_avatar_id, pose, true);
    HybridTransform presentation_pose = pose;
    if (mHasSpaceTransform && mSpaceTransform.realmToSL(pose, presentation_pose))
        mState.setPresentationPose(self_avatar_id, presentation_pose);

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
