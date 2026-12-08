# InRealm / SL Renderer Compatibility Boundary

Status: architecture contract for the HybridWorld Viewer integration branch.
Scope: renderer ownership, asset compatibility, and shared GPU pipeline boundaries.
This document does not claim that the listed renderer integrations are implemented or validated.

## 1. Decision

InRealm should reuse the Second Life Viewer rendering systems for SL-compatible content.
InRealm must not create a second general-purpose renderer for avatars, furniture, buildings,
plants, or ordinary scene props.

The only first-party world-rendering domains that InRealm owns independently are:

- terrain / land surface (including cliffs, caves, underground surfaces, and seabed);
- water bodies (ocean, lake, pool, and underwater presentation).

"SL-compatible" means preserving the Viewer-supported asset and appearance semantics where
the source content is available. It does not require pixel-identical output, nor does it make
the SL Region or SL simulator authoritative for InRealm world data.

## 2. Ownership matrix

| Domain | Renderer / subsystem owner | Required rule |
| --- | --- | --- |
| SL avatar appearance, wearables, skin, hair, rigging and animation | Existing SL Viewer avatar pipeline | Reuse existing avatar, skeleton, skinning, attachment and animation systems. Do not create an InRealm avatar renderer for SL avatars. |
| SL legacy primitives and sculpt/mesh content | Existing SL Viewer object / mesh pipeline, reached through an explicit InRealm compatibility adapter where needed | Preserve supported geometry, face/material assignment, texture transforms and object appearance. Do not silently reinterpret an SL object as a generic InRealm box. |
| SL mesh assets and glTF materials | Existing Viewer mesh / GLTF material and shader pipeline | Reuse existing material binding, texture fetch, shader variants, alpha modes and GPU resource management. |
| SL textures, normal/specular maps and materials | Existing Viewer texture and material systems | Reuse existing texture lifecycle and material semantics; avoid parallel texture caches unless a documented isolation requirement exists. |
| SL-compatible local lights, projectors, glow and environment presentation | Existing Viewer lighting / pipeline systems | Reuse supported Viewer light and post-process behavior. InRealm-specific environment values may feed the shared systems through adapters. |
| InRealm-created generic primitives | Existing Viewer GPU and material pipeline | Primitive geometry may be InRealm-authored, but its draw/material path must converge on the same shared pipeline as compatible scene geometry. |
| InRealm terrain, land surface and seabed | InRealm Terrain Renderer | Owns heightfield/chunk geometry, terrain material layers, terrain LOD and terrain collision presentation. It must participate in the shared depth, lighting, shadow and visibility contracts. |
| InRealm ocean, lakes, pools and underwater surface | InRealm Water Renderer | Owns water-body boundaries, surface elevation, waves, reflection/refraction and underwater effects. It must use shared scene depth and coordinate conventions. |
| Parcel boundaries, ownership and land overlays | InRealm land/parcel presentation layer | Parcel data is not terrain geometry. Draw boundaries/selection overlays through shared Viewer overlay/render facilities; parcel borders must not split terrain meshes. |

## 3. Shared pipeline contract

The SL-compatible path and the InRealm terrain/water path are separate producers of renderable
content, not separate graphics engines. They must agree on:

1. **Coordinate conversion** — all world-space positions presented to the shared scene pipeline
   use the active InRealm scene coordinate contract. SL coordinates are converted at the
   compatibility boundary; no renderer may apply the conversion twice.
2. **Camera and view state** — use the same active camera, view/projection matrices, clipping
   conventions and frame lifecycle.
3. **Depth** — opaque geometry writes to the shared depth buffer. Terrain, furniture, avatars,
   and water must occlude one another consistently.
4. **Lighting and shadows** — use shared scene lighting/shadow resources and compatible
   material inputs. A terrain or water feature may add domain-specific lighting, but must not
   create a competing global lighting model.
5. **Transparency** — use a coordinated transparent pass/order and shared depth testing.
   Water, glass, foliage, avatar alpha surfaces and SL transparent faces must not each invent
   incompatible blend/depth policies.
6. **GPU lifetime** — use Viewer-owned GPU resource abstractions and obey context loss,
   device reset, scene unload and deferred destruction rules.
