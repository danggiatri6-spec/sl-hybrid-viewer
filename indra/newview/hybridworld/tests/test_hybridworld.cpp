#include "../hybridworld_controller.h"
#include "../hybridworld_sync_protocol.h"
#include "../hybridworld_runtime_session.h"

#include <chrono>

#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace hybridworld;

static bool approxEqual(float a, float b, float eps = 1e-4f)
{
    return std::abs(a - b) <= eps;
}

static void testDeviceAuthorizationPollingState()
{
    HybridWorldDeviceAuthorization auth;
    const auto now = std::chrono::system_clock::now();
    auth.device_code = "device-code";
    auth.user_code = "ABCD-1234";
    auth.verification_uri = "https://api.example.test/api/v1/auth/device/verify/primary";
    auth.interval_seconds = 5;
    auth.expires_at = now + std::chrono::minutes(5);
    auth.next_poll_at = now + std::chrono::seconds(5);
    auth.pending = true;

    assert(auth.isValid(now));
    assert(!auth.canPoll(now));
    assert(auth.canPoll(now + std::chrono::seconds(5)));
    assert(!auth.isValid(now + std::chrono::minutes(6)));

    auth.interval_seconds = 10;
    auth.next_poll_at = now + std::chrono::seconds(10);
    assert(!auth.canPoll(now + std::chrono::seconds(9)));
    assert(auth.canPoll(now + std::chrono::seconds(10)));

    auth.clear();
    assert(!auth.pending);
    assert(auth.device_code.empty());
    assert(auth.user_code.empty());
    assert(auth.verification_uri.empty());
}

static void testM1StateMachineAndSceneLifecycle()
{
    auto& ctrl = HybridWorldController::instance();
    ctrl.onSLDisconnect();
    assert(ctrl.getMode() == HybridModeState::Disabled);

    std::string err;
    // Failure injection: missing file must transition to Failed and allow recovery
    bool ok = ctrl.enterHybridWorld("Z:/nonexistent/missing.gltf", "av-1", {10.f, 20.f, 0.f}, err);
    assert(!ok);
    assert(ctrl.getMode() == HybridModeState::Failed);
    assert(!ctrl.scene().isLoaded());

    // Enter with valid test glTF scene
    ok = ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "av-1", {128.f, 128.f, 25.f}, err);
    assert(ok);
    assert(ctrl.getMode() == HybridModeState::Active);
    assert(ctrl.scene().isLoaded());

    // Repeated enter while Active must be rejected cleanly
    bool reenter = ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "av-1", {0.f, 0.f, 0.f}, err);
    assert(!reenter);
    assert(ctrl.getMode() == HybridModeState::Active);

    // Exit restores Disabled & unloads scene
    ctrl.exitHybridWorld();
    assert(ctrl.getMode() == HybridModeState::Disabled);
    assert(!ctrl.scene().isLoaded());

    // Teleport triggers clean exit
    ok = ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "av-1", {128.f, 128.f, 25.f}, err);
    assert(ok);
    ctrl.onTeleportOrRegionChange();
    assert(ctrl.getMode() == HybridModeState::Disabled);
}

