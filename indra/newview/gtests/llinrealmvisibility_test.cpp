/**
 * @file llinrealmvisibility_test.cpp
 * @brief InRealm Viewer integration.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer integration for the Second Life Viewer.
 * Copyright (C) 2026, InRealm contributors.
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
 * $/LicenseInfo$
 */

#include "llinrealmvisibility.h"
#include "llinrealmstate.h"
#include "llinrealmsessionowner.h"
#include "llsd.h"

#include <gtest/gtest.h>

namespace
{
    InRealm::VisibilityConfig rectangleConfig()
    {
        InRealm::VisibilityConfig config;
        config.enabled = true;
        config.parcel_footprint = {
            { 10.0, 10.0 }, { 20.0, 10.0 },
            { 20.0, 20.0 }, { 10.0, 20.0 }
        };
        config.reference_plane_z = 100.0;
        config.min_height_below = 30.0;
        config.max_height_above = 80.0;
        return config;
    }
}

TEST(InRealmVisibility, KeepsBoundsInsideParcelAndHeightRange)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    EXPECT_TRUE(policy.isValid());
    EXPECT_TRUE(policy.isObjectVisible({ 12.0, 12.0, 90.0, 14.0, 14.0, 110.0 }));
}

TEST(InRealmVisibility, HidesBoundsOutsideParcel)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    EXPECT_FALSE(policy.isObjectVisible({ 30.0, 30.0, 90.0, 32.0, 32.0, 110.0 }));
}

TEST(InRealmVisibility, HidesBoundsOutsideVerticalEnvelope)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    EXPECT_FALSE(policy.isObjectVisible({ 12.0, 12.0, 181.0, 14.0, 14.0, 190.0 }));
    EXPECT_FALSE(policy.isObjectVisible({ 12.0, 12.0, 60.0, 14.0, 14.0, 69.0 }));
}

TEST(InRealmVisibility, KeepsObjectsStraddlingParcelBoundary)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    EXPECT_TRUE(policy.isObjectVisible({ 19.0, 12.0, 90.0, 21.0, 14.0, 110.0 }));
}

TEST(InRealmVisibility, KeepsObjectsStraddlingHeightBoundary)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    EXPECT_TRUE(policy.isObjectVisible({ 12.0, 12.0, 179.0, 14.0, 14.0, 183.0 }));
}

TEST(InRealmVisibility, AlwaysKeepsLocalAvatar)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    EXPECT_TRUE(policy.isAvatarVisible({ 100.0, 100.0 }, 500.0, true));
    EXPECT_FALSE(policy.isAvatarVisible({ 100.0, 100.0 }, 500.0, false));
}

TEST(InRealmVisibility, AppliesBoundaryToleranceInMetres)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.tolerance = 0.01;
    InRealm::VisibilityPolicy policy(config);

    // The avatar is 5 mm outside a 10 m parcel edge. The tolerance is a
    // distance, not a raw cross-product area threshold.
    EXPECT_TRUE(policy.isAvatarVisible({ 9.995, 15.0 }, 100.0, false));
    EXPECT_FALSE(policy.isAvatarVisible({ 9.98, 15.0 }, 100.0, false));
}

TEST(InRealmVisibility, BoundaryToleranceIsIndependentOfEdgeLength)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.parcel_footprint = {
        { 0.0, 0.0 }, { 1000.0, 0.0 },
        { 1000.0, 1000.0 }, { 0.0, 1000.0 }
    };
    config.tolerance = 0.01;
    InRealm::VisibilityPolicy policy(config);

    EXPECT_TRUE(policy.isAvatarVisible({ 500.0, -0.005 }, 100.0, false));
    EXPECT_FALSE(policy.isAvatarVisible({ 500.0, -0.02 }, 100.0, false));
}

TEST(InRealmVisibility, ObjectBoundsApplyBoundaryToleranceOnlyOnce)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.tolerance = 0.01;
    InRealm::VisibilityPolicy policy(config);

    // The nearest AABB edge is 15 mm outside the parcel. A 10 mm
    // tolerance must not become 20 mm through double expansion.
    EXPECT_FALSE(policy.isObjectVisible(
        { 9.975, 12.0, 90.0, 9.985, 14.0, 110.0 }));

    // At 5 mm outside, the same AABB remains within the configured tolerance.
    EXPECT_TRUE(policy.isObjectVisible(
        { 9.985, 12.0, 90.0, 9.995, 14.0, 110.0 }));
}

