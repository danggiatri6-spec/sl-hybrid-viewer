# InRealm Mode — Viewer Integration Boundary

**Document ID:** IR2-VIEWER-001  
**Version:** 1.0  
**Status:** Draft implementation contract  
**Date:** 2026-12-10

## 1. Purpose

Define the minimum native Viewer additions required for InRealm Mode. The Second Life Viewer remains the foundation; InRealm2 must not become a second Viewer.

## 2. Existing SL systems retained

Reuse the existing SL implementation for:
- Viewer Core and lifecycle.
- Camera and view controls.
- UI framework and input framework.
- Avatar, Inventory, wearables, attachments and animation.
- Audio and chat/social systems.
- Sky, sun, clouds, atmosphere and environmental lighting.
- Existing SL rendering infrastructure, shaders, texture/resource management and frame lifecycle.
- Existing SL Terrain and object rendering in both modes, except for the InRealm Terrain/Water surfaces explicitly supplied by the InRealm Scene.

Do not reimplement these systems for InRealm Mode.

## 3. New InRealm-specific Viewer components

Only add the minimum components:
1. `InRealmModeController`: reversible mode state and transition lifecycle.
2. `InRealmSceneClient`: authenticated Scene metadata and Terrain/Water data retrieval using the canonical InRealm API.
3. `InRealmTerrainAdapter`: maps authoritative InRealm heightfield/layer data into the native Viewer terrain render path.
4. `InRealmWaterAdapter`: maps authoritative InRealm water surfaces and water classification into the native Viewer water render path.

No new general-purpose renderer, camera, UI framework, Avatar runtime or audio engine is in scope.

## 4. Mode lifecycle

States:
- `SL`
- `ENTERING_INREALM`
- `INREALM`
- `EXITING_INREALM`
- `FAILED`

Transitions must be reversible. Any authentication, data, rendering or network failure must fail closed and restore normal SL presentation without changing SL Agent state.

The UI label is **InRealm Mode**. The former product label **Hybrid Mode** must not be shown to users. Internal historical class names can be migrated incrementally; do not perform a risky bulk rename as part of the first integration.

## 5. Spatial and Avatar isolation

The SL Agent remains authoritative for SL coordinates and movement at all times in this milestone.

InRealm Mode must not:
- Create an InRealm Avatar activity transform.
- Assign an InRealm coordinate to the SL Agent.
- Route InRealm input to SL movement/fly packets.
- Change SL Avatar collision, animation, appearance, wearables, attachments, HUD, Inventory or simulator presence.
- Create Avatar entities or Avatar replication messages in the InRealm runtime.
- Copy SL cache, appearance or attachment assets into InRealm.

InRealm Mode adds only mode switching plus InRealm Terrain and Water rendering. It does not introduce a separate InRealm object-rendering subsystem in this milestone. Scene Terrain/Water rendering is presentation/data work only and does not become an Avatar locomotion or collision system.

## 6. Terrain data consumption

- Terrain is addressed by Scene, layer and chunk.
- Every layer has a stable ID, reference elevation, vertical edit range, chunk dimensions and monotonically increasing version.
- The Viewer fetches authoritative chunks through authenticated InRealm APIs.
- Durable runtime events invalidate local caches by layer/chunk/version; large heightfields are fetched over the authenticated API rather than broadcast without bounds.
- The Viewer must reject malformed, stale or out-of-range data.

## 7. Water data consumption

- Each layer may define its own water surface elevation and water-body metadata.
- Water is visible only where terrain elevation is below the configured surface.
- Terrain above the water plane is dry.
- Inland water (river/lake) and surrounding ocean are distinct water classifications/material/render paths.
- Water depth/visibility derived caches are keyed by terrain version and water configuration version.
- A terrain update invalidates dependent water-depth/visibility data for affected chunks.

## 8. Rendering integration

- Use the existing SL render frame lifecycle, camera matrices, resource management and compatible render targets.
- Do not replace SL sky/environment, camera or core rendering.
- InRealm Terrain/Water adapters must be isolated and enabled only for the selected InRealm Scene. Normal SL Terrain and object rendering must remain intact; do not hide, filter, or replace SL object partitions as a side effect of entering InRealm Mode.
- No changes to the native SL rendering result are permitted when InRealm Mode is inactive.
- Render ordering, depth behavior, alpha policy and water shader compatibility must be verified against the actual Viewer pipeline; do not infer correctness from source call placement alone.

## 9. Acceptance tests

- SL Mode rendering and interaction regression.
- Enter/exit/failure/disconnect/teleport transitions.
- Avatar transform, movement packets, animation, appearance and Inventory invariance.
- Multi-layer terrain elevation and chunk-version handling.
- Water surface above/below terrain behavior.
- Inland river/lake versus surrounding ocean classification.
- Terrain update invalidates dependent water caches.
- Windows Viewer build and in-world render validation.

---
**End of Viewer Integration Boundary**