static void testM1ObjectOwnershipFilterAndCoordinateConversion()
{
    HybridWorldSettings settings;
    // Active Hybrid World: hide SL environment/world objects, preserve Avatar, Attachments, Animesh-on-Avatar, HUD
    ObjectOwnershipDescriptor terrain{RenderObjectCategory::Terrain};
    ObjectOwnershipDescriptor water{RenderObjectCategory::Water};
    ObjectOwnershipDescriptor sky{RenderObjectCategory::SkyGeometry};
    ObjectOwnershipDescriptor world_prim{RenderObjectCategory::UnknownWorldObject};
    ObjectOwnershipDescriptor avatar{RenderObjectCategory::AvatarBody, true, false, false, false, false};
    ObjectOwnershipDescriptor rigged_cloth{RenderObjectCategory::AttachmentRigged, false, true, false, true, false};
    ObjectOwnershipDescriptor hair{RenderObjectCategory::AttachmentNonRigged, false, true, false, true, false};
    ObjectOwnershipDescriptor animesh_pet{RenderObjectCategory::AnimeshOnAvatar, false, true, false, true, true};
    ObjectOwnershipDescriptor hud{RenderObjectCategory::HUDAttachment, false, true, true, true, false};
    ObjectOwnershipDescriptor local_scene{RenderObjectCategory::LocalHybridScene};

    assert(!HybridWorldRenderAdapter::shouldRenderObject(true, settings, terrain));
    assert(!HybridWorldRenderAdapter::shouldRenderObject(true, settings, water));
    assert(!HybridWorldRenderAdapter::shouldRenderObject(true, settings, sky));
    assert(!HybridWorldRenderAdapter::shouldRenderObject(true, settings, world_prim));

    assert(HybridWorldRenderAdapter::shouldRenderObject(true, settings, avatar));
    assert(HybridWorldRenderAdapter::shouldRenderObject(true, settings, rigged_cloth));
    assert(HybridWorldRenderAdapter::shouldRenderObject(true, settings, hair));
    assert(HybridWorldRenderAdapter::shouldRenderObject(true, settings, animesh_pet));
    assert(HybridWorldRenderAdapter::shouldRenderObject(true, settings, hud));
    assert(HybridWorldRenderAdapter::shouldRenderObject(true, settings, local_scene));

    // When Disabled, SL world renders and LocalHybridScene does not
    assert(HybridWorldRenderAdapter::shouldRenderObject(false, settings, terrain));
    assert(HybridWorldRenderAdapter::shouldRenderObject(false, settings, world_prim));
    assert(!HybridWorldRenderAdapter::shouldRenderObject(false, settings, local_scene));

    // glTF Y-up -> Z-up roundtrip
    HWVec3 gltf_pt{1.5f, 2.0f, 3.5f};
    HWVec3 zup = HybridWorldRenderAdapter::convertGltfYUpToZUp(gltf_pt);
    assert(approxEqual(zup.x, 1.5f) && approxEqual(zup.y, -3.5f) && approxEqual(zup.z, 2.0f));
    HWVec3 back = HybridWorldRenderAdapter::convertZUpToGltfYUp(zup);
    assert(approxEqual(back.x, gltf_pt.x) && approxEqual(back.y, gltf_pt.y) && approxEqual(back.z, gltf_pt.z));
}

static void testM2DualCoordinateIsolation()
{
    HybridWorldState state;
    HybridTransform sl_anchor{{128.f, 128.f, 22.f}, HWQuat::fromYaw(0.f)};
    HybridTransform world_pose{{300.f, -50.f, 5.f}, HWQuat::fromYaw(1.57f)};

    state.updateSLAuthoritativePose("av-1", sl_anchor, true);
    state.setWorldPose("av-1", world_pose, true);

    // Subsequent SL server position update must NOT overwrite presentation_transform or world_transform
    HybridTransform sl_jitter{{128.1f, 127.9f, 22.f}, HWQuat::fromYaw(0.1f)};
    state.updateSLAuthoritativePose("av-1", sl_jitter, true);

    AvatarWorldState out;
    assert(state.getAvatarState("av-1", out));
    assert(approxEqual(out.sl_transform.position.x, 128.1f));
    assert(approxEqual(out.world_transform.position.x, 300.f));
    assert(approxEqual(out.presentation_transform.position.x, 300.f));

    HWVec3 offset;
    assert(HybridWorldPresentationAdapter::computePresentationOffset(state, "av-1", offset));
    assert(approxEqual(offset.x, 300.f - 128.1f));
    assert(HybridWorldPresentationAdapter::shouldBypassSLAnchorCulling(true, state, "av-1"));

    // Invalidating SL presence immediately falls back to SL transform
    state.markSLPresenceInvalid("av-1");
    assert(state.getAvatarState("av-1", out));
    assert(!out.use_world_transform);
    assert(!HybridWorldPresentationAdapter::shouldBypassSLAnchorCulling(true, state, "av-1"));
}

