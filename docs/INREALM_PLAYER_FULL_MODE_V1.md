# InRealm Player Mode / Full Mode permission contract

**Status:** implementation contract  
**Scope:** native SL Viewer InRealm authoring permissions and the authenticated parcel ACL.

## Product terminology

- **Player Mode** is the default, read-only InRealm experience.
- **Full Mode** is the authorized scene-authoring experience.
- “Creator Mode” is a legacy internal identifier only. Existing settings and C++ symbols such as `InRealmCreatorMode`, `inrealm_gate::isCreatorModeActive()`, and `LLInRealmToggleCreatorMode` remain for compatibility until a deliberate migration. They must not appear as the user-facing product name.

## Player Mode

Player Mode retains normal use of the Viewer:

- Enter and view an approved InRealm scene.
- Walk, fly, use the native view controls, and interact with permitted SL content.
- Use nearby chat, voice/audio, social features, and permitted scene media.
- Click, touch, sit, pay, and buy where SL object permissions allow. Changing an object's configured click action is an authoring operation and remains Full Mode-only.
- View and manage personal avatar appearance, outfits, wearables, gestures, and inventory that do not create or alter scene content. Personal texture, sound, and animation uploads to inventory remain available.
- View terrain, water, environment, and deployed scene objects.

Player Mode does not authorize scene authoring:

- No Build / edit tools, land sculpt/paint tools, face/material editing, or object transform tools.
- No scene object create, rez, duplicate, link/unlink, transform, or delete operations.
- No scene GLB/model, PBR material, script, or bulk uploads, and no creation of scene scripts/material assets.
- No local scene-pack export or cloud scene submission for review.
- No inventory-object placement into the InRealm parcel.

## Full Mode

Full Mode includes all Player Mode capabilities and permits the authoring actions exposed by the Viewer, subject to the active parcel's server ACL and the existing SL permissions:

- Enter native build/edit tools and use authorized terrain/object editing controls.
- Create, import, position, rotate, scale, duplicate, and delete scene content.
- Place authorized InRealm inventory assets and update or remove owned parcel instances.
- Upload supported scene assets, create supported scripts/materials, export a local `.inrealm` pack, and submit a scene to the cloud for InRealm administrator review. Submission does not publish the scene live; approval remains a separate administrator action.

Full Mode is not a grant of payment, private-chat, account-administration, or unrelated owner-console privileges.

## Authorization rules

1. The persisted local setting is a UI preference, not an authorization token.
2. Player Mode is the default.
3. At process startup, the server parcel gate starts active and unresolved. A persisted Full Mode preference cannot enable authoring before the active parcel is checked.
4. On a managed parcel, only an explicit server response with a matching parcel UUID, the current Viewer region name/corner, a boolean `managed` field, and `canBuild: true` enables Full Mode. Region-wide bindings with no parcel ID are resolved only against that exact region context; they require a matching region-owner grant (a parcel ACL cannot authorize a region-wide scene). Ambiguous or stale bindings stay managed and denied.
5. A missing, malformed, stale, mismatched, or failed permission response remains **Unknown** and denies Full Mode.
6. A managed parcel with `canBuild: false` denies Full Mode. The Viewer immediately returns to Player Mode, leaves Build mode, restores the normal selection/pie tool, and closes authoring floaters.
7. An explicitly unmanaged parcel or offline/local scene does not use the InRealm parcel ACL; native SL build permissions continue to apply.
8. A parcel change invalidates the previous answer before requesting the new parcel's permission. Permission replies are guarded by a monotonically increasing request generation as well as parcel UUID and Viewer lifecycle; this also rejects stale replies after an A → B → A parcel sequence.
9. Leaving the authenticated parcel context (logout, no parcel, offline reset, or local-pack context switch) revokes the previous Full Mode session and returns to Player Mode. Full Mode must be explicitly re-entered in the new context.
10. The backend independently checks parcel build access on every mutating parcel-instance endpoint. Hiding or disabling Viewer controls is not the security boundary.
11. Reading the active deployed parcel's scene instances is a Player capability. The read endpoint requires a live parcel deployment but not build ACL; it strips per-avatar copy/modify ownership. All instance mutations remain build-ACL protected.

## Server roles

For a managed parcel, the backend grants build access only to:
- the configured parcel owner;
- avatars explicitly listed as parcel builders; or
- a region owner with a grant bound to the exact active region binding and region corner.

An unlisted avatar remains a Player. A disabled parcel ACL remains managed and denied. An active InRealm region binding without a parcel ACL is also managed and denied unless an applicable region-owner grant exists.

## Mobile Companion boundary

Mobile touch/control permission is separate from Full Mode. Remote mobile control must not provide build, edit, delete, payment, or private-chat authority. Text chat and media-mode controls do not imply scene-authoring permission.

## Required regression coverage

- Player default and fail-closed startup while parcel permission is Unknown.
- Full Mode enabled only after an explicit matching server grant on a managed parcel.
- Denied, malformed, stale, or mismatched parcel permission responses keep Player Mode.
- Parcel changes revoke the old grant before the next lookup.
- Full-to-Player transition closes authoring UI and restores the normal tool.
- Scene model/material/script/bulk uploads, inventory creation for scene assets, model preview, GLTF/material editors, primitive creation, world-object drag/drop Rez, task-inventory changes (including script-editor WebSocket save/create/delete/modify and script run/reset/recompile paths), object deletion/linking/duplication/drop-to-world, estate-wide object deletion, region-flag writes, transform/property updates, shape/texture/material/media writes, undo/redo, godlike object requests, and tool selection are guarded by the effective Full Mode state.
- Shared environment/radio saves target the server-approved scene bound to the current parcel and use the verified Viewer session. The backend re-checks the parcel's Full Mode ACL; the gateway's scene-use permission is not an edit grant.
- Saving a new cloud scene creates a revision and submits it as `pending_review`; it is not live or deployable until a separate InRealm administrator approves it. Full Mode is not publication approval. Scene-pack submission still requires the configured per-owner API credential; the parcel ACL does not mint or replace that credential.
- Parcel Full Mode access does not transfer ownership of placed instances. The current backend continues to enforce per-instance ownership for copy/modify/delete; a parcel builder's ability to create new instances is separate from another avatar's instance ownership.
- Scene bridge copy, transform, delete, inventory placement, local export, and cloud review submission are guarded by the effective Full Mode state.
- Backend mutating endpoints independently enforce the parcel build ACL.
- Personal texture/sound/animation uploads, avatar/outfit, chat, voice, camera, movement, and scene viewing remain available in Player Mode.

A passing source-guard or policy unit test is not a substitute for the full Viewer build and an in-world Windows regression session.