TEST(InRealmVisibility, ObjectBoundsUseEuclideanToleranceAtParcelCorners)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.tolerance = 0.01;
    InRealm::VisibilityPolicy policy(config);

    // The nearest parcel corner is about 11.3 mm away (8 mm on each axis).
    // Axis-by-axis expansion would incorrectly accept this with a 10 mm limit.
    EXPECT_FALSE(policy.isObjectVisible(
        { 9.990, 9.990, 90.0, 9.992, 9.992, 110.0 }));
}

TEST(InRealmVisibility, InvalidConfigurationFailsOpen)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.parcel_footprint.clear();
    InRealm::VisibilityPolicy policy(config);
    EXPECT_FALSE(policy.isValid());
    EXPECT_TRUE(policy.isObjectVisible({ 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
    EXPECT_TRUE(policy.isAvatarVisible({ 100.0, 100.0 }, 500.0, false));
}

TEST(InRealmVisibility, DisabledPolicyDoesNotFilter)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.enabled = false;
    InRealm::VisibilityPolicy policy(config);
    EXPECT_TRUE(policy.isValid());
    EXPECT_FALSE(policy.isEnabled());
    EXPECT_TRUE(policy.isObjectVisible({ 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}

TEST(InRealmVisibility, InvalidBoundsFailOpen)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    EXPECT_TRUE(policy.isObjectVisible({ 5.0, 5.0, 0.0, 1.0, 1.0, 1.0 }));
}


TEST(InRealmVisibility, ActivePolicyCanBeReplacedAndCleared)
{
    InRealm::clearActiveVisibilityConfig();
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    InRealm::setActiveVisibilityConfig(rectangleConfig());
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 12.0, 12.0, 90.0, 14.0, 14.0, 110.0 }));

    InRealm::clearActiveVisibilityConfig();
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}

TEST(InRealmVisibility, ExitClearsActivePolicy)
{
    LLInRealmState state;
    ASSERT_TRUE(state.beginConnect());
    ASSERT_TRUE(state.connectionSucceeded());

    InRealm::setActiveVisibilityConfig(rectangleConfig());
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    ASSERT_TRUE(state.beginExit());
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
    ASSERT_TRUE(state.finishExit());
}

TEST(InRealmVisibility, ConnectionFailureClearsActivePolicy)
{
    LLInRealmState state;
    ASSERT_TRUE(state.beginConnect());
    InRealm::setActiveVisibilityConfig(rectangleConfig());

    ASSERT_TRUE(state.connectionFailed("test failure"));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
    EXPECT_EQ(EInRealmState::FAILED, state.getState());
}

TEST(InRealmVisibility, ActiveSessionFailureClearsPolicyAndRestoresSLWorld)
{
    LLInRealmState state;
    ASSERT_TRUE(state.beginConnect());
    ASSERT_TRUE(state.connectionSucceeded());
    InRealm::setActiveVisibilityConfig(rectangleConfig());

    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    ASSERT_TRUE(state.sessionFailed("scene transport lost"));
    EXPECT_EQ(EInRealmState::FAILED, state.getState());
    EXPECT_EQ("scene transport lost", state.getFailureReason());
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    EXPECT_FALSE(state.sessionFailed("duplicate failure"));
    EXPECT_FALSE(state.beginExit());
    ASSERT_TRUE(state.resetFailure());
    EXPECT_EQ(EInRealmState::DISABLED, state.getState());
}


namespace
{
    LLSD makeVisibilityDescriptor()
    {
        LLSD descriptor = LLSD::emptyMap();
        LLSD visibility = LLSD::emptyMap();
        visibility["enabled"] = true;
        visibility["reference_plane_z"] = 100.0;
        visibility["min_height_below"] = 30.0;
        visibility["max_height_above"] = 80.0;

        LLSD footprint = LLSD::emptyArray();
        const double coordinates[][2] = {
            { 10.0, 10.0 }, { 20.0, 10.0 },
            { 20.0, 20.0 }, { 10.0, 20.0 }
        };
        for (const auto& coordinate : coordinates)
        {
            LLSD point = LLSD::emptyMap();
            point["x"] = coordinate[0];
            point["y"] = coordinate[1];
            footprint.append(point);
        }
        visibility["parcel_footprint"] = footprint;
        descriptor["visibility"] = visibility;
        return descriptor;
    }
}

TEST(InRealmVisibility, SceneDescriptorActivatesValidatedPolicy)
{
    InRealm::clearActiveVisibilityConfig();
    EXPECT_TRUE(InRealm::applyVisibilityConfigFromSceneDescriptor(makeVisibilityDescriptor()));
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 12.0, 12.0, 90.0, 14.0, 14.0, 110.0 }));
}