static void testM3InputRoutingAndCharacterController()
{
    HybridWorldInputRouter router;
    router.setHybridModeActive(true);

    // Chat UI focus must block movement and clear held keys (also verify lowercase 'w' support)
    assert(router.handleMovementKey('w', true) == InputRouteResult::HandledByHybridWorld);
    assert(router.getMovementInput().forward);
    assert(router.handleMovementKey('w', false) == InputRouteResult::HandledByHybridWorld);
    assert(!router.getMovementInput().forward);
    assert(router.handleMovementKey('W', true) == InputRouteResult::HandledByHybridWorld);
    assert(router.getMovementInput().forward);
    router.setUIFocusActive(true);
    assert(!router.getMovementInput().forward);
    assert(router.handleMovementKey('W', true) == InputRouteResult::PassToSL);

    // Window focus loss clears held keys
    router.setUIFocusActive(false);
    assert(router.handleMovementKey('W', true) == InputRouteResult::HandledByHybridWorld);
    router.onWindowFocusLost();
    assert(!router.getMovementInput().forward);

    // Character controller: walk, wall collision, ramp climb, jump & gravity
    HybridWorldCharacterController cc;
    cc.reset({0.f, 0.f, 0.f}, 0.f);
    cc.setGroundZ(0.f);
    cc.setColliders({
        // Solid wall at x in [3.0, 4.0]
        {{3.0f, -2.0f, 0.0f}, {4.0f, 2.0f, 3.0f}, false},
        // Ramp along x in [-4.0, -1.0], rising from 0.0 to 1.0
        {{-4.0f, -2.0f, 0.0f}, {-1.0f, 2.0f, 1.0f}, true}
    });

    MovementInputState walk_fwd;
    walk_fwd.forward = true;
    for (int i = 0; i < 60; ++i)
    {
        cc.step(0.05f, walk_fwd);
    }
    // Stopped before wall at x=3.0 (minus radius 0.35)
    assert(cc.getPosition().x <= 2.66f);
    assert(cc.getMotionState() == MotionState::Walk);

    // Jump & land
    MovementInputState jump_input;
    jump_input.jump = true;
    cc.step(0.05f, jump_input);
    assert(!cc.isGrounded());
    assert(cc.getMotionState() == MotionState::Jump);
    jump_input.jump = false;
    for (int i = 0; i < 30; ++i)
    {
        cc.step(0.05f, jump_input);
    }
    assert(cc.isGrounded());
    assert(approxEqual(cc.getPosition().z, 0.0f));

    // Resume restores the saved pose, velocity, and airborne state.
    const HybridTransform saved_pose{{14.f, -3.f, 8.f}, HWQuat::fromYaw(1.1f)};
    const HWVec3 saved_velocity{1.5f, -0.5f, 2.0f};
    cc.restoreCheckpoint(saved_pose, saved_velocity, false);
    assert(approxEqual(cc.getPosition().x, 14.f));
    assert(approxEqual(cc.getPosition().y, -3.f));
    assert(approxEqual(cc.getPosition().z, 8.f));
    assert(approxEqual(cc.getVelocity().x, 1.5f));
    assert(approxEqual(cc.getVelocity().z, 2.0f));
    assert(!cc.isGrounded());
    assert(approxEqual(cc.getYaw(), 1.1f));
}

