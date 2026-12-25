# InRealm Water Runtime v1

## Scope

Imago is the authoring source for water-body geometry and parameters. Scene Pack carries the authored water definitions. The Viewer validates and loads those definitions into a scene-local water registry. The Viewer must not infer lake or river placement from the GLB when an authored water definition exists.

InRealm mode owns its sky, atmosphere, lighting and water rendering. Native Second Life sky and water are hidden in InRealm mode. Normal SL mode continues to use the native SL environment.

## Scene package manifest

The existing flat Scene Package manifest remains schema version 1. Two optional fields are added:

- \`water_file\`: safe package-relative path to a JSON water runtime asset.
- \`water_sha256\`: SHA-256 digest of that file.

The fields are an optional pair. If one is supplied without the other, loading fails. The path must end in \`.json\`, remain inside the package root after canonicalization, and the file is limited to 16 MiB. Existing packages without water fields remain valid.

Example:

\`\`\`json
{
  "water_file": "water/water.json",
  "water_sha256": "<64-character SHA-256 hex digest>"
}
\`\`\`

## Imago water/water.json

Imago Scene Pack v2 keeps its legacy \`ocean\`, \`lakes\`, \`streams\`, and optional \`waterfalls\` fields for older readers. It additionally writes a \`runtime\` object:

- \`schemaVersion\`: 1
- \`coordinateSystem\`: \`inrealm_z_up\`
- \`bodies\`: canonical query records for ocean, lakes and streams.

The canonical Viewer frame is X/Y horizontal and Z elevation. Imago terrain and water stamps are authored in Three.js Y-up coordinates. Conversion occurs once during Scene Pack serialization:

\`\`\`text
Viewer X = Imago X
Viewer Y = -Imago Z
Viewer Z = Imago Y
\`\`\`

Lake ellipse centers and stream control points use that same conversion. River control points preserve their authored surface elevation, width and flow speed. Reverse-flow streams reverse the serialized control-point order. Ocean is a global body only when enabled.

## Viewer loading and query behavior

The Viewer water query module supports:

- global ocean bodies;
- elliptical lake/pool boundaries;
- polygon boundaries for future irregular lakes;
- river spline boundaries with per-point elevation, width and flow speed;
- waterfall curtains with explicit top/bottom coordinates, width, drop height, flow speed and mist flag;
- deterministic overlap resolution: higher priority, then smaller footprint, then lexicographically lower ID;
- bounded input sizes: at most 1024 bodies, 4096 polygon points per body and 8192 river spline points per body;
- water depth derived from the shared terrain sample, never from an authored maximum-depth value.

The package loader verifies the water asset digest and safe path, limits its size, parses the versioned runtime payload, and only publishes the parsed registry after the GLB scene has loaded successfully. A failed parse must not replace an already active water registry.

`HybridWorldScene` exposes `sampleWaterAt(x, y)` and `queryWaterDepthAt(x, y)`. The latter samples the loaded package heightfield with bilinear interpolation and derives depth from the selected horizontal water body. `llinrealmwatermesh` generates finite ocean patches, elliptical lakes/pools, ear-clipped polygon lakes, Catmull-Rom tessellated river ribbons and vertical waterfall curtains. `HybridWorldScene::renderAlpha` currently draws cached meshes through the Viewer forward/debug path with translucent category tints. This is a first visible surface pass, not the final reflective water shader: animated waves, Fresnel reflection/refraction, foam, mist particles and physically correct refraction remain outstanding. Waterfall curtains are intentionally excluded from horizontal swim-surface queries. Rendering and Avatar/GLB physics are separate runtime integration steps.

## Compatibility

- Legacy Scene Package manifests without water fields remain supported.
- Legacy Scene Pack v2 water fields remain present.
- New readers consume \`runtime\`; older readers can continue to consume the legacy fields.
- Unsupported schema versions and coordinate systems fail closed rather than silently guessing axes.
