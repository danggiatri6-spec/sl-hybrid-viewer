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
  caps), scene pack policy, asset limits policy, SL host bridge.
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
  `tests/scene_publish_guard`, `docs/contracts/companion-loopback-control-v1.md`.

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
  all seven test directories pass.
- `NOT BUILT` with MSVC / the full Viewer; `NOT RUN` in a live Viewer session.
  No Windows build or two-client acceptance is claimed here.
