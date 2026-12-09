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

#include "../hybridworld_controller.h"
#include "../hybridworld_camera_rig.h"
#include "../hybridworld_sync_protocol.h"
#include "../hybridworld_runtime_session.h"

#include <chrono>
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace hybridworld;

static bool approxEqual(float a, float b, float eps = 1e-4f)
{
    return std::abs(a - b) <= eps;
}

static void testM0ReversibleSpaceTransform()
{
    const float half_pi = 1.57079632679f;
    HybridTransform anchor{{100.f, 200.f, 30.f}, HWQuat::fromYaw(half_pi)};
    HybridWorldSpaceTransform frame(anchor, 1.0f);
    assert(frame.isValid());

    // Realm +X maps to SL +Y after a 90-degree anchor yaw.
    HybridTransform realm{{10.f, 0.f, 2.f}, HWQuat::fromYaw(0.25f)};
    HybridTransform sl;
    assert(frame.realmToSL(realm, sl));
    assert(approxEqual(sl.position.x, 100.f, 1e-3f));
    assert(approxEqual(sl.position.y, 210.f, 1e-3f));
    assert(approxEqual(sl.position.z, 32.f, 1e-3f));

    HybridTransform round_trip;
    assert(frame.slToRealm(sl, round_trip));
    assert(approxEqual(round_trip.position.x, realm.position.x, 1e-3f));
    assert(approxEqual(round_trip.position.y, realm.position.y, 1e-3f));
    assert(approxEqual(round_trip.position.z, realm.position.z, 1e-3f));

    // Orientation composition and inverse must also round-trip.
    const float dot = round_trip.rotation.x*realm.rotation.x +
                      round_trip.rotation.y*realm.rotation.y +
                      round_trip.rotation.z*realm.rotation.z +
                      round_trip.rotation.w*realm.rotation.w;
    assert(approxEqual(std::abs(dot), 1.f, 1e-3f));

    HybridWorldSpaceTransform scaled(anchor, 2.0f);
    assert(scaled.realmToSL(realm, sl));
    assert(approxEqual(sl.position.y, 220.f, 1e-3f));
    assert(scaled.slToRealm(sl, round_trip));
    assert(approxEqual(round_trip.position.x, 10.f, 1e-3f));

    HybridWorldSpaceTransform invalid(anchor, 0.0f);
    assert(!invalid.isValid());
    assert(!invalid.realmToSL(realm, sl));

    HybridTransform malformed = realm;
    malformed.rotation = {0.f, 0.f, 0.f, 0.f};
    assert(!frame.realmToSL(malformed, sl));
    malformed = sl;
    malformed.rotation = {0.f, 0.f, 0.f, 0.f};
    assert(!frame.slToRealm(malformed, round_trip));
}

