# InRealm dual-mode / Outfit / Companion port status (to `integration/hybridworld-single-line`)

Branch: `feat/inrealm-dualmode-outfit-stream` (based on `integration/hybridworld-single-line` @ `0e95246`)

This port moves the Viewer-side InRealm work that had been done on the
Firestorm-based tree (`danggiatri6-spec/phoenix-firestorm`) back onto the
Linden-viewer-based `sl-hybrid-viewer` tree, which is the main line for the
InRealm scene runtime (`indra/newview/hybridworld/`).

## Ported

- `hybridworld/inrealm_mode/` — Standard-SL / InRealm parcel mode controller,
  parcel isolation filter (fail-closed), GLB scene builder (bounded local load,
  cloud GLB), terrain + water renderers, asset loader (SHA-256 verify, PNG size
  caps), scene pack policy, asset limits policy, SL host bridge, unified
  visibility policy (`inrealm_visibility_policy.*`).
- `hybridworld/companion/` — mobile web stream Companion: loopback transport,
  Sidecar host (launch/reap/stop, frozen exe support), Clean Feed runtime
  (snapshot/restore/recovery), control policy, SL adapter, and the Python
  `sidecar/` runtime with its tests.
- Creator/Player gate: `InRealmCreatorMode` (default 0 = Player),
  `llinrealmcreatorgate.h`, `llinrealmauthoringpolicy.h`, central guards in
  `llviewermenu.cpp`, `llviewermenufile.cpp`, `llinventoryfunctions.cpp`,
  `llviewerinventory.cpp`, `llselectmgr.cpp`, `lltoolmgr.cpp`,
  `llmaterialeditor.*`, `llfloatermodelpreview.cpp`, `llfloatertools.cpp`,
  `llstartup.cpp`.
- Dual-mode Outfit / Avatar Catalog tab: `llpaneloutfitsinventory.*`,
  `panel_outfits_inventory.xml`, `llpanelavatarcatalog.*`,
  `llavatarcatalogstorage.*`, `panel_avatar_catalog.xml`.
- Viewer wiring: `settings.xml` (`InRealm*` keys), `CMakeLists.txt`,
  `llappviewer.cpp` (cleanup stop), `llviewerdisplay.cpp` (runtime init + frame
  ticks), `llviewerwindow.cpp` (GL resource release), `pipeline.cpp` (native
  terrain/water pool skip, world/post-alpha render passes, parcel visibility),
  `llfloaterimnearbychat.cpp` (`/inrealm` local chat command),
  `menu_viewer.xml` (Creator Mode toggle), `viewer_manifest.py` (Sidecar packaging).
- Tests: `tests/companion_clean_feed`, `tests/companion_control_policy`,
  `tests/companion_remote_transport`, `tests/companion_sidecar_lifecycle`,
  `tests/creator_player_guard`, `tests/inrealm_core_wiring`,
  `tests/scene_publish_guard`, `tests/inrealm_visibility_policy`,
  `tests/inrealm_local_scene_pack`,
  `docs/contracts/companion-loopback-control-v1.md`.

## Unified parcel visibility policy (render entry points)

Replaces the old per-entry fixed vertical band (`anchor_z - 50 .. +80`) with a
single pure-C++ policy module (`hybridworld/inrealm_mode/inrealm_visibility_policy.*`)
applied by every render entry point in InRealm mode:

- **Objects** (`shouldRenderObject`): HUD/self always visible; other non-attachment
  objects must pass `anyLayerContainsPoint` (per-layer Z range + optional XY
  polygon), then the active SL parcel footprint bitmap (`LLViewerParcelMgr::inAgentParcel`,
  accurate for irregular/concave parcels) when `hide_outside_objects` is on, then
  the existing isolation filter.
- **Avatars** (`shouldRenderAvatar`): self always visible; others use the same
  unified point policy + parcel footprint bitmap.
- **Bounds culling** (`shouldRenderObjectBoundsAgent`): keeps fail-closed identity
  check, then `anyLayerIntersectsBounds`, then a 3x3 probe grid against the parcel
  bitmap (falls back to the parcel AABB while the overlay is not ready).
