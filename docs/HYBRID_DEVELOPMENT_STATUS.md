# HYBRID_DEVELOPMENT_STATUS

- **Upstream Commit**: `dafb28b207a4c0f96235a3789f289d5c843025a2`
- **Development Branch**: `hybridworld-dev`
- **Safety Checkpoint Tag**: `phase2-start-checkpoint`
- **Last Updated**: 2026-12-07

## Phase 2 Audit & Root-Cause Findings

1. **P1 Code & Render Pipeline Audit Fixes**:
   - Fixed `LLDrawInfo` filtering bug in `HybridWorldViewerBridge`: `LLDrawInfo` (`llspatialpartition.h:67`) does not contain `mFace`; replaced with `LLSpatialGroup` partition-type filtering (`PARTITION_VOLUME`, `PARTITION_TERRAIN`, `PARTITION_WATER`, `PARTITION_VOIDWATER`, `PARTITION_GRASS`, `PARTITION_TREE` hidden; `PARTITION_AVATAR`, `PARTITION_HUD`, `PARTITION_BRIDGE`, `PARTITION_HUD_PARTICLE` preserved; `PARTITION_CONTROL_AV` checked per-drawable for `isAttachment` / `getAvatarAncestor`).
   - Added alpha group filter in `pipeline.cpp` (`sCull->pushAlphaGroup`) and `LL::GLTFSceneManager::render` object filter in `gltfscenemanager.cpp`.
   - Verified `LLAgentCamera::getAvatarRootPosition()` (`llagentcamera.cpp:2156`) reads `gAgentAvatarp->mRoot->getWorldPosition()`, aligning with the `llvoavatar.cpp` presentation hook.
   - Fixed `HybridWorldSyncProtocol::deserialize` bug where `peer_remove` packets (which omit `position`/`rotation`) were rejected.
2. **P2 Windows Official Build Diagnosis (`AUTOBUILD_VSVER=170 unsupported`)**:
   - Inspected `autobuild_tool_source_environment.py:121-140` (`autobuild 3.10.2`): `autobuild` invokes `vswhere.exe -version [17.0,18.0) -products * -requires Microsoft.Component.MSBuild -utf8 -format json`.
   - Verified `vswhere.exe` returns `[]` because Visual Studio 2022 (`17.12.3` at `F:\Program Files\Microsoft Visual Studio\2022\Professional`) lacks `Microsoft.Component.MSBuild`, `Microsoft.VisualStudio.Component.VC.Tools.x86.x64` (MSVC v143), and Windows SDK.
   - Attempted official `setup.exe modify --quiet` (`logs/vs_installer_modify.log`), which exited with `5007` (`vs.willow.iselevated : False` — UAC elevation required).
3. **P5/P6 Non-Blocking C++ Sync Client & Verification**:
   - Implemented `HybridWorldSyncClient` (`hybridworld_sync_client.h/.cpp`) using WinSock2 (`ws2_32`) on a dedicated background thread (non-blocking for render thread).
   - Verified **two real C++ `HybridWorldSyncClient` instances** syncing over localhost WebSocket against `services/otherlife_sync/server.py` (`logs/m4_cpp_sync_test.log`).

## Phase Status Summary

| Phase | Status | Honest Evidence Level |
|---|---|---|
| M0 (Source Investigation) | **PASS** | Local `secondlife/viewer` commit `dafb28b207a4c0f96235a3789f289d5c843025a2` |
| M0.5 (Clean Viewer Baseline) | **BLOCKED** | VS2022 missing MSVC v143 + MSBuild + Win11 SDK; `setup.exe --quiet` requires UAC (`Exit 5007`) |
| M1 (Single-Player World Replacement) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` (20x enter/exit stress, glTF scene lifecycle, partition filter) + Viewer hooks audited & fixed |
| M2 (Dual-Coordinate Adapter) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` + `llvoavatar.cpp` / `pipeline.cpp` / `llagentcamera.cpp` verified |
| M3 (Local Movement & Physics) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` + `llviewerinput.cpp` / `llagent.cpp` hooks wired |
| M4 (Dual-Client Sync) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` + `RUNTIME TESTED` (both Python 2-client AND C++ 2-client WebSocket tests pass against `server.py`); full GUI Viewer `TWO CLIENT TESTED` blocked on M0.5 |