TEST(InRealmVisibility, InvalidSceneDescriptorClearsPolicyFailOpen)
{
    EXPECT_TRUE(InRealm::applyVisibilityConfigFromSceneDescriptor(makeVisibilityDescriptor()));

    LLSD invalid = LLSD::emptyMap();
    LLSD visibility = LLSD::emptyMap();
    visibility["enabled"] = true;
    visibility["reference_plane_z"] = "not-a-number";
    invalid["visibility"] = visibility;

    EXPECT_FALSE(InRealm::applyVisibilityConfigFromSceneDescriptor(invalid));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}


TEST(InRealmVisibility, SceneDescriptorRequiresActiveSession)
{
    LLInRealmState state;
    const LLSD descriptor = makeVisibilityDescriptor();

    InRealm::clearActiveVisibilityConfig();
    EXPECT_FALSE(state.applySceneDescriptor(descriptor, state.getSceneContextRevision()));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    ASSERT_TRUE(state.beginConnect());
    EXPECT_FALSE(state.applySceneDescriptor(descriptor, state.getSceneContextRevision()));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    ASSERT_TRUE(state.connectionSucceeded());
    ASSERT_TRUE(state.applySceneDescriptor(descriptor, state.getSceneContextRevision()));
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    ASSERT_TRUE(state.beginExit());
    EXPECT_FALSE(state.applySceneDescriptor(descriptor, state.getSceneContextRevision()));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}

TEST(InRealmVisibility, RegionContextInvalidationKeepsSessionActiveAndFailsOpen)
{
    LLInRealmState state;
    ASSERT_TRUE(state.beginConnect());
    ASSERT_TRUE(state.connectionSucceeded());
    ASSERT_TRUE(state.applySceneDescriptor(makeVisibilityDescriptor(), state.getSceneContextRevision()));

    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    // An SL region change invalidates region-local coordinates, but does not
    // imply that the independent InRealm session/transport has disconnected.
    state.invalidateSceneContext();
    EXPECT_EQ(EInRealmState::ACTIVE, state.getState());
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    // A fresh descriptor for the new region can safely reactivate filtering.
    ASSERT_TRUE(state.applySceneDescriptor(makeVisibilityDescriptor(), state.getSceneContextRevision()));
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}

TEST(InRealmVisibility, RejectsStaleSceneDescriptorWithoutReplacingCurrentPolicy)
{
    LLInRealmState state;
    ASSERT_TRUE(state.beginConnect());
    ASSERT_TRUE(state.connectionSucceeded());

    const std::uint64_t old_revision = state.getSceneContextRevision();
    state.invalidateSceneContext();
    const std::uint64_t current_revision = state.getSceneContextRevision();
    ASSERT_NE(old_revision, current_revision);

    // A late response from the previous region must be rejected.
    EXPECT_FALSE(state.applySceneDescriptor(
        makeVisibilityDescriptor(), old_revision));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    // The current region's response activates the new policy.
    ASSERT_TRUE(state.applySceneDescriptor(
        makeVisibilityDescriptor(), current_revision));
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    // An even later stale response must not clear or replace that valid policy.
    EXPECT_FALSE(state.applySceneDescriptor(
        makeVisibilityDescriptor(), old_revision));
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}

TEST(InRealmVisibility, HandlesConcaveParcelNotchWithoutFalseVisibility)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    // U-shaped parcel. The upper middle notch is outside the parcel.
    config.parcel_footprint = {
        { 0.0, 0.0 }, { 10.0, 0.0 }, { 10.0, 10.0 },
        { 7.0, 10.0 }, { 7.0, 3.0 }, { 3.0, 3.0 },
        { 3.0, 10.0 }, { 0.0, 10.0 }
    };
    InRealm::VisibilityPolicy policy(config);
    ASSERT_TRUE(policy.isValid());

    // Entirely inside the empty notch: no rectangle corner, parcel vertex,
    // or polygon edge intersects the object bounds.
    EXPECT_FALSE(policy.isObjectVisible({ 4.0, 5.0, 90.0, 6.0, 7.0, 110.0 }));

    // The left arm remains visible.
    EXPECT_TRUE(policy.isObjectVisible({ 1.0, 5.0, 90.0, 2.0, 7.0, 110.0 }));
}

TEST(InRealmVisibility, KeepsParcelWhollyEnclosedByObjectBoundsVisible)
{
    InRealm::VisibilityPolicy policy(rectangleConfig());
    // No object AABB corner lies inside the parcel, but the parcel polygon
    // itself is enclosed by the object's bounds.
    EXPECT_TRUE(policy.isObjectVisible({ 5.0, 5.0, 90.0, 25.0, 25.0, 110.0 }));
}