static void testM4SyncProtocol()
{
    SyncStatePacket pkt;
    pkt.world_id = "otherlife_hub_001";
    pkt.session_id = "sess_01";
    pkt.otherlife_user_id = "ol_user_a";
    pkt.avatar_instance_id = "av_a";
    pkt.sequence = 42;
    pkt.timestamp_ms = 1796569200000ULL;
    pkt.position = {12.5f, -4.0f, 1.25f};
    pkt.rotation = HWQuat::fromYaw(0.5f);
    pkt.motion_state = MotionState::Run;
    pkt.grounded = true;

    std::string json = HybridWorldSyncProtocol::serialize(pkt);
    SyncStatePacket parsed;
    std::string err;
    assert(HybridWorldSyncProtocol::deserialize(json, parsed, err));
    assert(HybridWorldSyncProtocol::validatePacket(parsed, 41, err));
    assert(parsed.sequence == 42);
    assert(parsed.motion_state == MotionState::Run);
    assert(approxEqual(parsed.position.x, 12.5f));

    // Reject duplicate/out-of-order sequence
    assert(!HybridWorldSyncProtocol::validatePacket(parsed, 42, err));

    // Reject forbidden SL asset payload
    SyncStatePacket bad;
    assert(!HybridWorldSyncProtocol::deserialize("{\"protocol_version\":1,\"asset_uuid\":\"123\"}", bad, err));
}

static void testRepeatedEnterExitStress()
{
    auto& ctrl = HybridWorldController::instance();
    ctrl.onSLDisconnect();
    std::string err;
    for (int i = 0; i < 20; ++i)
    {
        bool ok = ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "av-stress", {static_cast<float>(i), 0.f, 0.f}, err);
        assert(ok);
        assert(ctrl.getMode() == HybridModeState::Active);
        assert(ctrl.scene().isLoaded());

        ctrl.inputRouter().handleMovementKey('W', true);
        ctrl.stepFrame(0.05f, "av-stress");

        ctrl.exitHybridWorld();
        assert(ctrl.getMode() == HybridModeState::Disabled);
        assert(!ctrl.scene().isLoaded());
        assert(!ctrl.inputRouter().getMovementInput().forward);
    }

    // Scene switching while Active & explicit cleanup on SL disconnect
    assert(ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "av-switch", {0.f, 0.f, 0.f}, err));
    assert(ctrl.scene().loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, err));
    assert(ctrl.scene().isLoaded());
    ctrl.onSLDisconnect();
    assert(ctrl.getMode() == HybridModeState::Disabled);
    assert(!ctrl.scene().isLoaded());
}

class MockCustomSceneProvider : public IWorldSceneProvider
{
public:
    bool loadScene(const std::string& uri, bool, std::string&) override { mUri = uri; mLoaded = true; return true; }
    void unloadScene() override { mLoaded = false; mUri.clear(); }
    bool isLoaded() const override { return mLoaded; }
    const std::string& getScenePath() const override { return mUri; }
private:
    bool mLoaded = false;
    std::string mUri;
};

static void testPluggableBackendReplacement()
{
    auto& ctrl = HybridWorldController::instance();
    ctrl.onSLDisconnect();
    ctrl.setSceneProvider(std::make_unique<MockCustomSceneProvider>());

    std::string err;
    assert(ctrl.enterHybridWorld("custom://procedural-world-v1", "av-swap", {0.f, 0.f, 0.f}, err));
    assert(ctrl.scene().isLoaded());
    assert(ctrl.scene().getScenePath() == "custom://procedural-world-v1");
    ctrl.exitHybridWorld();
    assert(!ctrl.scene().isLoaded());

    // Restore default experimental glTF provider
    ctrl.setSceneProvider(nullptr);
}

class MockSyncProvider : public ISyncProvider
{
public:
    bool connectAsync(const std::string&, uint16_t) override { mConnected = true; return true; }
    void disconnect() override { mConnected = false; mQueue.clear(); }
    bool isConnected() const override { return mConnected; }
    void sendState(const SyncStatePacket& pkt) override { mSent.push_back(pkt); }
    std::vector<SyncStatePacket> pollIncoming() override
    {
        auto out = std::move(mQueue);
        mQueue.clear();
        return out;
    }
    void pushIncoming(const SyncStatePacket& pkt) { mQueue.push_back(pkt); }
    std::vector<SyncStatePacket> mSent;
private:
    bool mConnected = false;
    std::vector<SyncStatePacket> mQueue;
};