static void testM0RayFrameConversion()
{
    const float half_pi = 1.57079632679f;
    HybridTransform anchor{{100.f, 200.f, 30.f}, HWQuat::fromYaw(half_pi)};
    HybridWorldSpaceTransform frame(anchor, 2.0f);

    // SL ray at the mapped realm point (10, 0, 0), looking along mapped +X.
    HybridWorldRay sl_ray;
    sl_ray.origin = {100.f, 220.f, 30.f};
    sl_ray.direction = {0.f, 1.f, 0.f};
    HybridWorldRay realm_ray;
    float realm_range = 0.f;
    assert(frame.slRayToRealm(sl_ray, 50.f, realm_ray, realm_range));
    assert(approxEqual(realm_ray.origin.x, 10.f));
    assert(approxEqual(realm_ray.origin.y, 0.f));
    assert(approxEqual(realm_ray.origin.z, 0.f));
    assert(approxEqual(realm_ray.direction.x, 1.f));
    assert(approxEqual(realm_ray.direction.y, 0.f));
    assert(approxEqual(realm_range, 25.f));

    HybridWorldRay round_trip;
    float sl_range = 0.f;
    assert(frame.realmRayToSL(realm_ray, realm_range, round_trip, sl_range));
    assert(approxEqual(round_trip.origin.x, sl_ray.origin.x));
    assert(approxEqual(round_trip.origin.y, sl_ray.origin.y));
    assert(approxEqual(round_trip.origin.z, sl_ray.origin.z));
    assert(approxEqual(round_trip.direction.x, sl_ray.direction.x));
    assert(approxEqual(round_trip.direction.y, sl_ray.direction.y));
    assert(approxEqual(sl_range, 50.f));

    HybridWorldRayHit realm_hit;
    realm_hit.object_id = "object-1";
    realm_hit.distance = 5.f;
    realm_hit.world_position = {12.f, 0.f, 1.f};
    realm_hit.world_normal = {0.f, 1.f, 0.f};
    HybridWorldRayHit sl_hit;
    assert(frame.realmRayHitToSL(realm_hit, sl_hit));
    assert(approxEqual(sl_hit.distance, 10.f));
    assert(approxEqual(sl_hit.world_position.x, 100.f));
    assert(approxEqual(sl_hit.world_position.y, 224.f));
    assert(approxEqual(sl_hit.world_position.z, 32.f));
    assert(approxEqual(sl_hit.world_normal.x, -1.f));
    assert(approxEqual(sl_hit.world_normal.y, 0.f));
    HybridWorldRayHit hit_round_trip;
    assert(frame.slRayHitToRealm(sl_hit, hit_round_trip));
    assert(approxEqual(hit_round_trip.distance, realm_hit.distance));
    assert(approxEqual(hit_round_trip.world_position.x, realm_hit.world_position.x));
    assert(approxEqual(hit_round_trip.world_position.y, realm_hit.world_position.y));
    assert(approxEqual(hit_round_trip.world_position.z, realm_hit.world_position.z));
    assert(approxEqual(hit_round_trip.world_normal.y, realm_hit.world_normal.y));

    sl_ray.direction = {0.f, 0.f, 0.f};
    assert(!frame.slRayToRealm(sl_ray, 50.f, realm_ray, realm_range));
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

static void testExplicitEntryCoordinateContract()
{
    auto& ctrl = HybridWorldController::instance();
    ctrl.onSLDisconnect();

    HybridWorldController::EntryContext entry;
    entry.sl_anchor = {{128.f, 96.f, 24.f}, HWQuat::fromYaw(0.5f)};
    entry.realm_spawn = {{4.f, -3.f, 2.f}, HWQuat::fromYaw(1.25f)};
    entry.world_to_sl_scale = 1.5f;

    std::string err;
    HybridWorldController::EntryContext invalid_entry = entry;
    invalid_entry.realm_spawn.rotation = {0.f, 0.f, 0.f, 0.f};
    assert(!ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "invalid-entry-av", invalid_entry, err));
    assert(!ctrl.isActive());
    assert(!ctrl.hasSpaceTransform());

    err.clear();
    assert(ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "entry-contract-av", entry, err));
    assert(ctrl.hasSpaceTransform());
    assert(approxEqual(ctrl.spaceTransform().getScale(), 1.5f));

    HybridTransform mapped;
    assert(ctrl.spaceTransform().realmToSL(entry.realm_spawn, mapped));
    assert(approxEqual(mapped.position.x, 128.f + 1.5f * (std::cos(0.5f) * 4.f - std::sin(0.5f) * -3.f)));
    assert(approxEqual(mapped.position.y, 96.f + 1.5f * (std::sin(0.5f) * 4.f + std::cos(0.5f) * -3.f)));

    auto* character = dynamic_cast<HybridWorldCharacterController*>(&ctrl.locomotion());
    assert(character != nullptr);
    const HybridTransform initial = character->getTransform();
    assert(approxEqual(initial.position.x, 4.f));
    assert(approxEqual(initial.position.y, -3.f));
    assert(approxEqual(initial.position.z, 2.f));
    assert(approxEqual(character->getYaw(), 1.25f));

    AvatarWorldState entry_state;
    assert(ctrl.state().getAvatarState("entry-contract-av", entry_state));
    assert(approxEqual(entry_state.world_transform.position.x, 4.f));
    assert(approxEqual(entry_state.presentation_transform.position.x, mapped.position.x));
    assert(approxEqual(entry_state.presentation_transform.position.y, mapped.position.y));
    assert(approxEqual(entry_state.presentation_transform.position.z, mapped.position.z));
    assert(approxEqual(entry_state.presentation_transform.rotation.z, mapped.rotation.z));
    assert(approxEqual(entry_state.presentation_transform.rotation.w, mapped.rotation.w));

    // Each local movement update must retain realm coordinates while publishing
    // a separately mapped SL presentation pose.
    ctrl.stepFrame(0.016f, "entry-contract-av");
    assert(ctrl.state().getAvatarState("entry-contract-av", entry_state));
    HybridTransform expected_after_step;
    assert(ctrl.spaceTransform().realmToSL(entry_state.world_transform, expected_after_step));
    assert(approxEqual(entry_state.presentation_transform.position.x, expected_after_step.position.x));
    assert(approxEqual(entry_state.presentation_transform.position.y, expected_after_step.position.y));
    assert(approxEqual(entry_state.presentation_transform.position.z, expected_after_step.position.z));

    ctrl.exitHybridWorld();
    assert(!ctrl.hasSpaceTransform());

    // The compatibility overload keeps historical behavior without claiming
    // that an explicit SL<->InRealm coordinate frame was supplied.
    assert(ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "legacy-entry-av", {12.f, 8.f, 3.f}, err));
    assert(!ctrl.hasSpaceTransform());
    ctrl.exitHybridWorld();

    // Explicit standalone entry must not require or fabricate an SL coordinate
    // frame. Its initial presentation pose remains in realm-local coordinates.
    HybridWorldController::EntryContext standalone_entry;
    standalone_entry.has_sl_anchor = false;
    standalone_entry.realm_spawn = {{31.f, -12.f, 4.f}, HWQuat::fromYaw(0.75f)};
    assert(ctrl.enterHybridWorld(HYBRIDWORLD_TEST_GLTF_PATH, "standalone-entry-av", standalone_entry, err));
    assert(ctrl.isActive());
    assert(!ctrl.hasSpaceTransform());
    AvatarWorldState standalone_state;
    assert(ctrl.state().getAvatarState("standalone-entry-av", standalone_state));
    assert(approxEqual(standalone_state.world_transform.position.x, 31.f));
    assert(approxEqual(standalone_state.world_transform.position.y, -12.f));
    assert(approxEqual(standalone_state.presentation_transform.position.x, 31.f));
    assert(approxEqual(standalone_state.presentation_transform.position.y, -12.f));
    assert(approxEqual(standalone_state.presentation_transform.position.z, 4.f));
    ctrl.exitHybridWorld();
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
    // UI focus consumes movement keys instead of leaking them to SL bindings.
    assert(router.handleMovementKey('W', true) == InputRouteResult::HandledByHybridWorld);
    assert(router.handleMovementKey('A', true) == InputRouteResult::HandledByHybridWorld);
    assert(!router.getMovementInput().strafe_left);

    // A/D strafe and arrow keys turn independently.
    router.setUIFocusActive(false);
    assert(router.handleMovementKey('A', true) == InputRouteResult::HandledByHybridWorld);
    assert(router.getMovementInput().strafe_left);
    assert(router.handleMovementKey(KEY_RIGHT, true) == InputRouteResult::HandledByHybridWorld);
    assert(router.getMovementInput().turn_right);
    assert(router.handleMovementKey('A', false) == InputRouteResult::HandledByHybridWorld);
    assert(!router.getMovementInput().strafe_left);

    // Window focus loss clears held keys.
    assert(router.handleMovementKey('W', true) == InputRouteResult::HandledByHybridWorld);
    router.onWindowFocusLost();
    assert(!router.getMovementInput().forward);
    assert(!router.getMovementInput().turn_right);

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
}

