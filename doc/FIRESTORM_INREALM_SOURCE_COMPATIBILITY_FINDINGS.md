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
