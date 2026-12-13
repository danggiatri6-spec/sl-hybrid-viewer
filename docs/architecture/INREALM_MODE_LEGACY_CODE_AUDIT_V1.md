# InRealm Mode: legacy HybridWorld code audit v1

Date: 2026-12-10
Scope: audit of the current `work/inrealm2-mode-terrain-water` Viewer branch.
This document is an implementation gate, not a claim that the C++ migration is done.

## Target behavior

InRealm Mode is a reversible Viewer presentation/data mode. It must keep the
existing SL Viewer as the owner of camera, UI, input, Avatar, inventory,
animation, audio, sky, sun, clouds, environment lighting, and SL object
rendering. The only new world-data adapters are InRealm Terrain and Water.
There is no InRealm Avatar transform, locomotion, physics, animation,
replication, independent object renderer, or parallel scene graph in this
phase.

## Findings in the current branch

### 1. HybridWorldController is not a mode-only controller

- `indra/newview/hybridworld/hybridworld_controller.h` owns scene, locomotion,
  sync, runtime REST/WebSocket, device authorization, checkpoint, camera rig,
  and a separate state/presentation model.
- `hybridworld_controller.cpp` constructs `HybridWorldScene`,
  `HybridWorldCharacterController`, `HybridWorldSyncClient`, and runtime
  WebSocket providers by default.
- The controller's entry/exit contract uses a separate scene path, spawn
  transform, and world-to-SL scale.
- Its `stepFrame`/runtime flow drives a local character controller and remote
  state, not merely a render mode.

**Disposition:** do not rename this class and reuse it as InRealm Mode. It must
not be the new mode authority. Keep it isolated as legacy code until callers
are migrated and regression-tested; remove it only in a separate cleanup.

### 2. Existing render bridge actively hides SL content

- `hybridworld_render_adapter.cpp` applies `hide_sl_terrain`,
  `hide_sl_water`, `hide_sl_sky_geometry`, and
  `hide_sl_world_objects`.
- `hybridworld_viewer_bridge.cpp` returns false for SL volume, terrain, water,
  void-water, grass, and tree partitions while the old controller is active.
- `pipeline.cpp` contains additional settings-based partition suppression in
  the region render traversal and spatial-partition traversal.
- `pipeline.cpp` filters draw infos and ray-pick hits through the old bridge.
- `pipeline.cpp` also calls the separate HybridWorld scene's
  `renderOpaque()` and `renderAlpha()`.

**Current activation status (verified 2026-12-10):** these are not merely dead
or isolated call sites. `llappviewer.cpp` still includes and invokes
`HybridWorldController` during idle processing; while it is active, it calls
`HybridWorldViewerBridge::updateCamera()`. `pipeline.cpp` and the legacy render
adapter still contain the filtering and separate-scene render path. The
`HybridWorldEnabled` setting currently defaults to false in
`indra/newview/app_settings/settings.xml`, but the activation path remains
available when that setting is enabled; this does not make the old hooks inert.

**Disposition:** the new InRealm Mode must not call these filters or local
scene render passes. SL object partitions remain visible and pickable. Before
enabling the new switch, explicitly disable the old HybridWorld entry setting
by default and sever its activation from the new InRealm state. Do not remove
legacy code in this patch; first prove that normal SL startup, movement,
camera, picking, and rendering no longer depend on it.

### 3. Existing input path changes SL locomotion

- `llviewerinput.cpp` routes movement keys through
  `HybridWorldInputRouter` when the old controller is active.
- The same file blocks Agent-mutating keyboard and controller bindings.
- `llappviewer.cpp` suppresses SL autopilot/game-controller movement and
  maintains a HybridWorld entry/exit session.
- `llagent.cpp` clears transient SL locomotion state and suppresses normal
  Agent body movement while the old mode is active.