static void testRampSlopeLimitAndClimbing()
{
    HybridWorldCharacterController walkable;
    walkable.reset({-3.5f, 0.f, 0.f}, 0.f);
    walkable.setGroundZ(0.f);
    walkable.setColliders({
        {{-4.f, -2.f, 0.f}, {-1.f, 2.f, 1.f}, true}
    });

    MovementInputState forward;
    forward.forward = true;
    for (int i = 0; i < 5; ++i)
        walkable.step(0.1f, forward);

    // A 1:3 ramp is walkable and raises the character's feet with the surface.
    assert(walkable.getPosition().x > -2.0f);
    assert(walkable.getPosition().z > 0.6f);
    assert(walkable.getPosition().z < 0.9f);

    HybridWorldCharacterController too_steep;
    too_steep.reset({-3.5f, 0.f, 0.f}, 0.f);
    too_steep.setGroundZ(0.f);
    too_steep.setColliders({
        {{-4.f, -2.f, 0.f}, {-3.f, 2.f, 2.f}, true}
    });
    too_steep.step(0.1f, forward);

    // A 2:1 ramp exceeds the 50-degree walkable limit and blocks movement.
    assert(too_steep.getPosition().x < -3.4f);
    assert(approxEqual(too_steep.getPosition().z, 0.f));
}


static void testStepHeightAndWallSliding()
{
    // A step below the configured 0.45 m limit is traversable.
    HybridWorldCharacterController low_step;
    low_step.reset({0.f, 0.f, 0.f}, 0.f);
    low_step.setGroundZ(0.f);
    low_step.setColliders({{{1.f, -1.f, 0.f}, {1.5f, 1.f, 0.3f}, false}});
    MovementInputState forward;
    forward.forward = true;
    for (int i = 0; i < 5; ++i) low_step.step(0.1f, forward);
    assert(low_step.getPosition().x > 1.5f);
    assert(approxEqual(low_step.getPosition().z, 0.3f, 1e-3f));

    // A step above the limit remains a blocking obstacle.
    HybridWorldCharacterController high_step;
    high_step.reset({0.f, 0.f, 0.f}, 0.f);
    high_step.setGroundZ(0.f);
    high_step.setColliders({{{1.f, -1.f, 0.f}, {1.5f, 1.f, 0.8f}, false}});
    for (int i = 0; i < 10; ++i) high_step.step(0.1f, forward);
    assert(high_step.getPosition().x <= 0.651f);
    assert(approxEqual(high_step.getPosition().z, 0.f));

    // A diagonal approach to a finite wall must stop normal penetration but
    // continue moving along the wall face instead of freezing at the corner.
    HybridWorldCharacterController slide;
    slide.reset({0.f, 0.f, 0.f}, 0.f);
    slide.setGroundZ(0.f);
    slide.setColliders({{{1.f, -2.f, 0.f}, {1.3f, 0.2f, 3.f}, false}});
    MovementInputState diagonal;
    diagonal.forward = true;
    diagonal.strafe_right = true;
    for (int i = 0; i < 20; ++i) slide.step(0.05f, diagonal);
    assert(slide.getPosition().x <= 0.651f);
    assert(slide.getPosition().y < -1.0f);
}


static void testCeilingCollisionAndFallingOffEdge()
{
    HybridWorldCharacterController under_ceiling;
    under_ceiling.reset({0.f, 0.f, 0.f}, 0.f);
    under_ceiling.setGroundZ(0.f);
    // Ceiling underside at 2.0 m; avatar height is 1.8 m.
    under_ceiling.setColliders({{{-2.f, -2.f, 2.f}, {2.f, 2.f, 2.2f}, false}});
    MovementInputState jump;
    jump.jump = true;
    under_ceiling.step(0.1f, jump);
    assert(under_ceiling.getPosition().z <= 0.201f);
    assert(approxEqual(under_ceiling.getVelocity().z, 0.f));

    HybridWorldCharacterController ledge;
    ledge.reset({0.f, 0.f, 1.f}, 0.f);
    ledge.setGroundZ(0.f);
    // A raised platform ends at x=0.5; after leaving it the controller must fall.
    ledge.setColliders({{{-2.f, -2.f, 0.f}, {0.5f, 2.f, 1.f}, false}});
    MovementInputState forward;
    forward.forward = true;
    ledge.step(0.1f, forward);
    ledge.step(0.1f, forward);
    ledge.step(0.1f, forward);
    assert(ledge.getPosition().x > 0.85f);
    assert(!ledge.isGrounded());
    forward.forward = false;
    bool saw_land = false;
    for (int i = 0; i < 20; ++i)
    {
        ledge.step(0.05f, forward);
        saw_land = saw_land || ledge.getMotionState() == MotionState::Land;
    }
    assert(ledge.isGrounded());
    assert(approxEqual(ledge.getPosition().z, 0.f, 1e-3f));
    assert(saw_land);
}


static void testHighSpeedFallSweepsIntermediatePlatform()
{
    HybridWorldCharacterController falling;
    falling.reset({0.f, 0.f, 100.f}, 0.f);
    falling.setGroundZ(0.f);
    // A raised platform sits well above the default ground. A fast fall must
    // land on it even when one fixed tick moves farther than max step height.
    falling.setColliders({{{-2.f, -2.f, 5.f}, {2.f, 2.f, 5.2f}, false}});

    MovementInputState no_input;
    falling.step(1.f / 60.f, no_input); // First tick recognizes the elevated spawn as airborne.
    assert(!falling.isGrounded());
    for (int i = 0; i < 240 && !falling.isGrounded(); ++i)
        falling.step(1.f / 60.f, no_input);

    assert(falling.isGrounded());
    assert(approxEqual(falling.getPosition().z, 5.f, 1e-3f));
    assert(approxEqual(falling.getVelocity().z, 0.f));
}

