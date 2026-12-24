# Firestorm 7.2.5 migration audit

Date: 2026-12-24

## Decision

Use the official Firestorm `Firestorm_7.2.5` source branch as the first integration baseline. Keep the existing `sl-hybrid-viewer` repository and its `develop` branch unchanged. This branch is an audit/staging branch only; it is not a Firestorm source checkout.

- InRealm source repository: `danggiatri6-spec/sl-hybrid-viewer`
- InRealm baseline branch: `develop`
- InRealm baseline commit: `bf370582f5e35160d9eff918a91eb2f913e7d7c5`
- Firestorm repository: `FirestormViewer/phoenix-firestorm`
- Firestorm baseline branch: `Firestorm_7.2.5`
- Firestorm baseline commit: `4ac201fdc56127de27de34567286885f4e75d194`
- Release identity: Firestorm 7.2.5.81788

## Verified repository findings

### InRealm files currently tracked

The recursive tree for the InRealm repository's `develop` commit contains these InRealm-specific paths:

- `hybridworld/inrealm_mode/inrealm_scene_builder.cpp`
- `hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp`
- `indra/newview/skins/default/xui/en/floater_inrealm_inventory.xml`

The two C++ files include `inrealm_scene_builder.h` and `inrealm_sl_host_bridge.h` respectively, but neither header exists in the tracked repository tree. The implementation therefore cannot be treated as a complete, buildable module in its current committed form.

### Build integration is absent

In `indra/newview/CMakeLists.txt` on `develop`:

- There are no source-list entries for either InRealm C++ file.
- There are no references to `hybridworld` or `inrealm_mode`.
- The file does include the viewer's existing ThreeJS/glTF-related build components, but that does not automatically compile the external `hybridworld` sources.

The `indra/newview/llappviewer.cpp` file on `develop` contains no InRealm or hybridworld references. A dedicated `LLInRealmState` / `LLInRealmSessionOwner` implementation was not found in the tracked tree.

### Firestorm comparison

The official Firestorm 7.2.5 branch and its `indra/newview/CMakeLists.txt` were inspected. Firestorm's CMake source list is not interchangeable with the current repository's source list: the InRealm integration must be applied against Firestorm's own tree and APIs, not by copying line offsets or replacing Firestorm files with the older viewer files.

## Migration sequence

1. Create a separate working checkout/repository from Firestorm `Firestorm_7.2.5`; do not overwrite the current InRealm repository.
2. Restore/complete the missing InRealm headers and identify the exact public interfaces used by the two implementation files.
3. Move or adapt the InRealm implementation into Firestorm's `indra/newview` module layout, with explicit source/header registration in Firestorm's `indra/newview/CMakeLists.txt`.
4. Port the scene-builder and SL-host bridge separately. Resolve Firestorm API differences at compile time rather than bulk-copying the old viewer's `llappviewer.cpp`.
5. Add lifecycle hooks for startup, region/parcel changes, agent movement, render-thread upload, and shutdown. Ensure GL resources are released while the GL context is valid.
6. Add the InRealm menu/settings and inventory floater only after the underlying module compiles.
7. Build Windows x64 first, then test login, teleport, parcel changes, avatar movement, camera controls, scene loading, vertical/horizontal visibility bounds, audio stream boundaries, and exit/re-entry cleanup.

## Acceptance gates

- No modifications to the original `develop` branch.
- A clean Firestorm-based build before enabling InRealm by default.
- InRealm disabled by default and opt-in per session/parcel.
- No GL resource leaks or stale scene/audio state after teleport, region change, or logout.
- Standard SL movement, camera, search, inventory, build, and parcel workflows remain functional.
- Privacy bounds are enforced consistently for avatars, objects, and scene assets.

## Current status

Audit completed. No Firestorm source files have been changed and no build has been run in this environment. The next implementation task is to recover/author the two missing headers and extract the interfaces required by the scene builder and host bridge, then apply those modules to a dedicated Firestorm source checkout.
