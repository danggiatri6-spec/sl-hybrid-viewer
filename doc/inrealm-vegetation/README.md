# InRealm Procedural Vegetation

This module adopts the production model behind Second Life's procedural trees: a species is a parameter set plus texture/material references; an instance is a species ID, deterministic seed, and transform. It does not copy SL's renderer or reuse SL's global state.

## Current implementation

`hybridworld_vegetation.h/.cpp` currently provides a renderer-independent CPU prototype:
- deterministic generation from a 64-bit seed;
- palm generator: segmented tapered trunk, radial fronds, rachis segments, paired leaflets;
- recursive branching generator: depth-limited branch hierarchy and distributed foliage cards;
- generated branch segments and foliage-card records, plus approximate bounds;
- input validation and a conservative complexity ceiling.

The generated records are not yet submitted to the GPU. They are the stable boundary between species generation and the future renderer. Do not convert every generated leaflet into an independent scene object.

## Design rules

1. Species, not authored tree instances. Store reusable species definitions in the asset catalog. A scene instance stores `species_id`, `seed`, position, rotation, scale, and optional bounded overrides.
2. Generator families. Palm, recursive branching, broadleaf rosette, mangrove / prop-root, and ground-cover generators are separate families. Do not force every plant through one generic branching algorithm.
3. Texture-driven foliage. Foliage cards reference atlas/material regions. A card represents a leaf or leaflet cluster; it is not a separate object with its own draw call.
4. Renderer separation. Generation produces local-space data. A renderer batches branch segments and foliage cards, performs frustum/distance culling, and applies wind deformation. It must not depend on SL parcel, inventory, or object ownership.
5. LOD policy. Near: branch segments and detailed foliage cards. Mid: simplified branch hierarchy and merged foliage clusters. Far: species impostor / billboard. Hysteresis is required to avoid visible LOD flicker.
6. Wind policy. Wind is evaluated in the shader from shared wind fields and per-instance phase. Trunk, branch, and leaf stiffness are species parameters. Static geometry is generated once; wind does not regenerate the plant each frame.

## Species instance payload

```json
{
  "species_id": "tropical.coconut_palm_01",
  "generator_version": 1,
  "seed": 928371,
  "transform": {
    "position": [12.0, -8.0, 0.0],
    "rotation_z": 1.2,
    "scale": [1.0, 1.0, 1.0]
  }
}
```

Do not embed generated vertices, per-leaf transforms, or texture bytes in the scene manifest. The generator version is persisted so future algorithm changes do not silently alter existing worlds.

## Next implementation stages

- Parse and validate species JSON against `plant-species.schema.json`.
- Add species catalog loading and cache keyed by `(species_id, generator_version)`.
- Add a GPU batch renderer for branch segments and foliage cards.
- Add wind shader parameters and near/mid/far LOD selection.
- Add visual regression fixtures for fixed seeds and bounds.
- Add an in-viewer plant editor only after the runtime renderer is stable.

## Compatibility

The coordinate convention is InRealm scene-local, right-handed, Z-up. glTF asset conversion remains handled by the existing scene loader. This module must stay independent of `LLVOTree`; SL's `trees.xml` and `LLVOTree` are reference material for procedural authoring principles, not runtime dependencies.