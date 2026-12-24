# InRealm module recovery inventory

Date: 2026-12-24
Branch: migration/firestorm-7.2.5

## Scope

This document records source-level findings from the two tracked InRealm implementation files. It does not claim that either module currently builds or that Firestorm integration has started.

## Source files inspected

- `hybridworld/inrealm_mode/inrealm_scene_builder.cpp`
- `hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp`

Both files include a corresponding header that is absent from the tracked repository tree:

- `inrealm_scene_builder.h`
- `inrealm_sl_host_bridge.h`

A repository-scoped GitHub code search for `InRealmSceneBuilder`, `InRealmSlHostBridge`, `InRealmHudBannerState`, and `SceneBuilderItem` did not locate recoverable header definitions.

## Scene builder interface inventory

The implementation defines these `InRealmSceneBuilder` methods:

- `setAnchorPosition`, `anchorPosition`
- `loadCloudModel`, `clearCloudModels`
- `addLocalGlb`, `addPlaceholder`, `attachGlbToSelected`
- `removeSelected`, `duplicateSelected`, `siblingIndicesForSelected`, `isSelectedCopyable`
- `setCloudInstanceId`, `setCloudItemMetadata`
- `updateItemTransformById`, `removeItemById`
- `selectIndex`, `selectedIndex`
- `moveSelected`, `rotateSelectedYaw`, `scaleSelected`, `moveSelectedToWorld`
- `itemsSnapshot`, `renderAll`
- `buildManifestJson`, `exportLayoutJson`, `saveAndPublishSceneAsync`

The implementation also depends on a `SceneBuilderItem` data type (used by the host bridge) and GLB/model state. The exact public data layout and private class members must be recovered from all member accesses and call sites before authoring the header.

## SL host bridge interface inventory

The implementation defines these `InRealmSlHostBridge` methods:

- Identity/network: `buildSlIdentityHeaders`, `initialize`, `shutdown`
- Inventory and parcel data: `fetchInventoryAsync`, `fetchParcelInstancesAsync`, `onAgentParcelChanged`, `fetchAndApplyParcelLayersAsync`, `loadDownloadedLayerAssets`, `inventorySnapshot`, `rezInventoryItemAsync`
- Visibility and native-world policy: `shouldRenderObject`, `shouldRenderObjectBoundsAgent`, `shouldRenderAvatar`, `shouldRenderSlNativeWater`, `shouldRenderSlNativeTerrain`, `shouldRenderSlNativeSky`
- Render integration: `renderSkyPass`, `syncNativeOceanHeight`, `renderWorldPass`, `renderPostAlphaPass`
- Parcel-instance editing: `copyParcelInstanceAsync`, `updateParcelInstanceAsync`, `deleteParcelInstanceAsync`
- Mode and HUD: `exitToStandardSlManually`, `enableInRealmModeManually`, `toggleModeManually`, `updateViewerHudBanner`
- Chat gateway: `handleChatCommand`, `applyAnchorChatCommandAsync`

The implementation additionally relies on externally defined ocean/terrain/environment functions, viewer classes, parcel/region APIs, OpenSSL, Boost.JSON, and several internal state structures. These dependencies must be mapped against the target Firestorm revision rather than assumed API-compatible.

## Build and integration blockers

1. Both required class headers are missing.
2. The source files are not registered in the target viewer CMake source lists (per the earlier migration audit).
3. No InRealm initialization or render-hook wiring is present in `llappviewer.cpp` (per the earlier migration audit).
4. The bridge implementation references rendering/environment helpers outside the two class implementations. Those helpers and their owning translation units need a dependency map.
5. Firestorm 7.2.5 is a separate code baseline; SL viewer APIs and build definitions must be checked at each integration point.

## Safe recovery sequence

1. Inventory every class member access, constructor/destructor requirement, shared struct, enum, callback type, and cross-translation-unit symbol.
2. Inspect all call sites in the InRealm repository and compare the referenced viewer APIs with Firestorm 7.2.5.
3. Author complete headers from verified implementation and call-site evidence, not guessed declarations.
4. Compile the modules in isolation within a Firestorm checkout; fix API drift before registering runtime hooks.
5. Add CMake source registration and minimal initialization behind a disabled-by-default feature gate.
6. Add render/visibility hooks incrementally and run build plus login/regression checks after each stage.

## Status

- Source inspection: complete for the two implementation files.
- Header recovery: not yet performed.
- Firestorm source checkout or fork: not created by this change.
- CMake integration: not performed.
- Runtime hooks: not performed.
- Windows/MSVC build: not run.

This inventory is a recovery aid, not a build-ready implementation or a claim of migration completion.


