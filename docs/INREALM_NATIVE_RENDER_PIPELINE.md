# InRealm Native Viewer Render Pipeline

**Status:** Native panorama implementation in progress; runtime validation pending  
**Target branch:** `hybridworld-dev`  
**Implementation branch:** `feature/inrealm-native-render-pipeline`  
**Product scope:** SL-connected InRealm panoramic environment; not a walkable world in this phase.

## 1. Decision

InRealm rendering is a native pass inside the Second Life Viewer render loop. The external Electron/Three.js Companion is not the product renderer and must not be treated as the integration path.

The Viewer owns:
- the active world camera and projection;
- viewport, frame timing, graphics context and GPU resources;
- depth/stencil and scene compositing;
- visibility/picking policy for SL world objects;
- rendering the InRealm environment and optional local scene geometry.

The InRealm service owns scene-pack metadata, panorama/glTF assets, authorization, scene binding and delivery. LSL is presence/parcel binding only; it does not provide camera matrices or render controls.

## 2. Product scope for this phase

The SL-connected scene is an environmental presentation layer:
- 360-degree equirectangular panorama / sky environment is the primary visual.
- Optional distant static glTF geometry may be rendered as part of the environment.
- No walking into the scene, collision, physics, locomotion or InRealm avatar simulation in this phase.
- SL Viewer camera movement remains authoritative. The panorama follows the Viewer camera orientation and field of view.
- SL parcel and neighboring parcel geometry must not leak into the InRealm presentation.
- SL avatar body and worn attachments may remain visible if the scene contract enables avatar preservation; this is an explicit policy, not an accidental side effect.
- HUD and name tags follow explicit settings.

## 3. Existing native integration discovered in `hybridworld-dev`

The repository already has native render integration; it is not starting from a blank slate.

| Existing hook | Current role |
|---|---|
| `indra/newview/llviewerdisplay.cpp::display` | Main Viewer frame and camera lifecycle |
| `indra/newview/pipeline.cpp::LLPipeline::updateCull` | Skips selected SL spatial partitions when HybridWorld or InRealm presentation mode is active |
| `indra/newview/pipeline.cpp::LLPipeline::postSort` | Filters individual draw infos and alpha groups |
| `indra/newview/pipeline.cpp::LLPipeline::renderGeomDeferred` | Calls `HybridWorldScene::renderOpaque()` in the deferred geometry path |
| `indra/newview/pipeline.cpp::LLPipeline::renderGeomPostDeferred` | Calls `HybridWorldScene::renderAlpha()` in the post-deferred path |
| `indra/newview/hybridworld/hybridworld_viewer_bridge.cpp` | Viewer camera bridge, object classification and render visibility policy |
| `indra/newview/hybridworld/hybridworld_scene.cpp` | Viewer GPU mesh and glTF scene rendering |
| `indra/newview/lldrawpoolwlsky.cpp::renderDeferred` | Existing WindLight sky pass; now has an InRealm panorama override using the Viewer's `gEnvironmentMapProgram` HDRI/equirectangular shader path |

This is genuine in-process rendering through the Viewer graphics context. It is materially different from a desktop overlay.

## 4. Required native render stages

### Stage A — InRealm environment background

Use the existing WindLight sky render stage as the dedicated InRealm environment pass, in the Viewer’s native world render sequence before ordinary world geometry.

- Reuse the existing native WindLight sky dome and `gEnvironmentMapProgram` shader (`HAS_HDRI` branch in `app_settings/shaders/class1/deferred/skyV.glsl` and `skyF.glsl`), which already samples a 2D equirectangular environment map.
- Load the initial local test image through `LLViewerTextureList::getImageFromFile` using a path relative to the Viewer texture search directory; bind its Viewer-managed GL texture only on the render thread.
- The sky dome uses the active Viewer modelview/projection, and the existing shader computes camera-relative direction, so camera translation does not create parallax while yaw/pitch and FOV remain native.
- Exclude reflection/probe cameras from the initial presentation override; regular SL sky remains the fallback until the panorama texture is ready.
- Reuse `LLGLSPipelineDepthTestSkyBox` for explicit depth/culling state management. The panorama method does not clear depth; the existing sky-pool end pass retains the Viewer’s established depth reset behavior before later geometry.
- Use the same HDR/tonemap/color-space conventions as the Viewer pipeline.
- Reflection/probe cameras are excluded and non-world camera IDs are excluded. Ordinary screenshot/snapshot behavior still needs explicit validation; HUD and minimap paths must not accidentally invoke the world sky override.

The background pass must be scheduled before scene geometry. The existing `renderOpaque()` call is not a substitute for this pass because it is currently executed after deferred SL geometry batches.

