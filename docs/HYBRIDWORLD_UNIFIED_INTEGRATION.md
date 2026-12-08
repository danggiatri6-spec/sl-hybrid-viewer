# HybridWorld Unified Integration

Branch: `integration/hybridworld-unified`

## Integration contract

This branch is the single staging line for the complete Hybrid Viewer. It is based on
`feat/hybridworld-render-pipeline` so the scene package, reversible SL/InRealm space
transform, camera rig, scene presentation and editing foundation remain intact.

The authenticated Runtime implementation is being integrated as a separate subsystem.
The source files are staged here, but the Controller/State/Viewer lifecycle integration
is intentionally not claimed complete in this first integration commit.

## Phase 1 — staged Runtime modules

- Add production HTTPS Runtime API and TLS WebSocket implementation.
- Add Runtime session and authentication data types.
- Add standalone test transport stubs.
- Register production sources in the Viewer CMake source list.
- Register standalone stubs in the isolated HybridWorld test target.
- Merge Runtime configuration fields into HybridWorld settings. The production Runtime
  configuration is separate from the test-only sync transport.

## Phase 2 — required core reconciliation

The following files require semantic integration, not branch-level overwrite:

- `hybridworld_controller.cpp/.h`: preserve EntryContext, package spawn/collision,
  reversible space transforms, camera rig and scene lifecycle while adding device
  authorization, world enter/leave, checkpoint, resume and WSS lifecycle.
- `hybridworld_state.cpp/.h` and `hybridworld_types.h`: preserve SL, world and
  presentation pose separation while adding sequenced remote presence and buffered
  interpolation state.
- `hybridworld_character_controller.cpp/.h`: reconcile the renderer branch's
  package collider/heightfield movement with Runtime motion and checkpoint state.
- `llappviewer.cpp` and Viewer menu/XUI: preserve scene entry and presentation
  integration while wiring authenticated sign-in and Runtime configuration.
- Standalone tests: keep scene/package/space-transform tests and add Runtime
  authorization, checkpoint, resume and remote-pose interpolation coverage.

## Validation gates

1. No conflicting source file is copied wholesale from either feature branch.
2. Standalone CMake configure/build and CTest pass.
3. Production Viewer CMake includes the real TLS WebSocket implementation, not its
   standalone stub.
4. Windows MSVC 14.42 Release/RelWithDebInfo build succeeds.
5. Two independent Viewer instances pass authenticated movement, reconnect/resume,
   leave and remote Avatar acceptance.
6. Only after those gates may this branch be proposed against `hybridworld-dev`.

## Current status

Phase 1 is staged. Phase 2 and all build/runtime validation remain pending. This branch
is not release-ready and must not be merged into `hybridworld-dev` yet.