7. **Visibility** — share frustum/culling and scene visibility decisions where possible.
   Domain-specific terrain chunk or water-body culling may refine, not contradict, the common
   camera visibility result.
8. **Picking** — use one scene-space ray contract. Terrain, water interaction surfaces,
   SL-compatible objects and InRealm entities must return comparable scene-space hit data.

The implementation should extend existing Viewer render passes and material systems rather
than create a parallel renderer framework or duplicate global state.

## 4. World-data boundary

Renderer reuse does not imply world-data reuse.

- InRealm Runtime remains authoritative for InRealm entities, terrain chunks, water bodies,
  parcel ownership/permissions and multiplayer state.
- SL remains authoritative for SL-native presence and SL content while connected to SL.
- The Viewer compatibility adapter translates supported SL content into renderable inputs;
  it must not make SL Region terrain or parcel data the authority for the InRealm world.
- InRealm terrain chunks are independent of parcel boundaries. A parcel may cross terrain
  chunk boundaries, and terrain chunks may contain multiple parcels.
- Seabed is ordinary terrain geometry. Water depth is derived from water-surface elevation
  minus terrain elevation; a separate fixed ocean-depth field is not introduced.
- A water body's boundary determines where water exists. Avatar Z relative to sea level alone
  is not sufficient to classify a character as swimming or underwater.

## 5. Asset compatibility rules

- Prefer the existing Viewer implementation for every SL asset class it already supports.
- If an SL asset class is not currently renderable outside its normal SL object lifecycle,
  add a narrow adapter that extracts/retains the necessary geometry, face/material mapping,
  transforms and texture references. Do not duplicate the complete SL renderer.
- Do not assume LSL behavior is a rendering feature. Script execution, furniture interaction,
  animation synchronization and permissions belong to separate runtime/compatibility systems.
- Never upload private SL asset data to InRealm merely to make the renderer work. Asset access,
  ownership checks and transfer policy must be enforced outside the renderer.
- InRealm-native content may use glTF/GLB and InRealm asset URIs, but must converge on the
  Viewer material and GPU resource pipeline for drawing.

## 6. Implementation order

1. Stabilize the shared scene/camera/depth lifecycle and explicitly document the SL-to-InRealm
   coordinate adapter.
2. Route InRealm generic primitives through the Viewer material/shader pipeline; remove the
   debug-only material path before treating primitive materials as production-ready.
3. Fix independent InRealm GLTF entity rendering and picking without confusing entity instances
   with the scene-package GLTF asset.
4. Implement InRealm terrain as a shared-depth scene producer, with chunk LOD and collision
   data kept separate from parcel ownership.
5. Implement water bodies against the terrain height query and shared depth buffer; add
   transparent ordering and underwater state integration.
6. Add parcel boundary/selection overlays using parcel data, without modifying terrain mesh
   topology.
7. Add performance work (geometry sharing, instancing, culling and streaming) only after
   correctness and shared material/depth behavior are verified.

## 7. Acceptance gates

The architecture is not considered integrated until tests demonstrate:

- an SL avatar and an InRealm remote avatar proxy can be rendered in the same scene without
  competing camera or coordinate transforms;
- SL furniture/mesh and InRealm primitives use compatible shared lighting and depth behavior;
- opaque and transparent SL faces, glass, foliage and water have deterministic depth/blend order;
- InRealm terrain occludes and is occluded by objects correctly, including negative-Z seabed;
- a water surface is bounded by its water-body polygon and derives depth from terrain height;
- parcel boundaries can cross terrain chunk boundaries without creating terrain seams;
- picking can hit SL-compatible objects, InRealm entities, terrain and supported water interaction
  surfaces using the same scene-space ray convention;
- scene unload, reconnect and GPU reset do not leak or retain stale GPU resources.

## 8. Explicit non-goals

- Replacing the SL avatar, mesh, texture, lighting or general object renderer.
- Building a second all-purpose PBR renderer for InRealm.
- Making SL Region terrain or parcel data authoritative for InRealm.
- Encoding parcel ownership into terrain chunk topology.
- Replicating per-frame water wave simulation through the Runtime network.
- Claiming visual parity or runtime readiness without Viewer builds and in-world validation.