### Stage B — SL world geometry exclusion

Use a HybridWorld presentation policy to suppress neighboring SL geometry while preserving required user presentation elements.

- Filter at cull/render-map construction, not by deleting objects or mutating simulator state.
- Apply consistently to Simple, Alpha, Fullbright, Bump, PBR/glTF, grass, tree, terrain and water paths.
- The first presentation implementation now suppresses the separate `LLVOCachePartition::cull` path and skips `PARTITION_VO_CACHE` when `hide_sl_world_objects` is enabled. Bridge/child-object culling now fails closed when a bridge owner cannot be classified and world objects are configured hidden; avatar-owned bridges still pass through the ownership classifier. This reduces leakage but does not replace the full shadow/reflection/snapshot/picking audit.
- Apply the same policy to shadow, reflection, probe, snapshot and auxiliary render passes, or explicitly disable those passes while this presentation mode is active.
- Keep picking consistent: hidden SL geometry must not remain clickable or block InRealm-related UI selection.
- Preserve SL avatar body and worn attachments only according to the explicit avatar-visibility setting.
- Restore native SL rendering immediately on exit, teleport, region change, disconnect and failed scene load.

Do not use global render-type toggles as the sole mechanism if they also hide avatar attachments or required Viewer UI.

### Stage C — Optional static InRealm geometry

Render optional static glTF geometry in the native opaque/alpha passes using Viewer GPU resources and the same camera/depth target. This geometry is visual set dressing only in this phase; it is not walkable and does not introduce collision or locomotion.

## 5. Camera contract

The Viewer camera is the only camera authority in this mode.

- Read view/projection state from the active Viewer camera at render time.
- Do not maintain an independent orbit camera for the panorama.
- Camera translation is ignored by the infinitely distant panorama; yaw/pitch/roll and projection remain aligned.
- Handle camera zoom, mouselook, camera presets, aspect ratio changes, window resize and display scale.
- Do not derive camera data from LSL or the InRealm backend.

## 6. Lifecycle and resource ownership

- Load and decode panorama/scene assets asynchronously; create or upload GPU resources on the render thread.
- Use explicit states: Disabled, Loading, Active, Exiting, Failed.
- Keep the prior SL render policy intact until the new environment resource is ready.
- On any failure, restore normal SL rendering and release the InRealm render resources.
- Avoid blocking network or disk I/O inside render callbacks.
- Keep the feature behind an explicit user/scene opt-in until the validation matrix passes.

## 7. Implementation order

1. **R0 — Render-path audit:** trace all world, VO cache, bridge, avatar, shadow, reflection, snapshot and picking paths; add tests or debug counters proving which SL categories are visible.
2. **R1 — Native panorama pass (implementation started):** the WindLight sky pool now has an InRealm override using the existing HDRI/equirectangular shader. Presentation mode is separate from walkable HybridWorld locomotion, and a local panorama path (relative to the Viewer texture search directory) is supplied through the validated `HybridWorldController::activatePresentation()` API. Absolute paths and `..` traversal are rejected. Teleport and disconnect clear the region-bound presentation. Build and in-viewer validation are still required.
3. **R2 — Parcel/world exclusion:** hide neighboring SL geometry consistently across all render passes while preserving configured avatar/attachments and HUD.
4. **R3 — InRealm asset delivery:** bind authenticated scene metadata from the InRealm service and resolve a panorama asset without exposing reusable secrets in the Viewer.
5. **R4 — Lifecycle and regression:** verify entry/exit, teleport, disconnect, resize, camera modes, snapshots, reflections, and normal SL rendering restoration.

## 8. Acceptance criteria

The phase is accepted only when, in the actual Windows SL Hybrid Viewer:

- a user logs in normally to SL and enters a bound InRealm environment;
- the panorama is drawn by the Viewer render loop, not a separate window or web surface;
- camera yaw/pitch/roll and FOV changes stay aligned with the SL Viewer camera;
- neighboring SL terrain/buildings/objects do not show through the environment;
- hidden objects do not block picking;
- avatar/attachment/HUD visibility follows explicit settings;
- no depth-buffer corruption, GL state leakage, flicker or major frame-time regression occurs;
- leaving InRealm restores ordinary SL rendering and picking.

A successful build or a rendered test cube alone does not prove these criteria.

## 9. Explicit non-goals

- Electron/transparent desktop overlay as final rendering.
- MOAP or browser-page texture as the 3D environment.
- Viewer camera extraction through external process hooks.
- Independent locomotion, collision, physics or multiplayer avatar simulation in this phase.
- Uploading SL cache/assets to InRealm.
- LSL control of the local Viewer render pipeline.
