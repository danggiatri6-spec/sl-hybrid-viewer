/**
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, SL Hybrid Viewer contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * $/LicenseInfo$
 */

#pragma once

#include "hybridworld_character_controller.h"
#include "hybridworld_camera_rig.h"
#include "hybridworld_input_router.h"
#include "hybridworld_interfaces.h"
#include "hybridworld_presentation_adapter.h"
#include "hybridworld_render_adapter.h"
#include "hybridworld_runtime_api.h"
#include "hybridworld_scene_package_downloader.h"
#include "hybridworld_runtime_session.h"
#include "hybridworld_runtime_websocket.h"
#include "hybridworld_scene.h"
#include "hybridworld_settings.h"
#include "hybridworld_state.h"
#include "hybridworld_space_transform.h"
#include "hybridworld_sync_client.h"
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace hybridworld
{

class HybridWorldController
{
public:
    static HybridWorldController& instance();

    // Pluggable backend replacement (decouples Viewer from specific scene, physics, or sync systems)
    void setSceneProvider(std::unique_ptr<IWorldSceneProvider> provider);
    void setLocomotionProvider(std::unique_ptr<ILocomotionProvider> provider);
    void setSyncProvider(std::unique_ptr<ISyncProvider> provider);

    // Explicit entry contract: the SL anchor is an immutable SL-space snapshot;
    // realm_spawn is expressed in scene-local InRealm units.
    struct EntryContext
    {
        // False for standalone InRealm sessions. When true, this snapshot is
        // used only for optional SL presentation bridging, never locomotion.
        bool has_sl_anchor = true;
        HybridTransform sl_anchor;
        HybridTransform realm_spawn;
        float world_to_sl_scale = 1.0f;
    };

    bool enterHybridWorld(const std::string& scene_path,
                          const std::string& self_avatar_id,
                          const EntryContext& entry,
                          std::string& out_error);

    // Legacy adapter retained for existing callers until scene spawn metadata is wired.
    bool enterHybridWorld(const std::string& scene_path,
                          const std::string& self_avatar_id,
                          const HWVec3& spawn_pos,
                          std::string& out_error);
    void exitHybridWorld();
    void onTeleportOrRegionChange();
    void onSLDisconnect();

    void stepFrame(float dt_sec, const std::string& self_avatar_id);

    bool isActive() const { return mState.isActive(); }
    HybridModeState getMode() const { return mState.getMode(); }

    bool hasSpaceTransform() const { return mHasSpaceTransform; }
    const HybridWorldCameraPose& cameraPose() const { return mCameraPose; }
    bool hasCameraPose() const { return mHasCameraPose; }
    void orbitCamera(float yaw_delta, float pitch_delta);
    void zoomCamera(float distance_delta);
    void setCameraMode(HybridWorldCameraMode mode);
    HybridWorldCameraMode cameraMode() const { return mCameraRig.getMode(); }
    const HybridWorldSpaceTransform& spaceTransform() const { return mSpaceTransform; }

    HybridWorldSettings& settings() { return mSettings; }
    const HybridWorldSettings& settings() const { return mSettings; }
    HybridWorldState& state() { return mState; }
    const HybridWorldState& state() const { return mState; }
    IWorldSceneProvider& scene() { return *mSceneProvider; }
    // Returns the concrete editable scene when the default HybridWorld backend is installed.
    HybridWorldScene* getHybridWorldScene() { return dynamic_cast<HybridWorldScene*>(mSceneProvider.get()); }
    HybridWorldInputRouter& inputRouter() { return mInputRouter; }
    ILocomotionProvider& locomotion() { return *mLocomotionProvider; }
    ISyncProvider& syncClient() { return *mSyncProvider; }

    bool configureRuntimeApi(const std::string& https_origin);
    bool isRuntimeApiConfigured() const;
    bool isRuntimeEntityEditingReady() const;
    std::vector<HybridWorldRuntimeApi::Result> pollRuntimeApiResults();

    // Scene Origin is deployment-trusted configuration, never read from package metadata.
    bool configureSceneDelivery(const std::string& trusted_https_origin,
                                const std::filesystem::path& cache_root);
    std::uint64_t requestScenePackageDownload(bool pre_entry = false);
    bool isPreEntryScenePackageReady() const { return mPreEntryScenePackageReady; }

    std::uint64_t requestDeviceAuthorization();
    std::uint64_t pollDeviceAuthorization(const std::string& device_code);
    std::uint64_t pollDeviceAuthorizationIfDue();
    std::uint64_t refreshRuntimeAccessToken();
    std::uint64_t requestWorldEnter();
    std::uint64_t requestRuntimeCheckpoint(const HWVec3& position,
                                           const HWQuat& rotation,
                                           const HWVec3& velocity,
                                           bool grounded);
    std::uint64_t requestWorldResume();
    std::uint64_t requestWorldLeave();
    std::uint64_t requestRuntimeEntityList();
    std::uint64_t requestCreateEntity(const HybridWorldObject& object);
    std::uint64_t requestUpdateEntityTransform(const std::string& entity_id,
                                               std::uint64_t base_revision,
                                               const HybridWorldObjectTransform& transform);
    std::uint64_t requestUpdateEntityMaterial(const HybridWorldObject& object,
                                              std::uint64_t base_revision,
                                              const HybridWorldMaterial& material);
    std::uint64_t requestDeleteEntity(const std::string& entity_id,
                                      std::uint64_t base_revision);

    HybridWorldAuthTokens& runtimeAuthTokens() { return mRuntimeAuthTokens; }
    const HybridWorldAuthTokens& runtimeAuthTokens() const { return mRuntimeAuthTokens; }
    const HybridWorldDeviceAuthorization& deviceAuthorization() const { return mDeviceAuthorization; }
    void clearDeviceAuthorization() { mDeviceAuthorization.clear(); }
    HybridWorldRuntimeSession& runtimeSession() { return mRuntimeSession; }
    const HybridWorldRuntimeSession& runtimeSession() const { return mRuntimeSession; }

    bool startSync(const std::string& host, uint16_t port);
    void stopSync();
    void pollRemoteSyncStates(const std::string& self_avatar_id);

    bool shouldRenderViewerObject(const ObjectOwnershipDescriptor& desc) const;

private:
    enum class RuntimeRequestKind
    {
        DeviceCode,
        DeviceToken,
        RefreshToken,
        EnterWorld,
        Checkpoint,
        ResumeWorld,
        LeaveWorld,
        ListEntities,
        CreateEntity,
        UpdateEntity,
        DeleteEntity,
        SceneDownloadGrant
    };

    std::uint64_t trackRuntimeRequest(std::uint64_t request_id, RuntimeRequestKind kind);
    std::uint64_t trackRuntimeEntityRequest(std::uint64_t request_id, RuntimeRequestKind kind);
    void applyRuntimeApiResult(const HybridWorldRuntimeApi::Result& result, RuntimeRequestKind kind);
    bool connectRuntimeRealtime();
    void disconnectRuntimeRealtime();
    void pollRuntimeRealtime(const std::string& self_avatar_id);
    void applyRuntimeEntityEvent(const std::string& message);
    void pollScenePackageDownload();

    HybridWorldController();

    HybridWorldSettings mSettings;
    HybridWorldState mState;
    HybridWorldInputRouter mInputRouter;
    std::unique_ptr<IWorldSceneProvider> mSceneProvider;
    std::unique_ptr<ILocomotionProvider> mLocomotionProvider;
    std::unique_ptr<ISyncProvider> mSyncProvider;
    std::unique_ptr<HybridWorldRuntimeApi> mRuntimeApi;
    std::unique_ptr<HybridWorldScenePackageDownloader> mScenePackageDownloader;
    std::string mTrustedSceneOrigin;
    std::filesystem::path mScenePackageCacheRoot;
    std::uint64_t mSceneGrantRequestId = 0;
    std::string mPendingSceneGrantWorldId;
    std::string mPendingSceneGrantPackageId;
    std::string mDownloadingSceneWorldId;
    std::string mDownloadingScenePackageId;
    bool mSceneDownloadPreEntry = false;
    bool mPreEntryScenePackageReady = false;
    std::unique_ptr<HybridWorldRuntimeWebSocketClient> mRuntimeWebSocket;
    std::uint64_t mRuntimeRealtimeSequence = 0;
    std::uint64_t mRuntimeLastAvatarSendMs = 0;
    std::uint64_t mRuntimeLastHeartbeatMs = 0;
    std::uint64_t mRuntimeLastCheckpointMs = 0;
    bool mRuntimeRealtimeEverConnected = false;
    bool mRuntimeResumePending = false;
    bool mRuntimeLeavePending = false;
    bool mRuntimeLeaveRequestPending = false;
    std::chrono::system_clock::time_point mRuntimeLeaveRetryAt{};
    std::chrono::system_clock::time_point mRuntimeResumeRetryAt{};
    std::chrono::system_clock::time_point mRuntimeTokenRefreshRetryAt{};
    HybridWorldAuthTokens mRuntimeAuthTokens;
    HybridWorldDeviceAuthorization mDeviceAuthorization;
    HybridWorldRuntimeSession mRuntimeSession;
    std::unordered_map<std::uint64_t, RuntimeRequestKind> mRuntimeRequestKinds;
    std::unordered_map<std::uint64_t, std::string> mRuntimeEntityRequestInstances;
    bool mRuntimeEntitiesLoading = false;
    std::chrono::system_clock::time_point mRuntimeEntitySnapshotRetryAt{};
    std::vector<std::string> mPendingEntityEvents;
    uint64_t mOutgoingSeq = 0;
    HybridWorldSpaceTransform mSpaceTransform;
    HybridWorldCameraRig mCameraRig;
    HybridWorldCameraPose mCameraPose;
    bool mHasCameraPose = false;
    bool mHasSpaceTransform = false;
};

} // namespace hybridworld