static void testRemoteSequenceMonotonicityAndProviderSwapWhileActive()
{
    auto& ctrl = HybridWorldController::instance();
    ctrl.onSLDisconnect();

    auto mock_sync = std::make_unique<MockSyncProvider>();
    MockSyncProvider* sync_ptr = mock_sync.get();
    ctrl.setSyncProvider(std::move(mock_sync));

    std::string err;
    assert(ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "self-av", {0.f, 0.f, 0.f}, err));
    assert(ctrl.startSync("127.0.0.1", 8765));

    // Push seq 5 for peer-1 -> accepted
    SyncStatePacket p5{1, "state_update", "w1", "s1", "u1", "peer-1", 5, 1000, {10.f, 0.f, 0.f}, {0.f, 0.f, 0.f, 1.f}, MotionState::Walk, false};
    sync_ptr->pushIncoming(p5);
    ctrl.pollRemoteSyncStates("self-av");

    AvatarWorldState av1;
    assert(ctrl.state().getAvatarState("peer-1", av1));
    assert(av1.last_sync_sequence == 5);
    assert(approxEqual(av1.world_transform.position.x, 10.f));

    // Push stale seq 3 for peer-1 -> must be rejected!
    SyncStatePacket p3 = p5;
    p3.sequence = 3;
    p3.position = {99.f, 0.f, 0.f};
    sync_ptr->pushIncoming(p3);
    ctrl.pollRemoteSyncStates("self-av");
    assert(ctrl.state().getAvatarState("peer-1", av1));
    assert(av1.last_sync_sequence == 5);
    assert(approxEqual(av1.world_transform.position.x, 10.f));

    // stepFrame populates non-zero timestamp_ms
    ctrl.stepFrame(0.016f, "self-av");
    assert(!sync_ptr->mSent.empty());
    assert(sync_ptr->mSent.back().timestamp_ms > 0);

    // Swapping scene provider while Active must cleanly exit to Disabled first
    ctrl.setSceneProvider(std::make_unique<MockCustomSceneProvider>());
    assert(ctrl.getMode() == HybridModeState::Disabled);

    // Restore defaults
    ctrl.setSceneProvider(nullptr);
    ctrl.setSyncProvider(nullptr);
}

