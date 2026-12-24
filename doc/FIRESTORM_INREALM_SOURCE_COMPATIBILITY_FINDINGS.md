# Firestorm 7.2.5 InRealm Source Compatibility Findings

Date: 2026-12-24
Branch: `migration/firestorm-7.2.5`
Scope: static review of recovered InRealm module sources. This is not a Firestorm build.

## Change made in this review

### Fixed duplicate member declaration

File: `hybridworld/inrealm_mode/inrealm_sl_host_bridge.h`

The class declared the exact same member twice:

```cpp
bool handleChatCommand(const std::string& utf8_text, int32_t channel);
```

One declaration was removed. The header was fetched again from GitHub and verified to contain exactly one declaration.

Fix commit: `bdfaae6b2af9902afe28402375a3eed59c880bc3`.

## Change made in this review

### Synchronized GLB cache access

File: `hybridworld/inrealm_mode/inrealm_scene_builder.cpp`

- `addLocalGlb()` now inserts into `pending_models` under `GlbRenderState::model_mtx`.
- `attachGlbToSelected()` now validates the selected item before caching, then inserts under the same mutex. This also avoids leaving an orphan pending model when no item is selected.
- The selection-bounds lookup of `gpu_models` now copies bounds while holding `model_mtx`, rather than reading the map without synchronization.
- Existing cloud-model insertion, pending-map swap, GPU-map insertion and render lookup paths already use this mutex.

Fix commit: `3edc946bce8beb5c7d08e89e638bc0fd000ac141`.

Source-level verification: all identified `pending_models` / `gpu_models` map accesses in this file were reviewed; the previously unlocked write paths and bounds lookup are now protected. This does not establish that GL resource creation/deletion is safe across contexts or threads.

## Findings requiring follow-up

### 1. Coroutine lifetime / shutdown safety — critical

The bridge launches coroutines capturing raw `this` in at least these paths:
- `fetchInventoryAsync()`
- `fetchParcelInstancesAsync()`
- region-scene fetch launched from parcel-change handling
- additional instance mutation/anchor-command async paths should be audited similarly.

The header's destructor is defaulted. `shutdown()` disconnecting signal connections does not, by itself, prove that suspended HTTP coroutines have stopped. A coroutine may resume after shutdown/destruction and access bridge members.

Required fix before runtime enablement:
- Introduce a shared lifetime/cancellation state or generation token independent of the bridge object.
- Invalidate it before disconnecting callbacks during shutdown.
- Ensure every suspension/resume boundary checks validity before dereferencing bridge state.
- Ensure callbacks and scene mutations cannot run after shutdown.
- Test teleport, logout, reconnect and viewer shutdown while requests are pending.

Do not treat a parcel request generation counter alone as a general object-lifetime guard.

### 2. GLB parcel instance download trust model — high

The persisted-instance path downloads `assetUrl` directly and passes the resulting bytes to `loadCloudModel()`. Unlike the signed-grant path used for terrain/water/manifest assets, this path does not verify a SHA-256 grant before parsing.

Required fix:
- Prefer a signed asset grant (URL + expected SHA-256 + bounded size) for every cloud GLB.
- Reject oversized responses before allocating/decoding.
- Validate URL scheme/host policy and redirects.
- Treat untrusted GLB parsing as hostile input; cap meshes, vertices, indices, image dimensions and total decoded bytes.

### 3. GPU model cache synchronization — high

Local GLB paths write `glbState().pending_models` directly in `addLocalGlb()` and `attachGlbToSelected()`. Other model-cache paths use `GlbRenderState::model_mtx`. If editor actions and GPU upload can occur on different threads, these unsynchronized map accesses race.

Required fix:
- Use the same mutex for every access to `pending_models` and `gpu_models`, or enforce and assert a single owning thread.
- Document which thread owns GL resource creation/deletion.
- Add repeated load/remove/reload tests.

### 4. Raw OpenGL state ownership — high

Scene, terrain and water renderers issue raw GL calls and maintain static GL object caches. The terrain renderer restores selected bindings, but also uses viewer state helpers and resets the color mask to a hard-coded value. This is not yet proof that all viewer GL state is preserved. Scene and water paths need the same complete audit.

