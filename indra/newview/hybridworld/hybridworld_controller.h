#pragma once

#include "hybridworld_character_controller.h"
#include "hybridworld_input_router.h"
#include "hybridworld_presentation_adapter.h"
#include "hybridworld_render_adapter.h"
#include "hybridworld_scene.h"
#include "hybridworld_settings.h"
#include "hybridworld_state.h"
#include "hybridworld_sync_client.h"
#include <string>

namespace hybridworld
{

class HybridWorldController
{
public:
    static HybridWorldController& instance();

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

    HybridWorldSettings& settings() { return mSettings; }
    const HybridWorldSettings& settings() const { return mSettings; }
    HybridWorldState& state() { return mState; }
    const HybridWorldState& state() const { return mState; }
    HybridWorldScene& scene() { return mScene; }
    HybridWorldInputRouter& inputRouter() { return mInputRouter; }
    HybridWorldCharacterController& characterController() { return mCharacter; }
    HybridWorldSyncClient& syncClient() { return mSyncClient; }

    bool startSync(const std::string& host, uint16_t port);
    void stopSync();
    void pollRemoteSyncStates(const std::string& self_avatar_id);

    bool shouldRenderViewerObject(const ObjectOwnershipDescriptor& desc) const;

private:
    HybridWorldController() = default;

    HybridWorldSettings mSettings;
    HybridWorldState mState;
    HybridWorldScene mScene;
    HybridWorldInputRouter mInputRouter;
    HybridWorldCharacterController mCharacter;
    HybridWorldSyncClient mSyncClient;
    uint64_t mOutgoingSeq = 0;
};

} // namespace hybridworld