static void testGroundSurfaceQueryReturnsNormalAndIdentity()
{
    HybridWorldCharacterController terrain;
    HeightField field;
    field.width = 2;
    field.height = 2;
    field.cell_size = 1.0f;
    field.samples = {0.0f, 1.0f, 0.0f, 1.0f};
    terrain.setHeightField(field);
    terrain.setGroundZ(-10.0f);

    const GroundSurfaceSample terrain_hit = terrain.queryGroundSurface({0.5f, 0.5f, 2.0f});
    assert(terrain_hit.type == GroundSurfaceType::HeightField);
    assert(terrain_hit.surface_id == 1);
    assert(approxEqual(terrain_hit.height, 0.5f));
    assert(terrain_hit.walkable);
    assert(terrain_hit.normal.x < 0.0f);
    assert(approxEqual(terrain_hit.normal.z, 1.0f / std::sqrt(2.0f), 1e-3f));

    HybridWorldCharacterController ramp;
    ramp.setGroundZ(-10.0f);
    ramp.setColliders({{{0.f, -1.f, 0.f}, {2.f, 1.f, 1.f}, true}});
    const GroundSurfaceSample ramp_hit = ramp.queryGroundSurface({1.f, 0.f, 2.f});
    assert(ramp_hit.type == GroundSurfaceType::Ramp);
    assert(ramp_hit.surface_id == 2);
    assert(approxEqual(ramp_hit.height, 0.5f));
    assert(ramp_hit.walkable);
    assert(ramp_hit.normal.x < 0.0f && ramp_hit.normal.z > 0.0f);
}

static void testGroundSurfaceSelectionAcrossMultipleFloors()
{
    HybridWorldCharacterController building;
    building.setGroundZ(0.0f);
    // Three stacked floors, including a basement below the default ground datum.
    building.setColliders({
        {{-3.f, -3.f, 6.f}, {3.f, 3.f, 6.2f}, false},
        {{-3.f, -3.f, 3.f}, {3.f, 3.f, 3.2f}, false},
        {{-3.f, -3.f, -3.2f}, {3.f, 3.f, -3.f}, false}
    });

    const auto upper = building.queryGroundSurface({0.f, 0.f, 8.f}, 8.f);
    assert(upper.type == GroundSurfaceType::Collider);
    assert(upper.surface_id == 2);
    assert(approxEqual(upper.height, 6.f));

    const auto middle = building.queryGroundSurface({0.f, 0.f, 5.f}, 5.f);
    assert(middle.type == GroundSurfaceType::Collider);
    assert(middle.surface_id == 3);
    assert(approxEqual(middle.height, 3.f));

    const auto basement = building.queryGroundSurface({0.f, 0.f, -2.f}, -2.f);
    assert(basement.type == GroundSurfaceType::Collider);
    assert(basement.surface_id == 4);
    assert(approxEqual(basement.height, -3.f));

    // No candidate below the requested ceiling must be reported as a miss,
    // rather than silently snapping to the default plane above the character.
    const auto below_ground = building.queryGroundSurface({0.f, 0.f, -4.f}, -4.f);
    assert(!below_ground.hit);
    const auto invalid_query = building.queryGroundSurface(
        {0.f, 0.f, std::numeric_limits<float>::quiet_NaN()}, 10.f);
    assert(!invalid_query.hit);
}

static void testFallingChoosesTheFloorActuallyCrossed()
{
    const std::vector<AABBCollider> floors{
        {{-3.f, -3.f, 6.f}, {3.f, 3.f, 6.2f}, false},
        {{-3.f, -3.f, 3.f}, {3.f, 3.f, 3.2f}, false},
        {{-3.f, -3.f, -3.2f}, {3.f, 3.f, -3.f}, false}
    };
    const auto fall_to_floor = [&floors](float spawn_z, float expected_z) {
        HybridWorldCharacterController character;
        character.setGroundZ(0.0f);
        character.setColliders(floors);
        character.reset({0.f, 0.f, spawn_z});
        MovementInputState no_input;
        for (int i = 0; i < 240 && (!character.isGrounded() || i == 0); ++i)
            character.step(1.f / 60.f, no_input);
        assert(character.isGrounded());
        assert(approxEqual(character.getPosition().z, expected_z, 1e-3f));
    };

    fall_to_floor(8.f, 6.f);    // Upper storey
    fall_to_floor(5.f, 3.f);    // Middle storey
    fall_to_floor(-2.f, -3.f);  // Basement below the outdoor ground datum
}

static void testGroundedMovementFollowsRampAndSteps()
{
    MovementInputState forward;
    forward.forward = true;

    HybridWorldCharacterController ramp;
    ramp.reset({0.f, 0.f, 0.f}, 0.f);
    ramp.setGroundZ(-2.f);
    ramp.setColliders({{{0.f, -1.f, 0.f}, {2.f, 1.f, 1.f}, true}});
    for (int i = 0; i < 6; ++i)
        ramp.step(1.f / 60.f, forward);
    assert(ramp.getPosition().x > 0.3f);
    assert(ramp.getPosition().z > 0.1f);
    assert(ramp.isGrounded());

    HybridWorldCharacterController descending;
    descending.reset({1.5f, 0.f, 0.75f}, 0.f);
    descending.setGroundZ(-2.f);
    descending.setColliders({{{0.f, -1.f, 0.f}, {2.f, 1.f, 1.f}, true}});
    forward.forward = false;
    forward.backward = true;
    for (int i = 0; i < 6; ++i)
        descending.step(1.f / 60.f, forward);
    assert(descending.getPosition().x < 1.5f);
    assert(descending.getPosition().z < 0.75f);
    assert(descending.isGrounded());

    HybridWorldCharacterController blocked_step;
    blocked_step.reset({0.f, 0.f, 0.f}, 0.f);
    blocked_step.setGroundZ(0.f);
    blocked_step.setColliders({
        {{1.f, -1.f, 0.f}, {1.5f, 1.f, 0.3f}, false},
        {{0.7f, -1.f, 1.0f}, {1.8f, 1.f, 2.5f}, false}
    });
    forward.forward = true;
    forward.backward = false;
    for (int i = 0; i < 12; ++i)
        blocked_step.step(1.f / 60.f, forward);
    assert(blocked_step.getPosition().x < 0.651f);
    assert(approxEqual(blocked_step.getPosition().z, 0.f));
}

