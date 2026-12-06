# HYBRID_DEVELOPMENT_STATUS

- **Upstream Commit**: `dafb28b207a4c0f96235a3789f289d5c843025a2`
- **Development Branch**: `hybridworld-dev`
- **Checkpoints**: `phase2-start-checkpoint` (`8ea43a5`), `phase3-start-checkpoint` (`e2b9746`)
- **Last Updated**: 2026-12-07

## Phase 3 Summary

- **P0/P1 (VS2022 & Official Build)**: Re-verified `vswhere.exe -requires Microsoft.Component.MSBuild` still returns `[]` and `autobuild configure -c ReleaseOS` fails with `AUTOBUILD_VSVER=170 unsupported` (`logs/p1_build_check.log`). Full Viewer linking & GUI runtime remain **BLOCKED** until MSVC v143 + MSBuild + Win11 SDK are installed via elevated Visual Studio Installer.
- **P2 (Avatar Safety & Bridge Hardening)**: Hardened `HybridWorldViewerBridge::shouldRenderSpatialGroup` (`hybridworld_viewer_bridge.cpp`) to inspect `PARTITION_BRIDGE` via `asBridge()->mDrawable->getVObj()` with safe-default preserve (`true`) when unclassifiable.
- **P3 (Independent glTF Scene)**: Verified `GLTFSceneManager::render(Asset&, U8)` (`gltfscenemanager.cpp:638-745`) renders `Asset` independently of `LLViewerObject`/`mObjects`; updated `HybridWorldScene` (`hybridworld_scene.cpp`) to render both standard and `MULTI_UV` PBR variants and tested scene switching & `onSLDisconnect` cleanup.
- **P5 (C++ SyncClient & Main-Loop Integration)**: Added auto-reconnect backoff, WebSocket Ping/Pong keepalive, and throttled `stepFrame` state broadcast in `HybridWorldSyncClient` / `HybridWorldController`; wired `stepFrame` and `onSLDisconnect` into `indra/newview/llappviewer.cpp` (`idle` & `cleanup`).
- **P7 (Stability & Automated Tests)**: Expanded `test_hybridworld.cpp` (scene switching, `onSLDisconnect` cleanup, 20x enter/exit) and `test_cpp_sync_client.cpp` (5x connect/disconnect thread cleanup + auto-reconnect toggle).

## Phase Status Summary

| Phase | Status | Honest Evidence Level |
|---|---|---|
| M0 (Source Investigation) | **PASS** | Local `secondlife/viewer` commit `dafb28b207a4c0f96235a3789f289d5c843025a2` |
| M0.5 / Phase 3 P1 (Clean Viewer Build) | **BLOCKED** | Missing MSVC v143 + MSBuild + Win11 SDK (`logs/p1_build_check.log`) |
| M1 (Single-Player World Replacement) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED`; full GUI Viewer runtime `BLOCKED` on M0.5 |
| M2 (Dual-Coordinate Adapter) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED`; full GUI Viewer runtime `BLOCKED` on M0.5 |
| M3 (Local Movement & Physics) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` + `llappviewer.cpp` / `llviewerinput.cpp` wired; GUI runtime `BLOCKED` on M0.5 |
| M4 (Dual-Client Sync) | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` + `RUNTIME TESTED` (C++ 2-client & Python 2-client WS tests pass); 2 GUI Viewers `NOT TESTED` (blocked on M0.5) |