Required fix:
- Capture/restore every state changed (program, VAO, buffers, active texture, texture bindings, blend/depth/cull, color mask, framebuffer/viewport where touched).
- Use Firestorm's render abstractions where practical.
- Create/delete GL resources only with a valid current context; clear caches on context teardown.
- Verify the render pass and flush ordering against Firestorm's renderer.

### 5. Native audio coordination — high

The bridge directly calls `gAudiop->startInternetStream()` / `stopInternetStream()`. Declaration availability does not establish compatibility with Firestorm's parcel music lifecycle, fades, user preferences or stream ownership.

Required fix:
- Add an InRealm/native-parcel audio coordinator and restore the native parcel stream on exit, failure, teleport and shutdown.
- Test rapid parcel crossings and repeated mode toggles.

### 6. Build/dependency verification — unresolved

The recovered sources include Boost.JSON, OpenSSL EVP, TinyGLTF, filesystem and viewer HTTP/image/render headers. TinyGLTF's duplicate implementation macro was already removed, but actual include/link availability and exact compiler flags still require a build against the target Firestorm branch.

Required fix:
- Register the seven CPP files in Firestorm's existing `viewer_SOURCE_FILES` list.
- Confirm Boost.JSON and OpenSSL link dependencies are already available to the target; add target-scoped dependencies only if needed.
- Compile before adding runtime hooks.

## Recommended order

1. Obtain writable fork based on exact Firestorm `Firestorm_7.2.5`.
2. Apply source copy + CMake registration only.
3. Build and fix compile/link errors.
4. Resolve coroutine lifetime, asset trust and cache synchronization.
5. Complete GL/audio lifecycle work.
6. Add default-OFF feature gate and wire runtime hooks incrementally.

## Explicit non-claims

- No Firestorm CMake source registration has been applied.
- No Firestorm Windows/MSVC build has been run.
- No runtime or regression tests have been run.
- The duplicate declaration fix is verified at source level only.


### 7. Coroutine and callback lifecycle — partially mitigated, verification still required

Firestorm 7.2.5 `LLCoros::launch()` uses Boost.Fiber `launch::dispatch`: a newly launched fiber runs immediately until it suspends, and the fiber scheduler is associated with the launching thread. `LLCoros::on_main_coro()` distinguishes the main fiber from a fiber; it does not mean a resumed InRealm fiber has migrated to another OS thread. This supports a cooperative, same-thread lifecycle-generation guard for viewer state, provided the bridge entry points and avatar-name callback remain on the viewer thread.

Changes applied in `hybridworld/inrealm_mode/inrealm_sl_host_bridge.h/.cpp`:
- Added `lifecycle_generation_` and `isLifecycleCurrent()`.
- Increment the generation on every initialize and shutdown. Async bridge work captures the generation and exits after each HTTP suspension if shutdown/reinitialization invalidated it.
- Guarded the delayed `LLAvatarNameCache::get()` callback and the coroutine wrappers for inventory, parcel instances, region scenes, copy/update/delete/rez and anchor commands.
- The parcel-instance loader checks the lifecycle after its initial fetch and after every per-asset download suspension; inventory checks after both HTTP suspensions.
- Parcel-instance, copy, delete and Rez responses also verify that the original parcel is still active after suspension, so an old parcel response cannot mutate the newly selected parcel's local scene. Update requests are server-side only and do not mutate local scene state on completion.
- `onAgentParcelChanged()` now invalidates the prior region-scene request immediately, including the no-region/no-parcel path. This complements the existing request-generation check.
- The environment-save coroutine does not capture or access the bridge and therefore does not need the bridge lifecycle token.