static void testCollisionGeometryRejectsInvalidInput()
{
    HybridWorldCharacterController controller;
    controller.setGroundZ(0.f);
    controller.setColliders({
        {{-1.f, -1.f, 1.f}, {1.f, 1.f, 1.2f}, false},
        {{2.f, -1.f, 0.f}, {1.f, 1.f, 1.f}, false}, // Inverted X bounds
        {{-1.f, -1.f, 0.f}, {1.f, 1.f, std::numeric_limits<float>::infinity()}, false},
        {{-1.f, -1.f, 0.f}, {1.f, 1.f, 1.f}, true} // Valid ramp
    });
    const auto floor = controller.queryGroundSurface({0.f, 0.f, 2.f});
    assert(floor.hit);
    assert(floor.type == GroundSurfaceType::Collider);
    assert(floor.surface_id == 2); // Invalid middle collider was discarded.

    HeightField invalid;
    invalid.width = 2;
    invalid.height = 2;
    invalid.cell_size = 1.f;
    invalid.samples = {0.f, 1.f, 0.f, std::numeric_limits<float>::quiet_NaN()};
    controller.setHeightField(invalid);
    const auto no_heightfield = controller.queryGroundSurface({0.5f, 0.5f, 2.f});
    assert(no_heightfield.type == GroundSurfaceType::Collider);

    controller.reset({std::numeric_limits<float>::quiet_NaN(), 0.f, 0.f});
    assert(approxEqual(controller.getPosition().x, 0.f));
    assert(approxEqual(controller.getPosition().y, 0.f));
    assert(approxEqual(controller.getPosition().z, 0.f));
}

static void testFixedStepFrameRateIndependence()
{
    HybridWorldCharacterController sixty_hz;
    HybridWorldCharacterController thirty_hz;
    sixty_hz.reset({0.f, 0.f, 0.f}, 0.f);
    thirty_hz.reset({0.f, 0.f, 0.f}, 0.f);
    sixty_hz.setGroundZ(0.f);
    thirty_hz.setGroundZ(0.f);

    MovementInputState forward;
    forward.forward = true;
    for (int i = 0; i < 60; ++i) sixty_hz.step(1.f / 60.f, forward);
    for (int i = 0; i < 30; ++i) thirty_hz.step(1.f / 30.f, forward);

    assert(approxEqual(sixty_hz.getPosition().x, thirty_hz.getPosition().x, 1e-3f));
    assert(approxEqual(sixty_hz.getPosition().y, thirty_hz.getPosition().y, 1e-3f));
    assert(approxEqual(sixty_hz.getPosition().z, thirty_hz.getPosition().z, 1e-3f));

    // Invalid and zero frame deltas must not poison the accumulator.
    const auto before = sixty_hz.getPosition();
    sixty_hz.step(0.f, forward);
    sixty_hz.step(std::numeric_limits<float>::quiet_NaN(), forward);
    assert(approxEqual(sixty_hz.getPosition().x, before.x));
    assert(approxEqual(sixty_hz.getPosition().y, before.y));
}

