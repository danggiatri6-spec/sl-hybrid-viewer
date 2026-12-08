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

## Known functional gaps

- Remote avatar proxies are deliberately simple cylinder/sphere placeholders, not
  full SL avatars. Appearance, clothing, animation, identity/name tags and appearance
  replication remain pending.
- The authenticated scene catalog/package download and mapping from selected
  `scene_package_id` to a locally validated manifest still need a complete user flow.
- Object editing persistence/replication still needs end-to-end acceptance against the
  InRealm Authoring API.
- Runtime remote-avatar animation mapping, appearance/clothing replication and visible name-tag policy remain pending.

## Validation gates

1. No conflicting source file is copied wholesale from either feature branch.
2. Standalone CMake configure/build and CTest pass.
3. Production Viewer CMake includes the real TLS WebSocket implementation, not its
   standalone stub.
4. Windows MSVC 14.42 Release/RelWithDebInfo build succeeds.
5. Two independent Viewer instances pass authenticated movement, reconnect/resume,
   leave, and visible remote-avatar proxy acceptance.
6. Object editing changes persist and replicate through InRealm.
7. Only after those gates may this branch be proposed against `hybridworld-dev`.

## Current status

Core source integration and Viewer sign-in/configuration wiring are committed.
No standalone build, Windows Viewer build, CI pass, or two-Viewer runtime acceptance
is claimed. This branch is not release-ready and must not be merged into
`hybridworld-dev` yet.