## Additional dependency findings (second pass)

### Candidate class storage inferred from implementation member access

The scene-builder implementation accesses these member-like identifiers:

- `anchor_pos_`
- `items_`
- `mtx_`
- `next_id_`
- `obj_`
- `selected_index_`

This is only a candidate list. Each identifier still needs its exact type, ownership, initialization, and synchronization semantics checked against every access before the class declaration is written.

The host-bridge implementation accesses these class storage identifiers:

- `self_avatar_id_`
- `sl_username_`
- `viewer_secret_`
- `cloud_api_base_`
- `inventory_mtx_`
- `inventory_items_`
- `inventory_updated_callback_`
- `active_parcel_uuid_`
- `scene_builder_`
- `builder_updated_callback_`
- `gateway_token_`
- `initialized_`
- `parcel_changed_conn_`
- `parcel_request_generation_`

The exact types are not safely inferable from names alone. In particular, the parcel callback connection type and callback signatures must match the Firestorm/LL signal API in the target branch.

### Types defined only inside the host-bridge translation unit

The bridge CPP locally defines helper state/data structures including:

- `FloorLayerInfo`
- `FloorState`
- `LiveEnvState`
- `SkyDomeGlState`
- `WorldFilterGlState`

These are translation-unit-local implementation details unless call-site inspection proves otherwise; they should not be moved into public headers without a concrete need.

### External rendering/environment symbol dependency list

The bridge declares or calls these cross-module functions:

- Ocean controls: `setLiveOceanWaveHeight`, `setLiveOceanWaveSpeed`, `setLiveOceanFoamScale`, `setLiveOceanShoreWidth`, `setLiveOceanOpacity`, `setLiveOceanReflectivity`, `setLiveOceanWaterHue`, `setLiveOceanSkySync`, `setLiveOceanGlassSea`, `getLiveOceanGlassSea`, `setLiveOceanSeabedEnabled`, `getLiveOceanSeabedEnabled`, `getLiveOceanColorTuning`, `getLiveOceanTuningSnapshot`, `setLiveOceanEnvironment`, `applyLiveOceanPreset`
- Terrain: `setInRealmGroundBiome`
- Vertical visibility/audio: `isRegionZWithinVerticalBand`, `isRegionZRangeWithinVerticalBand`, `updateFloorStreamAudio`
- Render/filter hooks: `renderInRealmWorldFilter`, `shouldRenderSlAvatar`, `shouldRenderSlObject`

The repository tree currently contains only the two InRealm CPP implementation files and the inventory floater XML under the InRealm paths. Therefore the ocean/terrain/filter/visibility symbols need to be classified carefully: some are implemented as local free functions in the bridge CPP, while the live-ocean and ground-biome APIs appear as external declarations whose definitions must be found in the wider viewer source or recovered as separate modules. They must not be stubbed with no-op implementations merely to silence the linker.

### Build implication

The two CPP files are not a self-contained feature package. Even after restoring their headers, they will still require:
- all external live-ocean/terrain implementations or a deliberately scoped temporary feature gate;
- a defined owner and call path for the render/filter functions;
- the shared data contract for scene items, inventory entries, and HUD banner state;
- verified Firestorm API compatibility for parcel callbacks, HTTP/coroutine helpers, environment APIs, and rendering state.

No CMake registration or code changes were made as part of this second-pass inspection.


## Firestorm 7.2.5 API spot-check

The first Firestorm compatibility spot-check compared the bridge's parcel-change subscription against the selected Firestorm branch:

- InRealm calls `gAgent.addParcelChangedCallback(...)` and stores/disconnects the returned connection.
- Firestorm 7.2.5 `indra/newview/llagent.h` declares `parcel_changed_callback_t` as `std::function<void()>` and exposes `boost::signals2::connection addParcelChangedCallback(parcel_changed_callback_t)`.
- Result: this particular parcel-change callback use is API-compatible at the declaration level; do not rewrite it unnecessarily.

Firestorm 7.2.5 `indra/newview/llviewerparcelmgr.h` also retains the bridge-used `LLViewerParcelMgr::getInstance()->getAgentParcel()` accessor.

The Firestorm CMake file defines `viewer_SOURCE_FILES` near line 88 and has a Firestorm-maintainer insertion marker near the top of the list. This is the appropriate integration area for a later minimal source registration; no CMake edit is made until the missing headers and external symbols are resolved.

This spot-check is deliberately narrow. It does not establish compatibility for HTTP adapter overloads, environment settings, GL state APIs, texture/audio calls, or the remaining viewer methods.


## Firestorm 7.2.5 API compatibility pass (HTTP, coroutines, environment)