static void testM3StrafeTurnAndDiagonalSpeed()
{
    HybridWorldCharacterController cc;
    cc.reset({0.f, 0.f, 0.f}, 0.f);
    cc.setGroundZ(0.f);

    MovementInputState strafe;
    strafe.strafe_right = true;
    for (int i = 0; i < 10; ++i) cc.step(0.1f, strafe);
    assert(std::abs(cc.getPosition().x) < 1e-3f);
    assert(cc.getPosition().y < -3.4f);
    assert(approxEqual(cc.getYaw(), 0.f));

    cc.reset({0.f, 0.f, 0.f}, 0.f);
    MovementInputState turn;
    turn.turn_left = true;
    for (int i = 0; i < 10; ++i) cc.step(0.1f, turn);
    assert(cc.getYaw() > 2.0f);
    assert(approxEqual(cc.getPosition().x, 0.f));
    assert(approxEqual(cc.getPosition().y, 0.f));

    cc.reset({0.f, 0.f, 0.f}, 0.f);
    MovementInputState diagonal;
    diagonal.forward = true;
    diagonal.strafe_right = true;
    for (int i = 0; i < 10; ++i) cc.step(0.1f, diagonal);
    const float travelled = cc.getPosition().length();
    // Diagonal movement is normalized to the same 3.5 m/s walk speed.
    assert(travelled > 3.45f && travelled < 3.55f);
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


static void testHybridWorldCameraRig()
{
    HybridWorldCameraRig camera;
    HybridTransform avatar{{10.f, 20.f, 3.f}, HWQuat::fromYaw(0.0f)};
    auto pose = camera.buildPose(avatar);
    assert(approxEqual(pose.focus.x, 10.f));
    assert(approxEqual(pose.focus.y, 20.f));
    assert(approxEqual(pose.focus.z, 4.55f));
    assert(pose.position.x < pose.focus.x);
    assert(approxEqual(pose.distance, 4.f));

    camera.orbit(1.57079632679f, 0.2f);
    pose = camera.buildPose(avatar);
    assert(approxEqual(pose.yaw, 1.57079632679f, 1e-3f));
    assert(pose.position.y < pose.focus.y);
    assert(pose.pitch > 0.28f);

    camera.setCollisionDistance(1.0f);
    pose = camera.buildPose(avatar);
    assert(approxEqual(pose.distance, 1.0f));
    assert(approxEqual((pose.position - pose.focus).length(), 1.0f, 1e-3f));

    camera.zoom(-50.f);
    assert(approxEqual(camera.getDesiredDistance(), 1.25f));
    camera.zoom(500.f);
    assert(approxEqual(camera.getDesiredDistance(), 12.f));

    camera.setMode(HybridWorldCameraMode::FirstPerson);
    pose = camera.buildPose(avatar);
    assert(approxEqual(pose.distance, 0.f));
    assert(approxEqual(pose.position.x, pose.focus.x - std::cos(pose.yaw) * std::cos(pose.pitch), 1e-3f));
    assert(approxEqual(pose.position.y, pose.focus.y - std::sin(pose.yaw) * std::cos(pose.pitch), 1e-3f));
    assert(approxEqual(pose.position.z, pose.focus.z - std::sin(pose.pitch), 1e-3f));

    camera.setMode(HybridWorldCameraMode::ThirdPerson);
    camera.setCollisionDistance(std::numeric_limits<float>::quiet_NaN());
    pose = camera.buildPose(avatar);
    assert(approxEqual(pose.distance, 0.f));
}


static void testCameraHeadingIndependentOfBody()
{
    HybridWorldCameraRig camera;
    camera.reset(0.75f);
    HybridTransform avatar{{0.f, 0.f, 0.f}, HWQuat::fromYaw(0.f)};
    const float initial_view = camera.getViewYaw(avatar);
    avatar.rotation = HWQuat::fromYaw(1.2f);
    assert(std::abs(camera.getViewYaw(avatar) - initial_view) < 1e-4f);
    camera.orbit(0.2f, 0.f);
    assert(std::abs(camera.getViewYaw(avatar) - 0.95f) < 1e-4f);
}

static void testCameraRelativeMovementHeading()
{
    HybridWorldCharacterController character;
    character.reset({0.f, 0.f, 0.f}, 0.f);
    character.setMovementHeading(1.57079632679f);
    MovementInputState input;
    input.forward = true;
    character.step(0.1f, input);
    const auto pose = character.getTransform();
    assert(character.getPosition().y > character.getPosition().x);
    assert(pose.rotation.z > 0.0f);
}

static void testCameraModeAndOrbitLimits()
{
    HybridWorldCameraRig camera;
    camera.orbit(0.5f, 100.f);
    HybridTransform avatar{{0.f, 0.f, 0.f}, HWQuat::fromYaw(0.f)};
    auto pose = camera.buildPose(avatar);
    assert(pose.pitch <= 1.15f);
    camera.orbit(0.f, -200.f);
    pose = camera.buildPose(avatar);
    assert(pose.pitch >= -1.15f);
    camera.setMode(HybridWorldCameraMode::FirstPerson);
    assert(camera.getEffectiveDistance() == 0.f);
    camera.setMode(HybridWorldCameraMode::ThirdPerson);
    assert(camera.getEffectiveDistance() >= 0.f);
}


static void testInRealmObjectMaterialValidationAndAssignment()
{
    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, error));

    const std::string object_id = "12345678-1234-4234-8234-123456789abc";
    HybridWorldObjectTransform transform;
    transform.position = {1.f, 2.f, 3.f};
    assert(scene.createPrimitive(object_id, HybridWorldPrimitiveShape::Sphere, transform, error));

    const HybridWorldObject* object = scene.findObject(object_id);
    assert(object != nullptr);
    assert(object->revision == 1);

    HybridWorldMaterial material;
    material.base_color[0] = 0.2f;
    material.base_color[1] = 0.4f;
    material.base_color[2] = 0.8f;
    material.base_color[3] = 0.75f;
    material.metallic_factor = 0.6f;
    material.roughness_factor = 0.25f;
    material.alpha_mode = HybridWorldAlphaMode::Blend;
    material.alpha_cutoff = 0.35f;
    assert(isValidHybridWorldMaterial(material));
    assert(scene.setObjectMaterial(object_id, material));

    object = scene.findObject(object_id);
    assert(object != nullptr);
    assert(object->revision == 2);
    assert(approxEqual(object->material.base_color[2], 0.8f));
    assert(approxEqual(object->material.metallic_factor, 0.6f));
    assert(object->material.alpha_mode == HybridWorldAlphaMode::Blend);

    HybridWorldMaterial invalid = material;
    invalid.metallic_factor = 1.01f;
    assert(!isValidHybridWorldMaterial(invalid));
    assert(!scene.setObjectMaterial(object_id, invalid));
    assert(scene.findObject(object_id)->revision == 2);

    invalid = material;
    invalid.base_color[3] = std::numeric_limits<float>::quiet_NaN();
    assert(!isValidHybridWorldMaterial(invalid));

    invalid = material;
    invalid.base_color_texture_uri = "file:///etc/passwd";
    assert(!isValidHybridWorldMaterial(invalid));
    invalid.base_color_texture_uri = "javascript:alert(1)";
    assert(!isValidHybridWorldMaterial(invalid));
    invalid.base_color_texture_uri = "otherlife://assets/texture/abc";
    assert(!isValidHybridWorldMaterial(invalid));
    invalid.base_color_texture_uri = "inrealm://assets/texture/abc";
    assert(isValidHybridWorldMaterial(invalid));
    invalid.base_color_texture_uri = "https://assets.example.test/texture/abc";
    assert(isValidHybridWorldMaterial(invalid));

    scene.unloadScene();
}

static void testPrimitiveTriangleRayPickingMatchesRenderedShape()
{
    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, error));

    HybridWorldObjectTransform transform;
    const std::string sphere_id = "22345678-1234-4234-8234-123456789abc";
    assert(scene.createPrimitive(sphere_id, HybridWorldPrimitiveShape::Sphere, transform, error));

    HybridWorldRay ray;
    ray.origin = {0.f, 0.f, 2.f};
    ray.direction = {0.f, 0.f, -1.f};
    HybridWorldRayHit hit;
    assert(scene.raycast(ray, hit));
    assert(hit.object_id == sphere_id);
    assert(approxEqual(hit.world_position.z, 0.5f, 0.03f));

    // This ray passes through the old unit-box proxy's corner but misses the sphere.
    ray.origin = {0.49f, 0.49f, 2.f};
    assert(!scene.raycast(ray, hit));

    // The same geometry path is used for torus picking: its central hole is empty.
    assert(scene.removeObject(sphere_id));
    const std::string torus_id = "32345678-1234-4234-8234-123456789abc";
    assert(scene.createPrimitive(torus_id, HybridWorldPrimitiveShape::Torus, transform, error));
    ray.origin = {0.f, 0.f, 2.f};
    assert(!scene.raycast(ray, hit));
    ray.origin = {0.34f, 0.f, 2.f};
    assert(scene.raycast(ray, hit));
    assert(hit.object_id == torus_id);

    scene.unloadScene();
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