Important limits:
- This is a shutdown/reinitialize stale-work guard, not cancellation of the underlying HTTP request.
- The bridge is an `LLSingleton`; its `shutdown()` invalidates its operational lifetime but does not destroy the singleton object. Final singleton destruction ordering still needs confirmation against the complete viewer shutdown path (Firestorm's `LLCoros::cleanupSingleton()` explicitly pumps active fibers before other dependent singletons are torn down).
- The callback delivery thread for `LLAvatarNameCache::get()` was not independently verified in this pass. Confirm it is delivered on the viewer thread before treating the non-atomic generation field as fully thread-safe; if it can run on another thread, marshal it to the main thread or use an appropriate synchronized state.
- No Windows/MSVC compile or runtime teardown test has been run. This change must be compiled and tested with shutdown during each suspended request, then rapid shutdown/reinitialize and parcel crossing.

Source references inspected: Firestorm `indra/llcommon/llcoros.h/.cpp` on `Firestorm_7.2.5`, especially the `launch()` documentation/implementation and `cleanupSingleton()`.


### 8. OpenGL state isolation — partially repaired, context lifecycle still open

Changes applied to the InRealm renderers:
- GLB GPU upload now restores the previously bound VAO, array buffer, active texture unit and that unit's 2D texture binding. GLB drawing restores the previous program, VAO, unit-0 2D texture binding and active texture unit instead of forcing program/VAO zero.
- Terrain rendering now restores the caller's exact four-channel color write mask instead of unconditionally enabling all channels.
- The opaque seabed pass restores the caller's color mask and matrix mode. It also snapshots/restores texture unit 0's cached texture type/name (including mip-filter presence) and restores the previously active LL texture unit.
- Water rendering restores the caller's color mask and blend factors through `gGL.blendFunc()`, keeping the LLRender blend-factor cache in sync rather than resetting to an assumed alpha mode.
- Ocean FFT initialization and per-frame offscreen passes now save and restore draw and read framebuffer bindings independently. The per-frame pass also restores viewport, color mask, program, VAO, active texture and texture-unit bindings, plus depth/blend/cull/scissor enable states.

Verified against Firestorm 7.2.5 headers/source:
- `LLTexUnit::getCurrTexture()`, `getCurrType()`, `bindManual()`, `LLRender::getCurrentTexUnitIndex()` and `getTexUnit()` exist.
- `LLRender::eBlendFactor` exposes the blend factors used by the restore mapping, and `LLRender::blendFunc()` updates the renderer's cached blend factors.

Remaining concerns:
- GL object creation/deletion still needs an explicit valid-context and teardown policy; restoring bindings does not prove resource destruction is safe during context loss.
- The seabed pass still relies on Firestorm's UI shader bind/unbind lifecycle; verify this in a live render frame.
- Render ordering, HDR alpha behavior, FBO completeness and visual output have not been runtime-tested.
- No Firestorm Windows/MSVC compile has been run. Static delimiter checks passed for the three changed CPP files, but that is not a substitute for compilation.

Recommended next checks: build against the writable Firestorm 7.2.5 fork, then run with GL debug output while toggling InRealm, loading/unloading GLBs and terrain, crossing parcels, resizing the viewport, and shutting down while ocean resources exist.


### 9. GPU resource lifetime — partial cleanup improvements; viewer teardown remains unresolved

Changes applied:
- GLB GPU cache entries are now reconciled against the model keys still referenced by the scene builder's current item snapshot. Unreferenced pending TinyGLTF models are discarded, and unreferenced GPU models are retired outside the cache mutex.
- Retired GLB models delete their VAOs, VBOs, EBOs and unique texture IDs. Texture IDs are deduplicated because multiple primitives can share one glTF texture.
- If two uploads race for the same cache key and one loses insertion, the losing upload now deletes its newly allocated GPU objects instead of leaking them.
- Ocean shader initialization is all-or-nothing. If any FFT/ocean program fails to link, all programs that did link are deleted and the program handles are reset.

Static checks performed after the changes:
- Re-fetched both changed CPP files from `migration/firestorm-7.2.5`.
- C++ delimiter-balance checks for braces, parentheses and brackets passed for both files.
- Confirmed the GLB cache-pruning helper, live-key reconciliation and ocean partial-program cleanup are present in the fetched source.

Still unresolved (do not treat as fixed):
- GLB cache pruning executes from `InRealmSceneBuilder::renderAll()`; actual call frequency after leaving InRealm must be confirmed in the integrated viewer. If renderAll stops being called, stale cache objects remain until a later render call.
- Terrain `clearAll()/removeLayer()` currently issue GL deletes directly. Their callers must be proven to execute with the correct GL context current, or these deletes must be queued and drained from a render-context callback.
- Ocean FFT textures, framebuffers, VAOs, buffers and programs are process-global cached resources. They are reused across scene/parcel changes but currently have no explicit context-current release hook for viewer shutdown/context recreation.
- GLB and terrain shader programs are also process-global and lack explicit context teardown handling.
- The correct solution requires a verified Firestorm render-thread/context lifecycle hook. Do not add destructors that issue GL calls: C++ static destruction or renderer destruction may occur after the GL context is gone.
- No compile, GL debug-context run, context-loss test or viewer shutdown test has been performed.

Next integration task: identify the exact Firestorm callback that runs while the render context is current during viewer shutdown/context recreation, then route all deferred GL deletion through that callback. Until that hook is verified, the changes above are limited cleanup improvements, not a complete GPU lifecycle solution.


### 10. Explicit GPU teardown API and Firestorm shutdown hook identified

New explicit teardown functions were added:
- `releaseInRealmSceneBuilderGpuResources()`: clears pending GLB CPU entries, deletes all cached model VAOs/VBOs/EBOs and unique textures, deletes the GLB shader program, and resets shader state.
- `releaseInRealmTerrainGpuResources()`: deletes terrain mesh VAOs/VBOs/EBOs and the terrain shader program, then resets initialization/uniform state.
- `releaseInRealmWaterGpuResources()`: deletes all ocean surface/FFT programs, framebuffers, VAOs, VBOs/EBOs and FFT textures, then resets the complete ocean GPU state.
- `releaseInRealmGpuResources()` in the mode controller aggregates the three calls. The functions are deliberately explicit; no destructor or static destructor issues GL calls.

The Firestorm 7.2.5 shutdown order was checked directly:
- `LLAppViewer::cleanup()` calls `gViewerWindow->shutdownGL()` before deleting the viewer window.
- `LLViewerWindow::shutdownGL()` begins at `indra/newview/llviewerwindow.cpp` around line 2647 and performs GL-dependent cleanup before `gGL.shutdown()` around line 2694.
- The integration checklist now specifies including the InRealm controller header and calling `hybridworld::inrealm::releaseInRealmGpuResources();` at the beginning of `LLViewerWindow::shutdownGL()`, before `gSky.cleanup()` and `gPipeline.cleanup()`.

Important distinction: the teardown API and exact insertion point are prepared/documented in this migration repository, but the Firestorm source patch itself has NOT been applied because the writable Firestorm fork has not been supplied. Do not claim viewer shutdown now calls these functions until that patch is actually applied and built.

Static validation after these edits: all eight changed InRealm C++ headers/sources were fetched back from GitHub; braces, parentheses and brackets balance in every file. This is source-shape validation only, not compilation.


### 11. Terrain GL deletion is now deferred to the viewer render pass

A follow-up review found that `removeLayer()` and `clearAll()` could be reached from parcel/mode callbacks, while direct `glDelete*()` requires a current GL context. Terrain deletion was therefore changed:
- `removeLayer()` and `clearAll()` move retired VAO/VBO/EBO names into a pending-delete queue; they no longer issue GL calls.
- `processPendingGpuDeletes()` drains that queue from the renderer's render-frame path.
- `InRealmModeController::renderFrame()` drains pending terrain deletions before checking whether InRealm mode is active, so leaving the mode does not intentionally defer cleanup until re-entry.
- Final `releaseInRealmTerrainGpuResources()` drains the queue and releases all remaining terrain resources from the explicit shutdown hook.

Integration condition: the eventual Firestorm render hook must call `InRealmModeController::renderFrame()` every viewer frame (including Standard SL mode) while the GL context is current. If the hook is only called while InRealm is active, pending deletes will wait until the next active frame or final shutdown. This call frequency has not yet been verified in a writable Firestorm tree.

Static validation: updated terrain/controller headers and sources were fetched back from GitHub; braces, parentheses and brackets balance in all five checked InRealm C++ files. No compile or runtime result is claimed.
