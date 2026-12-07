# Otherlife Scene Package v1 (local prototype)

Status: local-file prototype. Do not treat unsigned packages from untrusted sources as authenticated.

A package is a directory containing a manifest, a GLB/glTF render asset, and optional collision and heightmap data:

```text
starter_forest/
  scene_manifest.json
  scene/
    main.glb
  collision/
    boxes.csv
  terrain/
    height.csv
```

## Manifest

The v1 manifest is a flat JSON object. Unknown keys and duplicate known keys are rejected.

```json
{
  "schema_version": 1,
  "scene_id": "starter_forest",
  "scene_version": "1.0.0",
  "scene_file": "scene/main.glb",
  "scene_sha256": "<64-character SHA-256>",
  "coordinate_system": "gltf_y_up",
  "collision_file": "collision/boxes.csv",
  "collision_sha256": "<64-character SHA-256>",
  "heightmap_file": "terrain/height.csv",
  "heightmap_sha256": "<64-character SHA-256>",
  "spawn_x": 1.0,
  "spawn_y": 2.0,
  "spawn_z": 3.0,
  "spawn_yaw": 1.57079632679,
  "ground_z": 0.0,
  "license": "CC0-1.0",
  "source": "Creator or source URL"
}
```

- `scene_id`: lowercase ASCII letters, digits, underscore and hyphen.
- `scene_version`: package content version.
- `scene_file`: package-relative `.glb` file. Scene-package v1 requires GLB v2 and rejects external buffer/image URIs; embed resources in the GLB using bufferViews or data URIs.
- `scene_sha256`: required SHA-256 digest of the exact render-asset bytes.
- `coordinate_system`: `gltf_y_up` or `sl_z_up`.
- `collision_file`: optional package-relative CSV; if present, `collision_sha256` is required.
- `heightmap_file`: optional package-relative CSV; if present, `heightmap_sha256` is required.
- `spawn_x/y/z` and `ground_z`: scene-local Z-up values.
- `spawn_yaw`: optional scene-local yaw in radians around +Z, constrained to `[-2π, 2π]`; omitted fields default to `0` so existing v1 packages remain valid.
- `license` and `source`: required provenance metadata.

The parser accepts only the documented field set, rejects duplicate keys and unsupported schema/coordinate versions, and rejects absolute paths, drive-qualified paths, backslashes and dot segments. Resolved files are canonicalized and must remain inside the package directory. The manifest is limited to 64 KiB, GLB to 512 MiB, collision CSV to 4 MiB and heightmap CSV to 16 MiB.

SHA-256 is streamed in bounded chunks and verified for each declared asset before it is used. This detects corruption or mismatch against the manifest. It does **not** authenticate the manifest author: remote distribution still requires signed manifests and a trusted entitlement/download service.

## InRealm scene catalog contract

The Viewer consumes the authenticated InRealm endpoint:

`GET /api/v1/worlds/{worldID}/scenes`

The response is an object with an `items` array. Each item includes `id`, `world_id`, `scene_id`, `version`, `name`, `description`, `manifest_url` and `manifest_sha256`. InRealm only returns published packages for active worlds the authenticated principal can view. Registration is owner-only through:

`POST /api/v1/worlds/{worldID}/scenes`

The Viewer-side `hybridworld_scene_catalog` adapter builds the catalog endpoint URL and validates response item fields, world binding, UUIDs, scene identifiers, HTTPS manifest URLs and lowercase SHA-256 digests. The caller must attach the authenticated InRealm bearer token; this parser does not store credentials or perform HTTP requests.

The catalog digest is the SHA-256 of the exact manifest bytes. The Viewer must verify it before parsing the manifest, then verify the scene/collision/heightmap file digests declared inside the manifest before loading any asset. A valid digest is integrity checking, not author authentication. Until signed manifests and trusted asset-host policy are implemented, only use catalog entries from a trusted InRealm deployment and trusted package publishers.

Backend contract implementation: [InRealm PR #1](https://github.com/danggiatri6-spec/inrealm/pull/1).

## Collision CSV

One collider per line:

```text
# min_x,min_y,min_z,max_x,max_y,max_z,is_ramp
-2,-2,0,2,2,0,0
3,-1,0,4,1,2,0
```

Coordinates are scene-local Z-up. `is_ramp=0` is an axis-aligned AABB; `is_ramp=1` uses the existing simple +X ramp approximation. Up to 10,000 colliders are accepted. This is not arbitrary triangle-mesh collision.

## Heightmap CSV

The first line is `width,height,origin_x,origin_y,cell_size`; remaining values are row-major height samples in scene-local Z-up units:

```text
2,2,0,0,1
0,1
2,3
```

Each dimension must be 2–2048, total samples must match exactly, and all values must be finite and within the supported coordinate range. The local character controller samples the heightfield with bilinear interpolation. The heightfield currently drives grounding only; it does not generate visible terrain geometry.

## Current limitations

- Local package loading only; no remote catalog, download, InRealm entitlement check or signature verification.
- Heightfield collision/grounding only; visible terrain mesh generation, terrain LOD and streaming remain future work.
- Collision uses AABBs and simple ramps, not arbitrary triangle-mesh physics.
- GLB rendering remains the Viewer GLTF loader's responsibility.
- Avatar movement remains local to the scene controller; the package loader does not write the SL authoritative transform.