static void testCompleteEntityPayloadValidation()
{
    HybridWorldObject object;
    object.id = "12345678-1234-4234-a234-123456789abc";
    object.kind = HybridWorldObjectKind::Primitive;
    object.transform.rotation = HWQuat::fromYaw(0.f);
    object.revision = 1;
    assert(isValidHybridWorldObject(object));

    HybridWorldObject gltf = object;
    gltf.kind = HybridWorldObjectKind::GltfInstance;
    gltf.asset_uri = "inrealm://assets/chair.glb";
    assert(isValidHybridWorldObject(gltf));

    // Authoritative snapshots/events must enforce the same URI policy as local creation.
    gltf.asset_uri = "file:///private/asset.glb";
    assert(!isValidHybridWorldObject(gltf));
    gltf.asset_uri = "https://assets.example/chair.glb";
    gltf.material.base_color_texture_uri = "javascript:alert(1)";
    assert(!isValidHybridWorldObject(gltf));

    HybridWorldObject malformed = object;
    malformed.kind = static_cast<HybridWorldObjectKind>(255);
    assert(!isValidHybridWorldObject(malformed));
    malformed = object;
    malformed.primitive_shape = static_cast<HybridWorldPrimitiveShape>(255);
    assert(!isValidHybridWorldObject(malformed));
    malformed = object;
    malformed.asset_uri = "inrealm://assets/not-a-primitive.glb";
    assert(!isValidHybridWorldObject(malformed));

    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, error));
    HybridWorldObject trusted = object;
    assert(scene.upsertEntity(trusted));
    const std::size_t original_count = scene.getObjects().size();

    assert(!scene.upsertEntity(gltf));
    assert(scene.getObjects().size() == original_count);
    assert(scene.findObject(trusted.id) != nullptr);

    assert(!scene.replaceEntitySnapshot({gltf}));
    assert(scene.getObjects().size() == original_count);
    assert(scene.findObject(trusted.id) != nullptr);
    scene.unloadScene();
}

static void testGltfEntityIsNotPickedAsPrimitiveProxy()
{
    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, error));

    HybridWorldObject entity;
    entity.id = "32345678-1234-4234-a234-123456789abc";
    entity.kind = HybridWorldObjectKind::GltfInstance;
    entity.asset_uri = "inrealm://assets/placeholder.glb";
    entity.transform.position = {100.f, 0.f, 0.f};
    entity.transform.rotation = HWQuat::fromYaw(0.f);
    entity.transform.scale = {2.f, 2.f, 2.f};
    entity.revision = 1;
    assert(scene.upsertEntity(entity));

    // This ray crosses the entity's old default-Box proxy, but there is no
    // loaded instance geometry to hit. It must not select a fabricated box.
    HybridWorldRay ray;
    ray.origin = {100.f, 0.f, 10.f};
    ray.direction = {0.f, 0.f, -1.f};
    HybridWorldRayHit hit;
    assert(!scene.raycast(ray, hit, 20.f));
    assert(hit.object_id.empty());
}

static void testAuthoritativeEntityRevisionOrdering()
{
    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, error));

    HybridWorldObject entity;
    entity.id = "12345678-1234-4234-a234-123456789abc";
    entity.kind = HybridWorldObjectKind::Primitive;
    entity.primitive_shape = HybridWorldPrimitiveShape::Box;
    entity.transform.position = {1.f, 2.f, 3.f};
    entity.transform.rotation = HWQuat::fromYaw(0.25f);
    entity.transform.scale = {1.f, 1.f, 1.f};
    entity.revision = 1;
    assert(scene.upsertEntity(entity));
    assert(scene.getObjects().size() == 1);
    assert(scene.findObject(entity.id) != nullptr);
    assert(approxEqual(scene.findObject(entity.id)->transform.position.x, 1.f));

    HybridWorldObject updated = entity;
    updated.transform.position = {5.f, 6.f, 7.f};
    updated.revision = 2;
    assert(scene.upsertEntity(updated));
    assert(approxEqual(scene.findObject(entity.id)->transform.position.x, 5.f));

    // A delayed list snapshot/event cannot roll a newer edit backward.
    assert(scene.upsertEntity(entity));
    assert(approxEqual(scene.findObject(entity.id)->transform.position.x, 5.f));

    // A stale delete is ignored, but the matching/newer delete is applied.
    assert(scene.applyEntityDeletion(entity.id, 1));
    assert(scene.findObject(entity.id) != nullptr);
    assert(scene.applyEntityDeletion(entity.id, 2));
    assert(scene.findObject(entity.id) == nullptr);
}

static void testAuthoritativeEntitySnapshotReplacement()
{
    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, error));

    HybridWorldObject first;
    first.id = "12345678-1234-4234-a234-123456789abc";
    first.kind = HybridWorldObjectKind::Primitive;
    first.transform.rotation = HWQuat::fromYaw(0.f);
    first.revision = 1;

    HybridWorldObject second = first;
    second.id = "22345678-1234-4234-a234-123456789abc";

    assert(scene.replaceEntitySnapshot({first, second}));
    assert(scene.getObjects().size() == 2);
    assert(scene.selectObject(first.id));

    // A reconnect snapshot is a complete set, not a patch: deleted server
    // entities must disappear locally even if their delete event was missed.
    assert(scene.replaceEntitySnapshot({second}));
    assert(scene.getObjects().size() == 1);
    assert(scene.findObject(first.id) == nullptr);
    assert(scene.findObject(second.id) != nullptr);
    assert(scene.getSelectedObjectId().empty());

    // A malformed/duplicate snapshot is rejected atomically.
    HybridWorldObject invalid = second;
    invalid.revision = 0;
    assert(!scene.replaceEntitySnapshot({invalid}));
    assert(scene.getObjects().size() == 1);
    assert(scene.findObject(second.id) != nullptr);
    assert(!scene.replaceEntitySnapshot({second, second}));
    assert(scene.getObjects().size() == 1);
}

