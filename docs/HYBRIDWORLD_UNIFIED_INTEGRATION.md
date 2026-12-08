# HybridWorld Unified Integration

Branch: `integration/hybridworld-unified`

## Integration contract

This is the single staging line for the complete Hybrid Viewer. It is based on
`feat/hybridworld-render-pipeline`, preserving the scene package, reversible
SL/InRealm space transform, camera rig, scene presentation and editing foundation.

The authenticated Runtime is integrated as a separate subsystem. Conflicting core
files are reconciled semantically; neither feature branch's Controller is copied over
the other.

## Completed integration work

- Production HTTPS Runtime API, TLS WebSocket client and Runtime session types staged.
- Production Runtime sources registered in the Viewer CMake source list; isolated
  transport stubs remain confined to the standalone test target.
- Runtime configuration fields merged into HybridWorld settings.
- Controller exposes device authorization, polling, token refresh, World Enter/Leave,
  checkpoint, resume, WSS heartbeat and sequenced Avatar State replication.
- Scene entry retains `EntryContext`, package spawn/collision/heightfield setup,
  SL-to-InRealm transform, camera rig and collision-aware camera behavior.
- Controller frame loop continues in native SL mode for authentication and pending
  Runtime requests, while retaining the render branch's movement/camera/presentation
  update when HybridWorld is active.
- Remote InRealm poses are buffered/interpolated in world coordinates and mapped
  through the immutable space transform for presentation.
- Viewer settings, World-menu device sign-in action and native API configuration are
  wired into `llappviewer.cpp`.
- Boost.JSON implementation is included header-only in exactly one translation unit,
  with MSVC auto-linking disabled for Boost.JSON/Container.
- Runtime session/token/ticket and interpolation regression coverage is added to the
  scene/render standalone test suite.
- Checkpoint restoration is merged into the terrain-aware Character Controller.
- Runtime Leave failures retain the session binding and retry the idempotent release; re-entry waits for release confirmation before requesting a fresh World Enter. Runtime API origin changes no longer silently discard a live session.
- Remote sessions without SL presence render as transient body/head proxies in the local
  scene. They are excluded from the editable and persistent object registry and are
  removed when the server broadcasts `presence.left`.
- Runtime HTTP now supports authenticated GET, POST, PATCH and DELETE operations.
- Enter/resume and reconnect load a complete authoritative InRealm entity snapshot.
  Snapshot replacement is validated atomically and removes stale local entities that
  were deleted while the Viewer was disconnected. `entity.created`, `entity.updated`
  and `entity.deleted` events are buffered during the load and replayed afterward.
- Scene primitive/glTF creation, transform updates and deletion route through the
  authenticated Entity API when a Runtime session is active. Entity IDs and revisions
  are taken from server responses; stale snapshots are ignored by revision ordering.

## Integration constraints retained from the product contract

- The SL parcel is an optional connection/identity anchor, not a fixed-size InRealm
  land unit. Do not require a 4m × 4m parcel, synthesize a 4m × 4m fallback parcel,
  or reject entry because the user's SL land footprint differs from that example.
  The anchor transform must be valid when SL-to-InRealm coordinate mapping is used;
  standalone InRealm entry may use an explicit realm-local spawn without an SL parcel.
- Entry continues to require a validated scene package manifest. Direct arbitrary
  glTF/GLB path entry is not enabled by default because it bypasses package-level
  hashes, embedded-resource checks, spawn, collision and terrain metadata.

## Known functional gaps

- Remote avatar proxies are deliberately simple cylinder/sphere placeholders, not
  full SL avatars. Appearance, clothing, animation, identity/name tags and appearance
  replication remain pending.
- The authenticated scene catalog/package download and mapping from selected
  `scene_package_id` to a locally validated manifest still need a complete user flow.
- Native Viewer primitive placement routes to InRealm entity creation, uses the immutable
  SL entry anchor for coordinate conversion, and selects the server-issued entity ID after
  the create response.
- Primitive shape, glTF asset URI, transform and PBR material edits are persisted;
  arbitrary future component types still need an explicit serialization contract.
- The current scene API is wired to persistence, but a complete user-facing authoring
  workflow, permission-denied UX and conflict-recovery UX still need implementation.
- Entity list/event ordering has per-entity revision protection, complete snapshot
  replacement and delayed snapshot retry, but there is not yet a durable event
  cursor/replay protocol for reconnect gaps.
- Runtime remote-avatar animation mapping, appearance/clothing replication and visible name-tag policy remain pending.

## Validation gates

1. No conflicting source file is copied wholesale from either feature branch.
2. Standalone CMake configure/build and CTest pass.
3. Production Viewer CMake includes the real TLS WebSocket implementation, not its
   standalone stub.
4. Windows MSVC 14.42 Release/RelWithDebInfo build succeeds.
5. Two independent Viewer instances pass authenticated movement, reconnect/resume,
   leave, and visible remote-avatar proxy acceptance.
6. Primitive/glTF create, transform, delete and PBR material operations persist and
   replicate through InRealm; future component types and conflict UX are separately accepted.
7. Only after those gates may this branch be proposed against `hybridworld-dev`.

## Current status

Core source integration and Viewer sign-in/configuration wiring are committed.
No standalone build, Windows Viewer build, CI pass, or two-Viewer runtime acceptance
is claimed. This branch is not release-ready and must not be merged into
`hybridworld-dev` yet.