TEST(InRealmVisibility, RejectsSelfIntersectingParcelPolygon)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.parcel_footprint = {
        { 0.0, 0.0 }, { 4.0, 4.0 },
        { 0.0, 4.0 }, { 3.0, 0.0 }
    };
    InRealm::VisibilityPolicy policy(config);
    EXPECT_FALSE(policy.isValid());
    EXPECT_TRUE(policy.isObjectVisible({ 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}

TEST(InRealmVisibility, DisabledSceneDescriptorClearsExistingPolicy)
{
    InRealm::setActiveVisibilityConfig(rectangleConfig());
    EXPECT_FALSE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));

    LLSD descriptor = LLSD::emptyMap();
    LLSD visibility = LLSD::emptyMap();
    visibility["enabled"] = false;
    descriptor["visibility"] = visibility;

    EXPECT_TRUE(InRealm::applyVisibilityConfigFromSceneDescriptor(descriptor));
    EXPECT_TRUE(InRealm::isObjectVisibleForActivePolicy(
        { 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}

TEST(InRealmVisibility, DescriptorUsesDefaultToleranceWhenOmitted)
{
    LLSD descriptor = makeVisibilityDescriptor();
    descriptor["visibility"].erase("tolerance");
    EXPECT_TRUE(InRealm::applyVisibilityConfigFromSceneDescriptor(descriptor));
    EXPECT_TRUE(InRealm::isAvatarVisibleForActivePolicy({ 9.995, 15.0 }, 100.0, false));
    EXPECT_FALSE(InRealm::isAvatarVisibleForActivePolicy({ 9.98, 15.0 }, 100.0, false));
}

TEST(InRealmVisibility, RejectsOversizedParcelPolygon)
{
    InRealm::VisibilityConfig config = rectangleConfig();
    config.parcel_footprint.resize(257, { 12.0, 12.0 });
    InRealm::VisibilityPolicy policy(config);
    EXPECT_FALSE(policy.isValid());
    EXPECT_TRUE(policy.isObjectVisible({ 100.0, 100.0, 500.0, 101.0, 101.0, 501.0 }));
}


TEST(InRealmVisibility, PolicyRevisionChangesOnSetAndClear)
{
    const std::uint64_t initial_revision = InRealm::getVisibilityRevision();

    InRealm::setActiveVisibilityConfig(rectangleConfig());
    const std::uint64_t active_revision = InRealm::getVisibilityRevision();
    EXPECT_GT(active_revision, initial_revision);

    InRealm::clearActiveVisibilityConfig();
    EXPECT_GT(InRealm::getVisibilityRevision(), active_revision);
}

TEST(InRealmRegionContextTracker, FirstObservationAndDuplicateAreStable)
{
    InRealm::RegionContextTracker tracker;
    const std::string region_id("00000000-0000-0000-0000-000000000001");

    EXPECT_FALSE(tracker.hasContext());
    EXPECT_FALSE(tracker.observe(region_id, 0x1000));
    EXPECT_TRUE(tracker.hasContext());

    // LLAgent may emit the same Region Changed notification repeatedly.
    EXPECT_FALSE(tracker.observe(region_id, 0x1000));
}

TEST(InRealmRegionContextTracker, DetectsRegionIdentityAndHandleChanges)
{
    InRealm::RegionContextTracker tracker;
    const std::string first_region("00000000-0000-0000-0000-000000000001");
    const std::string second_region("00000000-0000-0000-0000-000000000002");

    EXPECT_FALSE(tracker.observe(first_region, 0x1000));
    EXPECT_TRUE(tracker.observe(second_region, 0x2000));
    EXPECT_FALSE(tracker.observe(second_region, 0x2000));

    // A handle change is also a coordinate-context change, even if a
    // simulator reports the same region UUID.
    EXPECT_TRUE(tracker.observe(second_region, 0x3000));
}

TEST(InRealmRegionContextTracker, LosingRegionClearsContextExactlyOnce)
{
    InRealm::RegionContextTracker tracker;
    const std::string region_id("00000000-0000-0000-0000-000000000001");

    EXPECT_FALSE(tracker.clear());
    EXPECT_FALSE(tracker.observe(region_id, 0x1000));
    EXPECT_TRUE(tracker.clear());
    EXPECT_FALSE(tracker.hasContext());
    EXPECT_FALSE(tracker.clear());

    // Re-login or reconnect establishes a fresh baseline, not a false change.
    EXPECT_FALSE(tracker.observe(region_id, 0x1000));
}
