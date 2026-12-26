# HYBRID_DEVELOPMENT_STATUS

- **Upstream Commit**: `dafb28b207a4c0f96235a3789f289d5c843025a2`
- **Development Branch**: `hybridworld-dev`
- **Checkpoints**: `phase2-start-checkpoint` (`8ea43a5`), `phase3-start-checkpoint` (`e2b9746`)
- **Last Updated**: 2026-12-07

## Project Direction Alignment (Product-Agnostic Hybrid Viewer)

- **Current Goal**: Build SL Hybrid Viewer's underlying compatibility, native fallback, and pluggable extension infrastructure without locking in any specific product (Otherlife), room-based spatial model, glTF-only world format, final physics model, or final SL Avatar control model.
- **Pluggable Backend Interfaces** (`indra/newview/hybridworld/hybridworld_interfaces.h`):
  - `IWorldSceneProvider` — swappable scene/asset backend (current `HybridWorldScene` is an experimental glTF provider)
  - `ILocomotionProvider` — swappable movement/physics backend (current `HybridWorldCharacterController` is an experimental kinematic provider)
  - `ISyncProvider` — swappable multiplayer sync backend (current `HybridWorldSyncClient` is an experimental WebSocket provider)
  - `HybridWorldController` owns these via `std::unique_ptr` with runtime replacement (`setSceneProvider`, `setLocomotionProvider`, `setSyncProvider`) and clean native SL fallback (`exitHybridWorld`, `onTeleportOrRegionChange`, `onSLDisconnect`).

## Current Status Summary

| Area | Status | Honest Evidence Level |
|---|---|---|
| M0 (Source Investigation) | **PASS** | Local `secondlife/viewer` commit `dafb28b207a4c0f96235a3789f289d5c843025a2` |
| Official Viewer Build (VS2022 / `ReleaseOS`) | **BLOCKED** | VS2022 (`17.12.3`) missing MSVC v143 + MSBuild + Win11 SDK (`logs/p1_build_check.log`); UAC required for installer |
| Pluggable Hybrid Infrastructure & Fallback | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` (`HybridWorldCoreTests`, including provider swap & 20x enter/exit); full Viewer runtime `BLOCKED` on MSVC |
| Experimental Sync Client & Server | **PARTIAL** | `IMPLEMENTED` + `UNIT TESTED` + `RUNTIME TESTED` (C++ 2-client & Python 2-client WS tests pass); full GUI Viewer `NOT TESTED` |