static void testRemoteAvatarProxyLifecycle()
{
    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene(HYBRIDWORLD_TEST_GLTF_PATH, true, error));
    const std::string remote_session = "12345678-1234-4234-a234-123456789abc";
    HybridTransform pose{{4.f, 2.f, 0.f}, HWQuat::fromYaw(0.5f)};
    assert(scene.updateRemoteAvatarProxy(remote_session, pose, MotionState::Walk, true));
    assert(scene.remoteAvatarProxyCount() == 1);
    // Remote proxies are render-only: they never enter the editable object registry.
    assert(scene.getObjects().empty());
    pose.position = {8.f, 3.f, 1.f};
    assert(scene.updateRemoteAvatarProxy(remote_session, pose, MotionState::Fly, false));
    assert(scene.remoteAvatarProxyCount() == 1);
    assert(scene.removeRemoteAvatarProxy(remote_session));
    assert(scene.remoteAvatarProxyCount() == 0);
    assert(!scene.removeRemoteAvatarProxy(remote_session));
}

static void testStandaloneAvatarPresentationDoesNotRequireSLPresence()
{
    AvatarWorldState avatar;
    avatar.avatar_id = "standalone-user";
    avatar.use_world_transform = true;
    avatar.sl_presence_valid = false;
    avatar.sl_transform.position = {-100.f, -100.f, -100.f};
    avatar.presentation_transform.position = {12.f, 7.f, 2.f};

    const HybridTransform effective = HybridWorldPresentationAdapter::resolveEffectivePose(avatar);
    assert(approxEqual(effective.position.x, 12.f));
    assert(approxEqual(effective.position.y, 7.f));
    assert(approxEqual(effective.position.z, 2.f));

    HybridWorldState state;
    assert(state.beginEnter());
    assert(state.completeEnter());
    state.setWorldPose(avatar.avatar_id, avatar.presentation_transform, true);
    assert(HybridWorldPresentationAdapter::shouldBypassSLAnchorCulling(true, state, avatar.avatar_id));
    assert(!HybridWorldPresentationAdapter::shouldBypassSLAnchorCulling(false, state, avatar.avatar_id));
}

static void testAvatarDescriptorSeparatesIdentityAppearanceAndPose()
{
    HybridWorldAvatarDescriptor descriptor;
    descriptor.avatar_id = "inrealm-user-1";
    descriptor.identity_provider = "secondlife-link";
    descriptor.identity_subject = "opaque-linked-subject";
    descriptor.display_name = "Resident";
    AvatarAppearanceAssetRef appearance;
    appearance.provider = "authorized-local-cache";
    appearance.asset_ref = "opaque-appearance-ref";
    appearance.version = "1";
    appearance.content_sha256 = std::string(64, 'a');
    appearance.media_type = "application/vnd.inrealm.avatar-appearance";
    appearance.authorization_scope = "avatar.appearance.read";
    descriptor.appearance_assets.push_back(appearance);

    assert(descriptor.schema_version == 1);
    assert(descriptor.avatar_id == "inrealm-user-1");
    assert(descriptor.appearance_assets.size() == 1);
    assert(descriptor.appearance_assets.front().asset_ref == "opaque-appearance-ref");
    AvatarWorldState pose;
    pose.avatar_id = descriptor.avatar_id;
    pose.world_transform.position = {4.f, 5.f, 6.f};
    assert(approxEqual(pose.world_transform.position.x, 4.f));
}

int main()
{
    testStandaloneAvatarPresentationDoesNotRequireSLPresence();
    testAvatarDescriptorSeparatesIdentityAppearanceAndPose();
    testCompleteEntityPayloadValidation();
    testGltfEntityIsNotPickedAsPrimitiveProxy();
    testAuthoritativeEntityRevisionOrdering();
    testAuthoritativeEntitySnapshotReplacement();
    testRemoteAvatarProxyLifecycle();
    testAuthenticatedRuntimeSessionState();
    testInRealmObjectMaterialValidationAndAssignment();
    testPrimitiveTriangleRayPickingMatchesRenderedShape();
    testM0RayFrameConversion();
    testCameraModeAndOrbitLimits();
    testCameraHeadingIndependentOfBody();
    testCameraRelativeMovementHeading();
    testHybridWorldCameraRig();
    testM1StateMachineAndSceneLifecycle();
    testM1ObjectOwnershipFilterAndCoordinateConversion();
    testM2DualCoordinateIsolation();
    testExplicitEntryCoordinateContract();
    testM3InputRoutingAndCharacterController();
    testM3StrafeTurnAndDiagonalSpeed();
    testGroundSurfaceQueryReturnsNormalAndIdentity();
    testGroundSurfaceSelectionAcrossMultipleFloors();
    testFallingChoosesTheFloorActuallyCrossed();
    testGroundedMovementFollowsRampAndSteps();
    testCollisionGeometryRejectsInvalidInput();
    testFixedStepFrameRateIndependence();
    testHighSpeedFallSweepsIntermediatePlatform();
    testStepHeightAndWallSliding();
    testCeilingCollisionAndFallingOffEdge();
    testM4SyncProtocol();
    testRepeatedEnterExitStress();
    testPluggableBackendReplacement();
    testRemoteSequenceMonotonicityAndProviderSwapWhileActive();
    std::cout << "ALL HYBRIDWORLD STANDALONE TESTS PASSED" << std::endl;
    return 0;
}
