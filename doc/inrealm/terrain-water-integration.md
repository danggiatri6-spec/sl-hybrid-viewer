# InRealm Terrain and Water Integration Contract

**Status:** Proposed Viewer integration contract  
**Target branch:** `develop`  
**Related backend contract:** [InRealm Terrain and Water Runtime Contract](https://github.com/danggiatri6-spec/inrealm/blob/main/docs/runtime/TERRAIN_WATER_RUNTIME_CONTRACT.md)

## 1. Goal

Add InRealm's independent terrain and water-volume semantics to the Hybrid Viewer without breaking native Second Life rendering or movement.

The InRealm scene must support:
- one canonical right-handed XYZ scene coordinate frame: X/Y horizontal, Z elevation;
- terrain at positive and negative elevations;
- land, seabed and underground surfaces through one terrain query/collision authority;
- a continuous ocean surface whose depth is derived from terrain elevation;
- multiple bounded water bodies (ocean/lake/pool) where the product requires them;
- avatar ground, wading, swimming, diving and seabed contact;
- local GPU water rendering, with configuration/state replicated rather than per-frame wave geometry.

This is an InRealm scene adapter, not a replacement for SL region terrain/water.

## 2. Existing Viewer facilities inspected

The current SL Viewer already contains useful rendering and terrain facilities:
- `LLVOWater` / `LLDrawPoolWater` provide the legacy SL water drawable and render-pool path.
- Water shaders consume environment water settings, wave directions/time and a water-height uniform.
- `LLDrawPoolTerrain`, `LLSurface` and region terrain classes provide SL terrain rendering/query facilities.
- `LLWorld::resolveLandHeightGlobal/Agent` and related APIs are tied to the SL region/land model.

These facilities are valuable references and may be reused selectively for materials, reflection/refraction, shader code and GPU resource patterns. They are not, by themselves, the InRealm runtime contract.

Important constraints observed:
- `LLVOWater` is constructed as a region-associated viewer object and initializes a 256-by-256 scale assumption.
- `LLWorld` resolves terrain through the loaded SL region collection.
- Existing water shader inputs include a single water-height/environment setting path.
- SL terrain and parcel assumptions must not leak into InRealm world/scene-local queries.

Therefore, do not attach InRealm water bodies to SL region water objects, and do not make SL `LLWorld` the source of truth for InRealm terrain elevation.

## 3. Required adapter boundary

Create an InRealm-owned runtime boundary in the HybridWorld/UVW scene layer. Exact class names should follow the existing branch conventions after implementation inspection, but responsibilities must remain explicit:

### Scene terrain query

A scene-local terrain provider exposes:
- height/elevation query at scene-local XY;
- surface normal/material classification;
- collision/ground support query;
- chunk availability and version;
- explicit `unknown/unloaded` result (never substitute zero elevation).

The provider consumes InRealm scene package/terrain chunk data. It must not call SL region terrain APIs for InRealm scene coordinates.

### Water-body registry/query

A scene-local water registry exposes:
- water-body identity and type;
- horizontal/spatial boundary membership;
- base surface elevation/model;
- visual/wave/optical profile references;
- current/environment parameters where present.

Water depth for terrain-bottomed water is derived from the shared terrain provider:
`depth = max(0, base_surface_z - terrain_height(x, y))`

Do not store or transmit `max_depth` as an independent water-body field. Do not build artificial depth layers or duplicate seabed meshes.

The query result must distinguish no body, outside boundary, above surface, submerged, and terrain-unavailable.

### Character movement bridge

The character controller consumes terrain collision and water-volume queries through one scene-local coordinate contract. It must classify body/capsule contact, not only the avatar root point.

Minimum states:
- dry/grounded;
- wading;
- swimming;
- diving (head/eye submerged for camera effects);
- grounded underwater (optional substate for seabed contact);
- falling/flying as supported by the existing controller.

Add transition hysteresis around the waterline to prevent state flicker. The controller must collide with the seabed and be able to swim back to land.

## 4. Rendering integration

Reuse appropriate SL water rendering techniques where practical:
- reflection/refraction buffers;
- normal-map detail;
- Fresnel response;
- sky/environment reflection;
- depth-aware fog/color;
- GPU wave animation.

However, the InRealm renderer must accept an explicit scene-local water-body instance and profile rather than reading only the global SL environment water setting. Multiple water bodies may have different profiles and surface elevations.

Rendering must:
- cull water bodies by scene visibility/AOI and camera frustum;
- use LOD for distant surfaces;
- avoid per-frame CPU mesh rebuilds for wave animation;
- use a stable base surface elevation for gameplay depth, even if visual waves displace the rendered surface;
- invalidate depth/optical caches when terrain or water-body versions change.

Do not assume that an SL region's fixed water plane or the current `LLVOWater` 256m scale is sufficient for arbitrary InRealm scenes.

## 5. Coordinate and unit rules

- InRealm scene-local coordinates are authoritative within the InRealm scene.
- Use the existing HybridWorld reversible scene/SL anchor transform only at the presentation/input boundary.
- Do not convert InRealm terrain heights to SL region height queries.
- Preserve negative terrain elevations through package loading, collision, rendering and serialization.
- All terrain, water and movement queries must declare their coordinate frame in names/types or API documentation.
- GLTF/Three.js Y-up asset and water-stamp data must be converted once at the import boundary with the same transform as the GLB (`x, y, z` → `x, -z, y`); scene-local terrain/water queries then remain X/Y-horizontal, Z-up. Never convert water positions a second time. The Viewer query header exposes `convertGltfYUpToInRealmZUp` so the water importer can use the exact same transform.

## 6. Versioning and multiplayer

The backend is the durable authority for terrain chunks and water-body definitions. The Viewer:
- loads terrain and water configuration by world/instance/region/cell;
- tracks terrain and water-body versions;
- invalidates collision/depth/render caches on version changes;
- renders waves locally from synchronized profile and world-time parameters;
- receives avatar transforms/movement states through the realtime protocol.

Never send per-frame wave vertices or shader animation values through multiplayer replication.

## 7. Implementation sequence

1. **Read-only scene query adapter:** expose terrain height/normal/collision and water-body membership from loaded local scene data; add unit tests for coordinate conversion and negative elevations.
2. **Derived-depth query:** calculate water depth from the scene terrain provider; test shallow/deep seabed and unloaded terrain behavior.
3. **Water volume and character integration:** boundary-aware body contact, wading/swimming/diving transitions, seabed collision and land re-entry.
4. **Water renderer adapter:** render one InRealm water body with existing GPU reflection/normal techniques but explicit scene-local parameters.
5. **Multiple bodies and LOD:** add independent profiles, culling and cache invalidation.
6. **Backend replication:** wire versioned terrain/water updates after the backend protocol and durable stores exist.

Do not mark later steps complete merely because the existing SL water renderer is present.

## 8.1 First code slice added

The first scene-local query primitive is now present:
- `indra/newview/llinrealmterrainquery.h/.cpp` defines a scene-local `TerrainProvider` interface and terrain samples with explicit availability, elevation and terrain version.
- `HeightfieldTerrainProvider` now loads, replaces and unloads square heightfield chunks, resolves negative scene coordinates with floor-based tile addressing, and samples elevations with bilinear interpolation.
- `TerrainChunkData` mirrors the backend chunk payload fields so a future HTTP/network adapter can hand decoded chunks directly to the provider.
- Chunk samples are rejected when dimensions, spacing or elevation values are invalid; unloaded chunks remain explicitly unavailable.
- Replacing a seabed chunk changes the derived water-depth result and exposes the new terrain version without changing water-body configuration.
- Negative elevations are valid values; non-finite elevations are rejected.
- `WaterBodyRegistry` supports global, elliptical, polygon and river-spline boundaries; overlapping bodies resolve by priority, then smallest footprint, then ID.
- River-spline samples interpolate surface elevation and flow speed/direction along the selected segment.
- `queryWaterDepth` resolves a water body, derives depth from its base surface and the shared terrain sample, and carries both water-body and terrain versions. No maximum-depth field is stored.
- Water-boundary exclusion and unavailable terrain are represented explicitly.
- Twenty-three TUT cases are registered and wired into the Viewer test target (the TUT source is included as an additional source file). They cover query semantics, provider forwarding, chunk loading/unloading, bilinear interpolation, negative chunk coordinates, chunk-edge selection, invalid data rejection, version replacement, lake/stream boundaries, deterministic overlap resolution and water-depth refresh after seabed edits.

This is a deliberately small query/value layer. It is not yet connected to scene chunk loading, collision, avatar movement, water rendering, or network replication. The tests are registered in CMake but still require a successful Viewer build/test run.

## 8. Acceptance criteria

- Native SL terrain and water rendering remain unchanged when not in an InRealm scene.
- InRealm scene terrain queries work for positive, zero and negative elevations without calling SL region terrain APIs.
- A seabed edit changes derived water depth without changing water-body configuration.
- A point outside a water boundary is not considered submerged.
- An unloaded terrain chunk returns unknown rather than zero or arbitrary deep water.
- The avatar can walk into the ocean, wade, swim, dive, contact the seabed and return to land.
- Two InRealm clients agree on water-body membership and terrain/water versions.
- Water animation is GPU-local and does not generate per-frame network replication.
- Multiple InRealm water bodies can use different surface elevations/profiles without changing native SL water settings.

## 9. Scope and validation note

This document is an integration contract, not an implementation claim. Existing SL rendering code is not proof that InRealm multi-water, terrain-derived depth, or swimming/diving support is complete. Code changes must be accompanied by Viewer build/tests and a two-client runtime test before the feature is considered delivered.