The earlier HTTP-header path uncertainty is resolved: in the selected Firestorm branch the header is `indra/llmessage/llcorehttputil.h` (not `indra/llcorehttp/llcorehttputil.h`). The matching implementation is `indra/llmessage/llcorehttputil.cpp`.

Verified declarations in Firestorm `Firestorm_7.2.5`:

- `HttpCoroutineAdapter::postRawAndSuspend(request, url, BufferArray::ptr_t, options, headers)` exists.
- `HttpCoroutineAdapter::getRawAndSuspend(request, url, options, headers)` exists.
- `HttpCoroutineAdapter::putAndSuspend(request, url, const LLSD&, options, headers)` exists.
- `HttpCoroutineAdapter::HTTP_RESULTS`, `HTTP_RESULTS_RAW`, and `getStatusFromLLSD(const LLSD&)` exist.
- `LLCoros::instance().launch(prefix, callable)` exists and accepts the lambda-callable form used by InRealm.
- `LLCoros::on_main_coro()` exists.

Result: the InRealm HTTP and coroutine call shapes inspected so far are declaration-compatible with this Firestorm baseline. This is not a full semantic/lifetime audit: the bridge launches several lambdas capturing `this`, so shutdown/cancellation ownership still needs explicit review before runtime enablement.

Environment API findings:

- Firestorm `llenvironment.h` exposes `LLEnvironment::instance().getCurrentSky()` and `LLSettingsSky::ptr_t`, matching the bridge's use in `renderSkyPass()`.
- The header also exposes `getCurrentWater()`, environment setters, and fixed sky/water accessors. No evidence yet shows the bridge directly calls those setter APIs.
- The bridge intentionally reads the native SL sky's sun direction/diffuse values; it does not replace the native sky. This matches the stated integration policy.

Unresolved dependency findings:

- Repository-scoped search in the Firestorm 7.2.5 codebase did not find definitions for `setLiveOceanWaveHeight` or `renderInRealmWorldFilter`. These are InRealm-specific external functions, not Firestorm APIs.
- The bridge's ocean/ground-biome declarations therefore remain unresolved in the tracked InRealm source package. The ocean implementation and its render owner must be recovered as source modules; no placeholder stubs should be added.
- The bridge directly uses raw OpenGL calls for its sky-dome and post-process programs. The presence of Firestorm's GL headers alone does not establish render-pipeline safety; state restoration, context lifetime, shader profile, and hook placement still require integration review.
- Audio uses `gAudiop->startInternetStream()` / `stopInternetStream()`; declaration and behavior still need a focused API/lifecycle check.

This pass updates the compatibility map only. No headers, CMake entries, render hooks, or runtime code were changed.


## Firestorm 7.2.5 API compatibility pass (audio and GL)

Further repository-scoped checks confirm:

- `LLAudioEngine` declares `startInternetStream(const std::string&)` and `stopInternetStream()`; the bridge's direct `gAudiop` calls match those declarations.
- Firestorm also has a higher-level `LLViewerAudio::startInternetStreamWithAutoFade()` / `stopInternetStreamWithAutoFade()` path used by parcel audio. The InRealm direct calls bypass that fade/parcel-audio coordination layer. This is a behavioral integration risk: entering/leaving a floor audio zone may replace or stop ordinary parcel music, and the final design should coordinate with `LLViewerAudio` rather than assuming the low-level calls are isolated.
- Firestorm's GL implementation uses and dynamically loads vertex-array entry points such as `glBindVertexArray`, and its viewer code uses `LLGLState`, `LLGLDepthTest`, and `gGL.setColorMask()`. This confirms the relevant GL facilities exist in the baseline, but does not validate InRealm's raw GL state save/restore against Firestorm's render pipeline or supported GL profiles.

Compatibility status now:
- HTTP adapter declarations: compatible for the inspected overloads.
- Coroutine launch/main-coro declarations: compatible.
- Native environment current-sky read: compatible.
- Low-level audio stream method declarations: compatible; parcel-audio interaction unresolved.
- Raw GL facility availability: present; render-hook/state correctness unresolved.
- InRealm ocean/biome/filter implementation symbols: still missing from the inspected tracked feature package and not found by Firestorm code search.

No source code or build files were changed in this pass.


## Recovered module sources and interface cross-check (2026-12-24)

The missing interface/source files were located on the existing branch `feat/inrealm2-host-bridge-integration`; they were not actually lost from the repository. The migration branch had been created from `develop`, which contained only the two later `.cpp` files and one inventory floater XML. The source branch contains the matching module family.

Recovered into `migration/firestorm-7.2.5` without changing the existing two implementation files:

- Headers: `inrealm_mode_types.h`, `inrealm_parcel_filter.h`, `inrealm_terrain_renderer.h`, `inrealm_water_renderer.h`, `inrealm_asset_loader.h`, `inrealm_mode_controller.h`, `inrealm_scene_builder.h`, and `inrealm_sl_host_bridge.h`.
- Implementations: `inrealm_parcel_filter.cpp`, `inrealm_terrain_renderer.cpp`, `inrealm_water_renderer.cpp`, `inrealm_asset_loader.cpp`, and `inrealm_mode_controller.cpp`.

Source provenance for these recovered files is branch `feat/inrealm2-host-bridge-integration` at commit `bd17e32e90f9ddc4a45e2b14a3f5bbd3f7aca945`. The current migration branch's `inrealm_scene_builder.cpp` and `inrealm_sl_host_bridge.cpp` were deliberately retained because they are the selected `develop` versions being migrated.

Interface consistency checks against the retained implementation files:

- All class storage identifiers used by `InRealmSlHostBridge` are present in the recovered bridge header.
- The retained bridge implementation defines `handleChatCommand(const std::string&, int32_t)`, which was absent from the source-branch header; the restored header was amended to declare it.
- The retained scene-builder implementation uses the recovered `SceneBuilderItem` and member storage declarations consistently.
- The recovered scene-builder header declares `isSelectedDeletable()`, but the retained `inrealm_scene_builder.cpp` has no corresponding definition. No use has yet been established. Before enabling this module in the build, either confirm it is intentionally unused and remove the declaration, or recover the matching implementation.
- The water renderer defines the ocean control functions referenced by the retained bridge; the terrain renderer defines `setInRealmGroundBiome()`. These were the major previously unresolved rendering symbols.

Important: this is source recovery, not yet Firestorm integration. The recovered renderer/asset-loader/controller sources have not yet passed a Firestorm 7.2.5 compile/API check. No CMake source registration or viewer render hooks have been added. Do not treat this recovery as a successful build.


## Firestorm TinyGLTF integration adjustment

Firestorm 7.2.5 already compiles `indra/newview/gltf/llgltfloader.cpp` into `viewer_SOURCE_FILES`. That translation unit defines `TINYGLTF_IMPLEMENTATION` and the STB implementation macros for the viewer. The InRealm scene builder originally defined `TINYGLTF_IMPLEMENTATION` again and included the legacy bare header path. This would risk duplicate TinyGLTF/STB implementation symbols and does not match Firestorm's include convention.

The migration branch's `inrealm_scene_builder.cpp` was therefore adjusted to:
- include `tinygltf/tiny_gltf.h`, matching Firestorm's own sources;
- rely on Firestorm's existing `llgltfloader.cpp` implementation rather than defining `TINYGLTF_IMPLEMENTATION` a second time.

Firestorm's `indra/cmake/TinyGLTF.cmake` configures the prebuilt TinyGLTF dependency, and `indra/newview/CMakeLists.txt` includes `gltf/llgltfloader.cpp` in the viewer source list.

## Next build integration boundary

The recovered source module can now be registered as viewer source files, but the actual Firestorm repository is `FirestormViewer/phoenix-firestorm`, branch `Firestorm_7.2.5`. The linked GitHub connection has read permission but not push permission for that upstream repository. The current working branch remains in `danggiatri6-spec/sl-hybrid-viewer`, which is still based on the legacy viewer tree; it is not a Firestorm source checkout.

Therefore, do not edit the legacy repository's `indra/newview/CMakeLists.txt` as though it were Firestorm's. The Firestorm-side integration patch must be applied in a writable Firestorm fork/checkout. The intended minimal source registration, after copying `hybridworld/inrealm_mode/` to the Firestorm repository root, is to append these seven translation units to Firestorm's `viewer_SOURCE_FILES`:

- `../../hybridworld/inrealm_mode/inrealm_asset_loader.cpp`
- `../../hybridworld/inrealm_mode/inrealm_mode_controller.cpp`
- `../../hybridworld/inrealm_mode/inrealm_parcel_filter.cpp`
- `../../hybridworld/inrealm_mode/inrealm_scene_builder.cpp`
- `../../hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp`
- `../../hybridworld/inrealm_mode/inrealm_terrain_renderer.cpp`
- `../../hybridworld/inrealm_mode/inrealm_water_renderer.cpp`

The viewer target already links the principal required libraries (`llaudio`, `llimage`, `llmessage`, `llprimitive`, `llrender`, `llcorehttp`, `llcommon`, and related viewer libraries). This is only the source-list proposal; compile diagnostics must determine whether additional Firestorm-specific adaptation is needed. Runtime hooks are intentionally not part of this first build-registration step.