**Current activation status (verified 2026-12-10):** the movement suppression
and Agent interlocks are still wired into `llviewerinput.cpp`, `llappviewer.cpp`,
and `llagent.cpp` whenever the legacy controller reports active. This is an
active risk to the requirement that SL controls remain native.

**Disposition:** InRealm Mode must not activate these input/Agent interlocks.
SL movement remains unchanged in this phase. The new mode switch must be
separate from `HybridWorldController::isActive()`. A follow-up patch must
remove the old controller from normal mode activation and add regression
tests for keyboard, fly, autopilot, camera, and controller input.

### 4. Entry path is tied to the old 4 m connection parcel model

- `llappviewer.cpp` captures and validates an SL parcel anchor, optionally
  requires a strict 4 m x 4 m parcel, and passes a scene path and spawn context
  to `enterHybridWorld()`.
- This is the old HybridWorld free-roam launch contract, not the new
  InRealm Terrain/Water mode contract.

**Disposition:** do not use the old parcel validation, scene path, or spawn
transform as the new InRealm Mode activation path. Any future connection-pod
workflow is a separate product/authentication concern.

### 5. Native terrain and water renderers are region-bound

The native render path is reusable, but it is not a standalone global terrain
service:

- `LLSurface` is owned by an `LLViewerRegion` and manages the region height
  grid and `LLSurfacePatch` instances.
- `LLSurfacePatch` owns height samples/normals and dirties the corresponding
  `LLVOSurfacePatch` geometry.
- `LLVOSurfacePatch` feeds the existing `LLDrawPoolTerrain` / terrain
  partition pipeline.
- `LLVOWater` is also constructed with an `LLViewerRegion` and consumes
  region surface/water-height state; the existing water pool and shaders remain
  reusable for presentation.

**Disposition:** the first adapter must be a local, non-authoritative data
provider for the current SL region's native surface patch path. It must not
create a fake simulator region, send terrain edits to SL, move the SL Agent,
or introduce a parallel renderer. Preserve/restore the original SL surface
samples and water state when switching modes. Before coding, define the exact
mapping from InRealm layer XY/elevation to SL region-local coordinates and
decide whether InRealm terrain replaces only the SL land surface while SL
objects remain visible. River/Lake/Ocean body geometry needs an explicit
mapping to the existing water primitive/pool; a single region-wide water plane
is not sufficient to represent arbitrary inland water bodies.

## Safe migration sequence

1. Introduce a distinct `InRealmModeState` with only Disabled/Active and a
   reversible switch. It must not own avatar or locomotion transforms.
2. Keep all old HybridWorld call sites behind the old legacy state. The new
   InRealm state must not satisfy those predicates.
3. Implement a versioned Terrain/Water data client for the canonical Go API.
   It consumes layer/chunk/water versions and invalidates local terrain caches.
4. Adapt fetched terrain samples to the Viewer-native terrain surface path;
   adapt water surfaces and explicit river/lake/ocean body types to existing
   SL water rendering primitives/material/shader infrastructure.
5. Keep SL environment and SL object render/pick paths untouched.
6. Add Windows build and in-world regression evidence for both SL Mode and
   InRealm Mode before enabling the switch by default.

## Non-regression requirements

- InRealm Mode does not hide or make SL objects unclickable.
- WASD, fly, jump, autopilot, camera controls, and normal SL movement are
  unchanged when entering and leaving InRealm Mode.
- SL Avatar remains at its SL-authoritative coordinates; no InRealm avatar
  transform is created or replicated.
- SL sky, sun, clouds, ambient lighting, audio, UI, inventory, and animations
  remain native.
- No local glTF object scene is rendered by the new InRealm Mode.
- The old HybridWorld free-roam path is not silently re-enabled.

## Audit conclusion

The current HybridWorld implementation is a broad parallel-world runtime and
cannot serve as the new minimal InRealm Mode by renaming alone. The safe path
is a separate mode state and Terrain/Water-only adapter while leaving the old
code isolated until a dedicated deprecation/removal review.