- **Per-layer floor audio**: uses the layer's own footprint + Z range.

Per-layer vertical ranges are derived per layer from that layer's own content:
terrain `height_range + skirt`, water level ± wave pad, and GLB model bounds from
`InRealmSceneBuilder::computeWorldBounds` (GPU bounds when uploaded, CPU bounds
from the pending model otherwise), with -10 m below / +50 m above build headroom.
Precedence: explicit optional server `min_z`/`max_z` (both valid numbers,
`max_z > min_z`) > measured content bounds > `layer_radius_z` around the layer's
own anchor. Optional `footprint_xy` (`[[x,y],...]` region-local polygon, concave
supported, sanitized via `visibility::sanitizePolygon`) restricts XY without
replacing the SL parcel shape.

The snapshot of active layers is immutable and shared (`shared_ptr`), rebuilt
whenever region-scene layers are applied, and cleared on shutdown / leaving the
parcel. The backend `GET /api/v1/sl/region-scenes` does not send `min_z`,
`max_z` or `footprint_xy` yet; the viewer treats them as optional and derives
everything from content when absent.

Tests: `tests/inrealm_visibility_policy` (policy unit tests + source guards for
the wiring above). Status: `IMPLEMENTED + UNIT/SOURCE-GUARD TESTED` on Linux;
`NOT BUILT` with MSVC and `NOT RUN` in a live Viewer session.

## InRealm Local: offline `.inrealm` scene packages

Adds the third product mode (`InRealm Local`) without any cloud API base,
gateway token or InRealm sign-in. A `.inrealm` pack is a ZIP (`manifest.json`
plus exactly the referenced assets) matching the backend `inrealm-scene-pack`
v1/v2 manifest rules; the Viewer re-validates everything at import time.

- `hybridworld/inrealm_mode/inrealm_local_scene_pack.{h,cpp}`: dependency-free
  (no Boost, only zlib) module with its own strict JSON parser, ZIP reader
  (stored + raw-deflate, CRC32, rejects ZIP64/encrypted/symlinks/duplicate
  entries/traversal/absolute paths/unreferenced files/compression bombs/limit
  overflows), manifest validator for v1 and v2 (model ids/paths, terrain
  heightmap/splatmap/materials, water, glTF/GLB structure, PNG/JPEG/WebP magic
  and equirectangular 2:1 environment images, optional layer fields
  `min_z`/`max_z`/`footprint_xy`/`layer_radius_z`/`audio_stream_url`/
  `hide_outside_parcel`/`env_settings`), transactional install
  (`<library_root>/.staging-*` → rename, rollback on failure, replaces an older
  revision of the same `scene_id`), library listing/lookup/removal under
  `LL_PATH_USER_SETTINGS/inrealm_local_scenes/<scene_id>/`.
- Host bridge (`inrealm_sl_host_bridge.{h,cpp}`):
  `openLocalScenePackFile` / `openInstalledLocalScene` / `closeLocalScenePack`
  / `importLocalScenePackFile` / `removeInstalledLocalScene` /
  `describeLocalSceneLibrary`; `loadDownloadedLayerAssets` gained an optional
  `local_asset_root` so terrain, splatmap, water and GLB models are read from
  the installed pack with the same per-file byte limits instead of signed HTTP
  grants. A local scene anchors at the current SL parcel centre with region
  water height as Z, feeds the same visibility policy (explicit or derived
  per-layer Z range + footprint polygon) and parcel isolation settings, and
  enters InRealm mode via `onParcelChanged(..., true, "Local: <title>")`.
  `onAgentParcelChanged` keeps the local pack authoritative (skipping cloud
  queries) until closed; `closeLocalScenePack` tears down terrain/water/GLB
  content and falls back to the cloud scene or standard SL rendering.
- Chat: `/inrealm local list | import <pack> | open <scene_id|pack> | close |
  remove <scene_id>` (handled before the cloud-configuration check).
- Viewer menu: `World > Open Local InRealm Scene...` (file picker
  `FFLOAD_ALL` → `openLocalScenePackFile`) and `World > Close Local InRealm
  Scene` (`InRealm.OpenLocalScene` / `InRealm.CloseLocalScene` in
  `menu_viewer.xml` + `llviewermenu.cpp`).

