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
- Full Mode / Player Mode gate: `InRealmCreatorMode` (legacy internal setting; default 0 = Player),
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
  `menu_viewer.xml` (Full Mode toggle), `viewer_manifest.py` (Sidecar packaging).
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

## Creator save & publish integrity (§八)

Goal: Creator save/publish must use real authentication, real HTTP verbs,
verify the server actually persisted the scene, keep local export separate from
cloud publishing, and never report success on failure.

Backend (`inrealm2back`, local commit `85e84a4`, full pytest 253 passed /
5 skipped):

- Removed the hardcoded development owner key (`dev-owner-key-change-me`) and
  the static-key compatibility branch. `security.require_owner` now accepts
  only per-owner credentials provisioned via `POST /api/v1/admin/owners`
  (stored as SHA-256 hashes in `owner_credentials`); missing / unknown /
  revoked keys return 401.
- `scripts/run_local.sh` no longer exports a dev owner key; it generates
  `$INREALM_DATA_DIR/dev_provisioning_key` (0600) and exports
  `INREALM_PROVISIONING_KEY`. `scripts/seed_demo.py` provisions a per-owner key
  and confirms the publish with a follow-up GET.
- Added `tests/test_owner_auth_hardening.py`; updated
  `test_gateway_heartbeat.py` and `test_rezzer_preset_sync.py` to use
  provisioned owner keys.

Viewer:

- `indra/llmessage/llcorehttputil.{h,cpp}`: added
  `HttpCoroutineAdapter::patchRawAndSuspend(request, url, rawbody, options,
  headers)` sending verbatim JSON via a real HTTP PATCH
  (`request->requestPatch(...)` + `HttpCoroRawHandler`).
- `InRealmSceneBuilder::saveAndPublishSceneAsync` rewritten:
  1. preflight (API base / owner key present, non-empty scene, readable local
     GLB, valid asset path, rejects placeholder / cloud-only items);
  2. `POST /api/v1/scenes` → scene id;
  3. real `PATCH /api/v1/scenes/{id}` (`title`, `visibility`) + response check;
  4. per-unique-GLB multipart upload, local SHA-256 verified against the
     server-returned `sha256` and `asset_path`;
  5. `POST /revisions` → `revision_number` / `scene_id` check;
  6. `POST /publish` → `status == "published"`, `current_revision`, `id` check;
  7. confirmation `GET /api/v1/scenes/{id}` (status / current_revision / title)
     and `GET /api/v1/scenes/{id}/revisions/{n}` (`format ==
     "inrealm-scene-pack"`, `formatVersion == 1`, model count matches);
  8. only after all checks pass is success reported. Every failure message
     starts with `Publish failed:` (or the failing step) and includes HTTP
     status + server detail. Chat `save_scene` shows the message verbatim via
     `showSystemTipSafe("InRealm: " + msg)`.
- Local export is fully separated from cloud publish:
  - `inrealm_local_scene_pack.{h,cpp}`: `LocalPackFile` + `writePackFile(...)`
    (stored-only ZIP writer: local headers + central directory + EOCD, zlib
    CRC32, cross-platform local time; re-validates manifest and every asset,
    rejects unsafe/duplicate/unreferenced files and oversize inputs; writes
    `<out>.writing`, self-validates with `validatePackFile`, then renames into
    place).
  - `InRealmSceneBuilder::exportLocalPack(title, out_path, out_error)` and
    `localPackSceneIdForTitle(title)`: deterministic `local_<slug>` scene id so
    re-export + re-import replaces the same local library scene; rejects empty
    scenes, placeholders and cloud-only items; no cloud API base, owner key or
    network.
  - Host bridge: `exportLocalScenePackToFile(title, out_path, out_message)`
    (Creator-mode gated, appends `.inrealm`, offline), cross-platform default
    directory `LL_PATH_USER_SETTINGS/inrealm_exports/` via
    `defaultLocalExportDirectory()`, and `publishCurrentSceneToCloud(title)`
    (Creator-mode gated, uses `InRealmCloudApiBase` + `InRealmOwnerApiKey`).
  - Chat: `/inrealm export_local [title]` (local only, default export directory).
  - Menu: `World > Export Local InRealm Scene...` (`InRealm.ExportLocalScene`,
    cross-platform save dialog `LLFilePicker::FFSAVE_ALL` with proposed
    `<scene_id>.inrealm`) and `World > Publish InRealm Scene to Cloud...`
    (`InRealm.PublishScene`).

