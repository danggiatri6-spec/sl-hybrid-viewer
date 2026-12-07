# Otherlife Scene Package v1 (local prototype)

Status: implementation prototype; not approved for untrusted remote distribution.

A package is a directory containing a manifest, one glTF/GLB scene asset, and an optional collision CSV:

```text
starter_forest/
  scene_manifest.json
  scene/
    main.glb
  collision/
    boxes.csv
```

## Manifest

The current parser accepts a flat JSON object with these fields:

```json
{
  "schema_version": 1,
  "scene_id": "starter_forest",
  "scene_version": "1.0.0",
  "scene_file": "scene/main.glb",
  "coordinate_system": "gltf_y_up",
  "collision_file": "collision/boxes.csv",
  "spawn_x": 1.0,
  "spawn_y": 2.0,
  "spawn_z": 3.0,
  "ground_z": 0.0,
  "license": "CC0-1.0",
  "source": "Creator or source URL"
}
```

- `scene_id`: lowercase ASCII letters, digits, underscore and hyphen.
- `scene_version`: package content version.
- `scene_file`: package-relative `.glb` or `.gltf` file.
- `coordinate_system`: `gltf_y_up` or `sl_z_up`.
- `collision_file`: optional package-relative CSV. Collision coordinates are already in the runtime's scene-local Z-up coordinate system, regardless of the render asset's declared up-axis.
- `spawn_x/y/z` and `ground_z`: scene-local Z-up values.
- `license` and `source`: required provenance metadata.

The v1 parser rejects duplicate known fields, unsupported schema/coordinate versions, absolute paths, drive-qualified paths, backslashes, dot segments, malformed numbers, and coordinates outside the supported range. Resolved files are canonicalized and must remain inside the package directory. Scene assets are limited to 512 MiB; manifests to 64 KiB.

This is intentionally a small flat manifest subset, not a general-purpose JSON parser. Unknown JSON members are currently ignored. Do not treat this prototype as a secure remote-package format.

## Collision CSV

One collider per line:

```text
# min_x,min_y,min_z,max_x,max_y,max_z,is_ramp
-2,-2,0,2,2,0,0
3,-1,0,4,1,2,0
```

- Coordinates are local to the scene and use Z-up.
- `is_ramp` is `0` for an axis-aligned solid AABB or `1` for the existing simple ramp approximation (height varies along +X).
- Up to 10,000 colliders and 4 MiB are accepted.
- This is not arbitrary triangle-mesh collision. Keep collision geometry deliberately simplified.

## Current limitations

- SHA-256 digest verification is not implemented yet. Do not distribute or load packages from untrusted sources until integrity verification is added.
- The prototype does not implement remote package download, InRealm entitlement checks, package signatures, or a full JSON grammar validator.
- glTF/GLB render loading remains the Viewer GLTF loader's responsibility.
- Avatar movement remains local to the scene controller. No SL authoritative transform is written by this package loader.