static void testAuthenticatedRuntimeSessionState()
{
    HybridWorldSettings settings;
    assert(settings.api_base_url.empty());
    assert(settings.world_id.empty());
    assert(settings.scene_package_id.empty());
    assert(settings.room_key == "main");
    assert(settings.device_client_id == "sl-hybrid-viewer");
    assert(settings.test_sync_ws_url.empty());

    using Clock = std::chrono::system_clock;
    const auto now = Clock::now();

    HybridWorldAuthTokens tokens;
    assert(!tokens.hasAccessToken(now));
    assert(!tokens.hasRefreshToken(now));

    tokens.access_token = "opaque-access";
    tokens.refresh_token = "opaque-refresh";
    tokens.access_expires_at = now + std::chrono::minutes(5);
    tokens.refresh_expires_at = now + std::chrono::hours(24);
    assert(tokens.hasAccessToken(now));
    assert(tokens.hasRefreshToken(now));
    assert(!tokens.hasAccessToken(tokens.access_expires_at));

    tokens.clear();
    assert(tokens.access_token.empty());
    assert(tokens.refresh_token.empty());
    assert(!tokens.hasAccessToken(now));
    assert(!tokens.hasRefreshToken(now));

    HybridWorldRuntimeSession session;
    assert(!session.hasWorldBinding());
    assert(!session.hasRuntimeBinding());
    assert(!session.hasRealtimeTicket(now));

    session.world_id = "world-uuid";
    session.scene_package_id = "scene-package-uuid";
    session.room_key = "main";
    session.world_instance_id = "instance-uuid";
    session.session_id = "session-uuid";
    session.runtime_epoch = 4;
    session.realtime_path = "/api/v1/instances/instance-uuid/realtime";
    session.ws_ticket = "single-use-ticket";
    session.ws_ticket_expires_at = now + std::chrono::seconds(30);
    session.checkpoint.available = true;
    session.checkpoint.position = {12.f, 4.f, 2.f};
    session.checkpoint.rotation = HWQuat::fromYaw(0.5f);
    session.checkpoint.velocity = {1.f, 0.f, 0.f};
    session.checkpoint.grounded = false;

    assert(session.hasWorldBinding());
    assert(session.hasRuntimeBinding());
    assert(session.hasRealtimeTicket(now));
    assert(!session.hasRealtimeTicket(session.ws_ticket_expires_at));

    session.clearRealtimeTicket();
    assert(!session.hasRealtimeTicket(now));
    assert(session.hasRuntimeBinding());

    session.clear();
    assert(!session.hasWorldBinding());
    assert(!session.hasRuntimeBinding());
    assert(!session.checkpoint.available);

    HybridWorldDeviceAuthorization device;
    assert(device.status == HybridWorldDeviceAuthorizationStatus::Idle);
    assert(!device.isPending(now));
    device.device_code = "device-secret";
    device.user_code = "ABCD-1234";
    device.verification_uri = "https://inrealm.example/api/v1/auth/device/verify/primary";
    device.expires_at = now + std::chrono::minutes(10);
    device.poll_interval_seconds = 5;
    device.next_poll_at = now + std::chrono::seconds(5);
    device.status = HybridWorldDeviceAuthorizationStatus::Pending;
    assert(device.isPending(now));
    assert(!device.canPoll(now));
    assert(device.canPoll(now + std::chrono::seconds(5)));
    device.poll_interval_seconds += 5;
    device.next_poll_at = now + std::chrono::seconds(10);
    assert(!device.canPoll(now + std::chrono::seconds(5)));
    assert(device.canPoll(now + std::chrono::seconds(10)));
    device.status = HybridWorldDeviceAuthorizationStatus::Authorized;
    device.device_code.clear();
    assert(!device.isPending(now));
    device.clear();
    assert(device.status == HybridWorldDeviceAuthorizationStatus::Idle);
    assert(device.user_code.empty());

    HybridWorldState remote_states;
    remote_states.updateRemoteSyncPose(
        "remote-session",
        HybridTransform{{0.f, 0.f, 0.f}, HWQuat::fromYaw(0.f)},
        1, 1000, MotionState::Walk, false);
    remote_states.updateRemoteSyncPose(
        "remote-session",
        HybridTransform{{10.f, 2.f, 0.f}, HWQuat::fromYaw(1.5707963f)},
        2, 1100, MotionState::Run, true);
    remote_states.interpolateRemotePoses(1150, 100);
    AvatarWorldState remote;
    assert(remote_states.getAvatarState("remote-session", remote));
    assert(approxEqual(remote.presentation_transform.position.x, 5.f));
    assert(approxEqual(remote.presentation_transform.position.y, 1.f));
    assert(remote.remote_motion_state == MotionState::Run);
    assert(remote.remote_grounded);
}

int main()
{
    testDeviceAuthorizationPollingState();
    testM1StateMachineAndSceneLifecycle();
    testAuthenticatedRuntimeSessionState();
    testM1ObjectOwnershipFilterAndCoordinateConversion();
    testM2DualCoordinateIsolation();
    testM3InputRoutingAndCharacterController();
    testM4SyncProtocol();
    testRepeatedEnterExitStress();
    testPluggableBackendReplacement();
    testRemoteSequenceMonotonicityAndProviderSwapWhileActive();
    std::cout << "ALL HYBRIDWORLD STANDALONE TESTS PASSED" << std::endl;
    return 0;
}