Tests: `tests/inrealm_local_scene_pack` (47 generated ZIP fixtures: valid v1/v2
stored + deflate packs, glTF data-URI, replacement revisions, and malicious
archives — zip slip, absolute path, symlink entry, unreferenced file, missing
asset, duplicate entry, encrypted, unsupported method, bad CRC, bad GLB/glTF,
bad PNG/equirect ratio, wrong manifest format/version, unknown terrain field,
path traversal, non-http(s) audio URL, no content, bad footprint, ratio bomb,
oversize file/total/manifest, ZIP64 marker, not-a-zip — plus install/list/
replace/rollback lifecycle unit tests and source guards for offline wiring).
Status: `IMPLEMENTED + UNIT/SOURCE-GUARD TESTED` on Linux; `NOT BUILT` with
MSVC / the full Viewer and `NOT RUN` in a live Viewer session.

## Adaptation made for the Linden base

- `rlvactions.h` (Firestorm RLVa) is now optional via `__has_include`; touch/sit
  permission checks are skipped on builds without RLVa.
- `send_chat_from_viewer` hook lives in `llfloaterimnearbychat.cpp` (Linden
  definition) instead of `fsnearbychathub.cpp`.
- `LLFileUploadBulkFolder` is guarded in addition to the Firestorm upload
  listeners (Firestorm-only `FSFileImportLinkset` not present).
- Guard tests point at the Linden file paths/signatures.

## Verification status

- `IMPLEMENTED + UNIT/SOURCE-GUARD TESTED` on Linux (g++ 11, Python 3.12):
  all nine test directories pass.
- `NOT BUILT` with MSVC / the full Viewer; `NOT RUN` in a live Viewer session.
  No Windows build or two-client acceptance is claimed here.

## Pre-build static preflight (Linden base)

Before attempting a full Windows build, the port was cross-checked against the
Linden tree without a compiler:

- Verified every header included by the ported modules resolves in-tree (only
  `rlvactions.h` — optional via `__has_include` — and prebuilt
  `tinygltf/tiny_gltf.h` are external).
- Verified every `LL*`/`FS*` identifier used by the ported files exists in the
  base tree (no Firestorm-only classes remain), and that member calls absent
  from the base belong to the ported modules themselves or Boost.JSON/tinygltf.
- Verified every hybridworld source/header added to `indra/newview/CMakeLists.txt`
  exists on disk, and all files in `hybridworld/{inrealm_mode,companion}` are
  listed for the build.
- Verified the native hook APIs exist in this base (`LLFloaterReg::hideInstance`,
  `LLFloater::getControlGroup()`, `LLFloaterReg::getVisibilityControlName`,
  `LLPanelAppearanceTab` pure-virtual signatures, `LLToolComp*`/`LLToolBrushLand`/
  `LLToolFace`/`LLToolSelectLand` singletons, `LLDrawPool::POOL_*`,
  `SystemMessageTip` notification, `InRealm.ToggleCreatorMode` listener name).
- Verified the Avatar Catalog panel is registered (`LLPanelInjector`
  `"avatar_catalog"`) and its XUI tab entry matches the existing tab pattern.

Defects found and fixed by the preflight:

- `CMakeLists.txt` listed the catalog storage files under misspelled names
  (`llnavatarcatalogstorage.{cpp,h}`), which would fail CMake configure; fixed to
  `llavatarcatalogstorage.{cpp,h}`.
- `llviewerdisplay.cpp` called `hybridworld::companion::InRealmCompanionBridge`
  without including `inrealm_companion_bridge.h`; include added.
- Ported module `.cpp` files live above `indra/newview` and included
  `llviewerprecompiledheaders.h`, `llagent.h`, `llviewerregion.h` etc. by bare
  name; those resolve only inside `indra/newview`. Includes were rewritten to
  `../../indra/newview/...` (matching the existing `../ll*.h` style used by
  `indra/newview/hybridworld/`), and one `"inrealm_mode/..."` include in the
  companion SL adapter was made relative (`../inrealm_mode/...`).

These are static checks only; they reduce but do not replace a real compile.