Tests: `tests/scene_publish_guard` (6 source-guard tests: real PATCH, raw JSON
body, upload SHA-256 verification, confirmation GETs, success only after
verification, no dev owner key) and `tests/inrealm_local_scene_pack` (ZIP writer
round-trip/overwrite/failure unit tests + guards for export, menu, chat and
offline separation). All nine suites pass on Linux. Status: `IMPLEMENTED +
UNIT/SOURCE-GUARD TESTED` on Linux; full Viewer `NOT BUILT`, `NOT RUN` in a
live Viewer session; backend covered by pytest but not re-deployed.

## Viewer identity authentication (§九)

Problem removed: the Viewer used to ship a long-lived shared HMAC secret
(`InRealmViewerSecret`) and sign `X-InRealm-SL-Avatar-UUID / Username /
Timestamp / Signature / Nonce`; the backend also skipped signature checks when
the secret was unset. A secret in a public client can be extracted, and unsigned
mode let any caller claim any avatar UUID for purchase / inventory / parcel APIs.

Research note: Second Life does not expose a public OAuth/OIDC-style API that a
third-party backend can use to verify a Viewer login session or avatar identity.
Community platforms solve this with a viewer-initiated browser/in-world
authorization handshake (e.g. in-world one-time passwords or an authorized
"logged in as <avatar>" consent page) that results in a per-user token bound to
the avatar. That verifier is not integrated in this repository yet, so the
high-privilege APIs are **closed by default**: no self-asserted UUID is accepted.

Backend (`inrealm2back`, local commit `a6ce1ad`, pytest 260 passed / 5 skipped):

- Removed `INREALM_VIEWER_SECRET`, the HMAC verification path, the unsigned
  development fallback and the `inrealm_sl_request_nonces` replay table.
- New `viewer_sessions` table (Alembic `0013_viewer_sessions`): opaque
  per-session token stored only as SHA-256, bound to one `avatar_uuid` +
  `username`, with `attestation_ref`, `created_at`, `expires_at` (default 30 days,
  `INREALM_VIEWER_SESSION_TTL`, 300 s – 90 days), `revoked`, `last_used_at`.
- Minting only through the privileged provisioning key:
  `POST /api/v1/admin/viewer-sessions` (`X-InRealm-Provisioning-Key`) →
  `session_token` shown once; `GET /api/v1/admin/viewer-sessions` list;
  `POST /api/v1/admin/viewer-sessions/{id}/revoke`. Without a configured
  provisioning key the endpoints return 503.
- Viewer-facing introspection: `GET /api/v1/viewer/session` (bound avatar) and
  `POST /api/v1/viewer/session/sign-out` (self-revoke).
- `require_sl_avatar` accepts only `Authorization: Bearer <token>` or
  `X-InRealm-Viewer-Session`; identity comes exclusively from the session row.
  Missing / unknown / revoked / expired tokens → 401. `X-InRealm-SL-*` headers
  are no longer read anywhere; OpenAPI scheme replaced by `ViewerSession`.

Viewer (`sl-hybrid-viewer`):

- `settings.xml`: `InRealmViewerSecret` removed; new per-user
  `InRealmViewerSessionToken` (persisted, revocable, expiring).
- `inrealm_sl_host_bridge.{h,cpp}`: HMAC signing and all `X-InRealm-SL-*`
  headers removed. `buildSlIdentityHeaders()` emits only
  `Authorization: Bearer <InRealmViewerSessionToken>` and only when a verified
  session is bound to the currently logged-in SL avatar.
- `verifyViewerSessionAsync()` calls `GET /api/v1/viewer/session` after
  initialize / token setting change / manual mode toggle; it reads the
  server-returned `avatar_uuid`, compares it with the local SL avatar UUID, and
  only on match sets the verified flag and triggers inventory / parcel fetches.
  Missing, expired, revoked or wrong-avatar sessions disable SL identity
  features with a clear tip (local/offline InRealm features keep working);
  `shutdown()` clears token/binding state.
- Local pose/outfit/catalog and InRealm Local scene packs never used the old
  secret and remain offline-capable.

Tests: backend `tests/test_inrealm_sl_identity.py` (11 tests: provisioning
auth, disabled provisioning, hash-only storage, input/TTL validation, bearer and
header token use, spoofed headers ignored, self-asserted UUID rejected, expired /
revoked / unknown rejected, introspection, sign-out, admin list, old secret
gone) and `tests/test_stream_migration.py` (0013 upgrade/downgrade). Viewer
`tests/viewer_session_guard` (6 source guards: no shared secret, no client UUID
headers/HMAC, Bearer-only headers, binding check before verified flag, lifecycle
wiring). All ten Viewer suites pass on Linux; full Viewer `NOT BUILT`, `NOT RUN`
in a live session; backend not re-deployed.

Operational requirement: run `alembic upgrade head` (0013) before deploying this
backend version. Mint a session only for an avatar whose ownership was attested
out of band (operator / future in-world SL-login verifier); the viewer session
token is a per-user credential and must not be committed or shared.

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
