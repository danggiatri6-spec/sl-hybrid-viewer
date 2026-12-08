# HybridWorld Skybox Auto-Activation

Status: design contract only; implementation and runtime validation are not yet claimed.

## Goal

When the local SL avatar reaches a registered rental Skybox, the Viewer automatically enables HybridWorld and opens the InRealm world bound to that Skybox. Arrival method is irrelevant: Teleporter, landmark, direct flight, or another valid SL movement path must behave identically. Detection and activation belong inside the Hybrid Viewer; no browser, web page, LSL HTTP callback, or external launcher is required.

## Spatial identity

A Skybox is a registered 3D volume, not merely a Region or Parcel. One Region/Parcel can contain multiple Skyboxes, including stacked Skyboxes sharing X/Y but differing in height.

Each registration contains:
- stable `skybox_id`;
- SL grid identity and Region handle (or equivalent stable Region identity);
- Region-local 3D bounds (min/max X, Y, Z);
- optional Parcel local ID as a secondary consistency check, never the sole identifier;
- bound InRealm `world_id`;
- registration revision and active/lease state.

Use consistent half-open bounds. Reject overlapping active registrations unless an explicit deterministic priority/disambiguation rule exists.

## Runtime flow

1. Observe the local agent's authoritative SL position and current Region identity from the Viewer session.
2. Convert to Region-local coordinates using existing Viewer coordinate APIs. Never change SL position, AgentUpdate, or server-authoritative transforms.
3. Match against registered 3D Skybox volumes.
4. Require a stable match across a debounce window and use enter/exit hysteresis to prevent boundary jitter.
5. Resolve the registration to its InRealm `world_id`; validate lease and access through the authenticated Runtime session.
6. Reuse the existing HybridWorld scene lifecycle to enter that world and set effective `HybridSceneEnable` TRUE.
7. Moving from Skybox A to B switches through the existing exit/enter lifecycle; never create parallel scene sessions.
8. Leaving all registered volumes returns to native SL by default. Retention is allowed only as an explicit product preference.

## Setting semantics

Do not make a persisted debug boolean the sole source of location detection.

- `HybridSceneEnable`: effective/manual enable state exposed by the existing Viewer control.
- `HybridSceneAutoActivation`: separate preference allowing spatial entry to activate HybridWorld.
- Track activation origin internally (`Manual` or `SkyboxAuto`).
- Auto-exit may disable only a scene activated by `SkyboxAuto`; it must not silently undo manual activation.
- Manual disable wins and suppresses auto-reactivation until the user leaves the current volume or explicitly re-enables auto mode.
- Missing, stale, ambiguous, or unauthorized registration fails closed.

If current code uses different names or state ownership, adapt to the existing controller; do not add a competing toggle.

## Backend boundary

The Viewer consumes a versioned InRealm API/Runtime resolution for the authenticated user and spatial registration. Backend remains authoritative for lease, household membership, and world access. Do not trust client-supplied `world_id` or Avatar UUID as authorization proof. Do not add LSL HTTP callbacks: the Viewer already knows its local avatar position. Cache registrations only with revision/expiry semantics. On lease revocation, membership removal, logout, Region change, or authorization failure, use the existing reversible cleanup path.

## Detection requirements

- Evaluate on local-agent movement and Region changes; use a bounded low-frequency fallback poll only if needed.
- Detect teleport arrival only after destination Region and local position are valid.
- Handle Region crossing, sitting, flying, height changes, relog, reconnect, and avatar invalidation.
- Avoid repeated API calls while `skybox_id` and registration revision are unchanged.
- Permit only one active Skybox binding per Viewer session.
- Never infer a Skybox from Region name, Parcel name, object name, or altitude alone.
- Preserve SL parcel access rules and authoritative position.
- Any detection, network, scene-load, or permission error returns to native SL without corrupting the SL session.

## Acceptance tests

1. Teleporter, landmark, and direct flight into the same Skybox open the same world.
2. Two Skyboxes on one Region/Parcel at different heights open their respective worlds.
3. Two Skyboxes with different X/Y bounds on one Region resolve correctly.
4. Repeated boundary crossing causes no activation thrash or duplicate sessions.
5. Leaving a Skybox exits only auto-activated scenes; manual activation is not silently disabled.
6. Unregistered or expired Skybox does not activate.
7. A user without InRealm entitlement receives no scene access; native SL remains usable.
8. Teleport/Region crossing never uses stale coordinates from the previous Region.
9. Logout, reconnect, avatar invalidation, and Runtime disconnect leave no stale binding or orphan scene.
10. Two household members resolve the same world only if each is authorized by InRealm.

## Implementation boundary and evidence

This is Viewer-side spatial detection and lifecycle orchestration. Skybox registration, lease, household membership, and authorization remain in InRealm. Reuse the existing HybridWorld controller, authenticated Runtime client, and scene-delivery pipeline; do not create a second renderer or startup service.

The `SL-Miniature-Viewer` specification repository says it contains no C++ implementation. The source fork is `danggiatri6-spec/sl-hybrid-viewer`, branch `develop`. Its current `indra/newview/app_settings/settings.xml` does not contain a `HybridSceneEnable` entry; if the setting exists in a local/unmerged worktree or another branch, preserve that exact implementation rather than assuming it exists in `develop`.

This document does not claim detection, activation, backend registration, compilation, or in-world tests are implemented.
