> **Status update — 2026-12-12:** Deferred optional extension only. This specification does not authorize the initial InRealm Mode to hide, filter, mute, or make unpickable native SL content. The initial Viewer integration preserves native SL object/avatar/terrain/particle/HUD/audio/selection rendering and interaction. Do not connect this policy to live render paths unless a separate product decision explicitly approves it.

# InRealm Viewer Scene Visibility Descriptor v1

This document defines the Viewer-side input required to activate parcel and vertical visibility filtering. It is a client contract only; it does not implement or change the InRealm backend.

## Descriptor shape

The Scene descriptor contains a `visibility` map:

```json
{
  "visibility": {
    "enabled": true,
    "parcel_footprint": [
      { "x": 10.0, "y": 10.0 },
      { "x": 20.0, "y": 10.0 },
      { "x": 20.0, "y": 20.0 },
      { "x": 10.0, "y": 20.0 }
    ],
    "reference_plane_z": 200.0,
    "min_height_below": 30.0,
    "max_height_above": 80.0,
    "tolerance": 0.01
  }
}
```

## Field semantics

- `enabled`: required boolean. False clears the active policy and restores normal SL visibility.
- `parcel_footprint`: required polygon with at least three `{x,y}` points. Coordinates are region-local SL Agent metres, in polygon order. The polygon must be finite, non-degenerate and non-self-intersecting, with no more than 256 vertices.
- `reference_plane_z`: required finite number in region-local SL Agent metres.
- `min_height_below`: required finite non-negative distance below the reference plane.
- `max_height_above`: required finite non-negative distance above the reference plane.
- `tolerance`: optional finite non-negative metre tolerance; Viewer default is 0.01.

The resulting vertical interval is `z_min = reference_plane_z - min_height_below` and `z_max = reference_plane_z + max_height_above`.

## Viewer behavior

- Before starting an asynchronous descriptor request, the Scene owner captures `state.getSceneContextRevision()`. It must pass that exact token to `LLInRealmState::applySceneDescriptor(descriptor, expected_revision)` when the response returns.
- The state accepts a descriptor only while ACTIVE and when the captured revision still matches the current Scene context. A stale response is rejected without clearing a newer valid policy.
- Calls made outside ACTIVE clear the policy and fail open. Invalid descriptor content for the current revision also clears the policy and fails open.
- Replacing the descriptor atomically replaces the previous policy.
- A missing field, wrong type, non-finite value, invalid polygon or invalid height range clears the active policy and returns false. The Viewer therefore fails open and displays the complete SL scene.
- `enabled: false` clears the policy and returns true.
- Starting connection, starting exit, finishing exit, connection failure and resetting failure all clear the active policy.
- The policy filters live scene render-camera Drawable submission, including world, shadow-map and water-reflection passes. Cube/reflection-probe captures and avatar-impostor generation remain unfiltered. It does not change Agent coordinates, simulator state, object ownership, permissions, collision, physics, picking or selection.

## Current integration status

- The ACTIVE-state gate and lifecycle tests are implemented in `LLInRealmState`.
- A minimal `LLInRealmSessionOwner` now owns the isolated `LLInRealmState` and observes SL Region Changed notifications. It tracks Region UUID plus handle, invalidates region-local visibility only when that context actually changes, and disconnects before `gAgent.cleanup()`. It starts after SL login completes and stops during Viewer disconnect; it does not infer InRealm activation from SL login.
- The owner is not yet connected to an InRealm2 transport and does not retrieve descriptors. No backend endpoint, authentication contract, or default Scene configuration is fabricated. Consequently, the Viewer does not yet automatically activate parcel visibility from a backend Scene response.

## Compatibility boundary

This is a Viewer contract proposal for the client-side renderer. Backend delivery must preserve the existing InRealm Scene model and supply the values in the units and coordinate frame above. The Viewer must not infer the footprint or substitute hard-coded dimensions when metadata is absent.

## Asynchronous response freshness

The Viewer state machine maintains a monotonically advancing 64-bit Scene-context revision. It advances when a new InRealm connection begins, when the SL region context is invalidated, and when the session exits or fails. Any asynchronous descriptor fetch must capture the revision before dispatch and supply it unchanged when applying the response. This prevents a late response from a previous region or session from restoring obsolete region-local coordinates. Revision mismatch is rejected without clearing a newer policy. The transport owner must marshal descriptor application onto the Viewer/main thread; the revision token is a freshness guard, not a substitute for thread synchronization.
