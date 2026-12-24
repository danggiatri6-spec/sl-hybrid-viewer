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
