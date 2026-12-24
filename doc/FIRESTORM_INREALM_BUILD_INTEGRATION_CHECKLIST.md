# Firestorm 7.2.5 InRealm build-integration checklist

Date: 2026-12-24
Target baseline: `FirestormViewer/phoenix-firestorm`, branch `Firestorm_7.2.5`, audited commit `4ac201fdc56127de27de34567286885f4e75d194`.
Working migration source branch: `danggiatri6-spec/sl-hybrid-viewer:migration/firestorm-7.2.5`.

## What this document does and does not establish

This is a source-integration checklist based on recovered InRealm modules and Firestorm declaration spot-checks. It is not a Firestorm-side patch, compile report, or runtime validation. The Firestorm upstream GitHub connection is read-only, and the migration branch in the InRealm repository is still a legacy viewer tree.

Firestorm's own README identifies its repository as the official source and recommends using official release branches for downstream viewer work; the 7.2.5 branch is the selected release baseline. See the upstream README and Windows build guide:
- https://github.com/FirestormViewer/phoenix-firestorm
- https://github.com/FirestormViewer/phoenix-firestorm/blob/master/doc/building_windows.md

## Recommended staged integration

### Stage A — source-only compile, no runtime behavior
1. Copy `hybridworld/inrealm_mode/` from the migration branch into the root of the Firestorm checkout.
2. Add only the seven module CPPs to Firestorm's existing `viewer_SOURCE_FILES` list:
   - `../../hybridworld/inrealm_mode/inrealm_asset_loader.cpp`
   - `../../hybridworld/inrealm_mode/inrealm_mode_controller.cpp`
   - `../../hybridworld/inrealm_mode/inrealm_parcel_filter.cpp`
   - `../../hybridworld/inrealm_mode/inrealm_scene_builder.cpp`
   - `../../hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp`
   - `../../hybridworld/inrealm_mode/inrealm_terrain_renderer.cpp`
   - `../../hybridworld/inrealm_mode/inrealm_water_renderer.cpp`
3. Register the recovered headers only if Firestorm's source grouping convention needs them; headers are not separate translation units.
4. Do not add `llappviewer.cpp` initialization or render hooks yet.
5. Build the viewer target and fix real compiler/linker diagnostics. Do not silence unresolved symbols with no-op stubs.

### Stage B — lifecycle and API safety before enabling the mode
- Audit every coroutine lambda capturing `this`: cancellation, shutdown ordering, and callback generation checks must prevent late writes after bridge destruction.
- Confirm the recovered asset-loader/controller/parcel-filter/terrain/water modules against the exact Firestorm 7.2.5 declarations and ownership patterns.
- Make GL rendering save/restore all touched state and confirm correct context/thread and render-pass placement. A declaration-level presence of GL helpers is not proof of pipeline safety.
- Add `#include "../../hybridworld/inrealm_mode/inrealm_mode_controller.h"` (from `indra/newview/llviewerwindow.cpp`) to `indra/newview/llviewerwindow.cpp`, then call `hybridworld::inrealm::releaseInRealmGpuResources();` as the first operation in `LLViewerWindow::shutdownGL()`, before `gSky.cleanup()` / `gPipeline.cleanup()` / `gGL.shutdown()`. Firestorm 7.2.5's `LLAppViewer::cleanup()` calls `gViewerWindow->shutdownGL()` before deleting the viewer window; `LLViewerWindow::shutdownGL()` performs the GL-dependent cleanup before `gGL.shutdown()`. This is the intended final-shutdown hook and requires the GL context to still be current. Do not call it from C++ static destructors.
- Route InRealm floor/zone stream audio through a coordinator that respects Firestorm parcel music fade/stop behavior. Direct `LLAudioEngine` stream calls can collide with native parcel audio.
- Keep native SL sky, sun, clouds, parcel, avatar and object behavior untouched unless an explicit InRealm policy filter is active.

### Stage C — disabled-by-default feature gate and incremental runtime wiring
- Add one viewer setting/feature gate, default OFF.
- Initialize the controller/bridge only after the required agent, region, parcel, HTTP and rendering services exist.
- Attach parcel callbacks only after initialization; disconnect them during shutdown.
- Wire visibility filtering separately from custom terrain/water and GLB scene rendering.
- Call `InRealmModeController::renderFrame()` from the viewer render loop every frame while the GL context is current, even when the active mode is Standard SL. The controller drains deferred terrain GL deletions before its InRealm-mode early return.
- Enable one hook at a time and run login, teleport, parcel crossing, reconnect, mode toggle, inventory, native audio and native-world regression checks.

## Verified declaration-level compatibility (not full semantic validation)
- Firestorm 7.2.5 has `gAgent.addParcelChangedCallback(std::function<void()>)` returning a Boost signal connection.
- `LLViewerParcelMgr::getInstance()->getAgentParcel()` exists.
- Inspected HTTP coroutine adapter overloads and `LLCoros::instance().launch(...)` / `LLCoros::on_main_coro()` exist.
- `LLEnvironment::instance().getCurrentSky()` and `LLSettingsSky::ptr_t` exist.
- `LLAudioEngine::startInternetStream()` and `stopInternetStream()` exist, but direct low-level use is behaviorally unsafe without coordination with `LLViewerAudio`.
- Firestorm already provides a TinyGLTF implementation in `gltf/llgltfloader.cpp`; InRealm scene builder was changed to include `tinygltf/tiny_gltf.h` without defining another implementation.

## Blocking prerequisite
The writable Firestorm fork/checkout is still required to apply the CMake registration and carry out the actual build. GitHub's official repository remains read-only through the connected account. Do not report source registration, compilation, or runtime integration as complete until it is done in that Firestorm tree.
