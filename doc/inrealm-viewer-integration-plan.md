# InRealm Viewer Integration Plan

Status: baseline-first implementation plan
Target branch: `inrealm2-clean-sl-baseline`
Baseline: `dafb28b207a4c0f96235a3789f289d5c843025a2`

## 1. Scope

This repository owns the Second Life Viewer client-side integration only. InRealm2 backend services, persistence, billing, scene deployment, and administration remain outside this repository.

The clean Second Life Viewer remains the source of truth for all resident and simulator behavior. InRealm is an optional scene presentation layer, not a replacement virtual-world runtime.

## 2. Non-negotiable SL compatibility

The following remain owned by the native Viewer implementation and must not be replaced by InRealm code:

- SL login, simulator connection, UDP/HTTP capabilities, assets and inventory
- Agent and avatar transforms, movement, flying, animation, appearance, attachments, HUD and collision
- Camera, keyboard/mouse input, build tools, pie menus and object editing
- Search, inventory, chat/IM, friends/groups, map, teleport, voice and media

InRealm code must not create a second avatar activity coordinate system or intercept native movement/input paths.

## 3. Initial integration boundary

Implement InRealm as an optional, isolated client module. Prefer new files and narrow registration points over edits to core SL classes.

Proposed logical areas (final paths depend on the existing Viewer conventions):

- Mode/session state: Disabled, Connecting, Active, Exiting, Failed
- Backend adapter: authenticated scene metadata and scene payload retrieval
- Scene presentation: InRealm-owned terrain and water data/rendering
- Visibility policy: parcel footprint and vertical visibility envelope for SL world content
- UI entry point: a small menu/floater to enter, inspect status, configure visibility bounds, and exit InRealm

The backend adapter must consume documented InRealm2 APIs; it must not own backend business logic.

## 4. Coordinate, parcel and rendering rules

- SL Agent/avatar coordinates remain exclusively in the SL simulator region. The InRealm Scene never owns or updates the avatar's activity transform.
- The active Scene carries a parcel footprint in SL region-local XY coordinates (or a documented transform into that coordinate space). The footprint is a visibility boundary, not a movement or permission boundary.
- While InRealm is active, SL world objects and other avatars outside the footprint are omitted from the InRealm presentation view. The resident's own avatar is always retained.
- The Scene also carries an explicit vertical visibility envelope relative to its configured reference plane: `min_height_below` and `max_height_above`. Content below or above that envelope is omitted from presentation. These are independent of terrain mesh elevation and do not change SL altitude.
- For objects with spatial bounds, classify visibility by intersection of the object's world-space bounds with the parcel footprint and vertical envelope; do not classify only by the root prim origin. Objects crossing a boundary remain visible when their bounds intersect the allowed volume.
- Avatar visibility is classified by the avatar's world position and configured envelope. Attachments follow their owning avatar's visibility; do not independently hide attachments of an in-parcel avatar.
- The visibility policy is render-only. It must not delete objects, mutate permissions, alter simulator messages, disable collision/physics, change object ownership, or modify picking/selection semantics unless a separate requirement explicitly approves that behavior. As a consequence, spatial ray picking and SL right-click menus may still hit an object that is omitted from world rendering; this preserves the native SL interaction path by design.
- Prefer a reversible render/culling predicate evaluated by the relevant SL render paths. Do not set persistent `FORCE_INVISIBLE` drawable state or destructively remove objects to implement parcel filtering.
- Apply the same visibility decision consistently to live world Drawable submission across normal, deferred, alpha/transparent, shadow-map and water-reflection passes. Cube/reflection-probe captures and avatar-impostor generation are exempt so those auxiliary captures are not made incomplete; the final world Avatar Drawable remains filtered. UI, inventory and appearance previews are outside the world-camera filtering path.
- Objects and avatars inside the footprint and vertical envelope continue to use the complete native SL Viewer behavior: movement, camera, fly, right-click pie menus, build/edit, object interaction, avatar animation, attachments, HUD, chat, inventory, search, map, teleport, voice and media.
- InRealm terrain and water are rendered as an additional presentation layer, isolated from SL land collision and simulator authority.
- Preserve the native SL sky, sun, clouds, environment lighting, and existing rendering behavior unless a later approved design explicitly adds a compatible extension.
- A scene may combine land and ocean. Each terrain layer carries its own horizontal reference plane and vertical bounds. Water is rendered as inland river/lake water when enclosed by land and as ocean water around land boundaries. If edited terrain rises above the configured water surface, water is not rendered over that terrain.

See `doc/inrealm-parcel-visibility-spec.md` for the detailed filtering contract and regression cases.

## 4A. Implemented parcel visibility slice

A first isolated render-only visibility slice has been added:
- immutable-by-convention polygon/height policy with fail-open validation;
- atomic activation/replacement/clear API;
- drawable adapter using region-local SL bounds;
- avatar and attachment owner classification;
- per-drawable policy check in the Viewer render state-sort path;
- matching visibility checks for avatar name tags/chat bubbles, which use a separate HUD render and ray-pick path rather than world Drawable submission;
- matching visibility checks for object hover/debug text, which is collected and rendered by the separate `LLHUDText` pass; HUD-attachment text remains on the native HUD path;
- remote-avatar speaking indicators are suppressed through the existing `LLVOAvatar::idleUpdateVoiceVisualizer()` render-enable flag, without disabling voice state processing or avatar voice/gesture behavior;
- attached Animesh Control Avatars inherit visibility from `LLControlAvatar::getAttachedAvatar()` (the actual wearer), rather than their independently maintained Control Avatar position.
- source-object HUD icons use the same predicate for both overlay rendering and icon ray-picking, while HUD-attachment icons remain exempt;
- world particles are filtered per particle during particle-group geometry generation using both source-object visibility and current particle bounds; native HUD particles remain exempt;
- object-attached sound sources apply the same drawable visibility predicate in `LLAudioSourceVO::updateMute()`, while ambient/parcel streams and non-object audio sources remain unchanged.

The policy is dormant until the Scene lifecycle supplies validated metadata. The hook is intentionally not connected to input, Agent movement, picking, selection, physics or permissions. Shadow/water/reflection/impostor/preview passes remain subject to explicit runtime verification.

## 5. Failure and lifecycle behavior

- InRealm is opt-in and disabled by default.
- Connection, parsing, asset, transport-loss, or rendering failures transition to Failed without blocking SL login or native Viewer operation. The state machine accepts both CONNECTING -> FAILED and ACTIVE -> FAILED.
- Exiting or failing InRealm releases only InRealm-owned resources and restores the normal SL presentation path, including all previously visible SL content. Session loss after activation (not only initial connection failure) must transition ACTIVE -> FAILED and clear visibility immediately.
- Missing or invalid parcel geometry / vertical bounds must fail open: do not filter SL content.
- No InRealm dependency may become mandatory for startup, login, movement, or simulator connectivity.

## 5A. Session owner and region-context gate

A minimal `LLInRealmSessionOwner` now owns the isolated `LLInRealmState` and observes SL region context. It does not yet own an authenticated transport or backend Scene session. Any transport extension must coordinate Scene identity, descriptor revision, transport failure, and InRealm-owned resources without taking ownership of SL Agent or simulator behavior.

Because the visibility polygon is expressed in SL region-local XY, every accepted descriptor must be bound to the SL region coordinate context for which it was issued. Before a teleport, region crossing, reconnect, region reset, or logout invalidates that context, clear the visibility policy. Keep the InRealm session ACTIVE if its own transport remains healthy, but leave filtering fail-open until a fresh descriptor is validated for the new region context. This must never delay or alter native SL region transitions.

Do not infer InRealm activation from SL login. Do not invent backend endpoints, authentication messages, descriptor identity fields, or default parcel geometry. Region identity/revision binding must be agreed with the backend contract before wire-format changes or visibility activation.

See `doc/inrealm-viewer-session-owner-design.md` for the ownership boundary, lifecycle contract, invalidation rules, cleanup semantics, and implementation gates.

## 6. Implementation sequence

1. Complete the clean-baseline Windows and Ubuntu ReleaseOS Viewer/Tests build matrix; inspect actual compiler and test output.
2. Resolve the macOS job failures from available runner metadata; if logs remain unavailable, record the limitation rather than guessing.
3. Record the native SL regression checklist and baseline results.
4. Obtain the documented InRealm2 session and Scene descriptor contract, including region-context binding.
5. Complete source/build validation of the isolated Viewer-side session owner and region-context lifecycle; retain the no-native-input/avatar-hook boundary.
6. Obtain the documented InRealm2 transport/session contract before implementing authenticated descriptor retrieval or UI entry/exit controls.
7. Marshal descriptor responses onto the Viewer main thread and apply them only with the captured Scene-context revision; keep missing/invalid metadata fail-open.
8. Add Scene metadata and terrain/water rendering in small, independently testable changes, without replacing native SL sky/environment behavior.
9. Run the native SL regression checklist after every integration step.

## 7. Acceptance checklist

- Clean Windows ReleaseOS build completes.
- SL login and simulator connectivity work.
- Walk/run/fly and camera controls work.
- Search opens, accepts input, submits queries, and displays results.
- Inventory, chat/IM, build/edit, pie menus, map and teleport work.
- In-parcel objects and avatars retain native rendering, interaction and editing behavior.
- Objects and avatars outside the parcel footprint are not rendered while InRealm is active.
- Objects and avatars outside the configured vertical envelope are not rendered while InRealm is active.
- Objects straddling the parcel or height boundary are handled by spatial-bounds intersection.
- The resident's own avatar and its attachments remain visible.
- The resident's own avatar name tag/chat bubble and HUD attachments remain visible; out-of-Scene remote avatar name tags/chat bubbles are hidden and not nametag-pickable.
- Animesh attached to an avatar follows the wearer's Scene visibility; standalone world Animesh continues to follow its own world position.
- Hover/debug text belonging to out-of-Scene world objects is hidden with its source object; HUD-attachment text remains visible.
- Out-of-Scene remote avatars do not leave a floating voice/speaking indicator; native voice state and SL voice processing remain unchanged.
- HUD icons attached to out-of-Scene world objects are hidden and not icon-pickable; icons on native HUD attachments remain available.
- Particles emitted by out-of-Scene objects are hidden; particles that drift outside the Scene footprint/height envelope are hidden; native HUD particles are unaffected.
- Object-attached sounds from hidden world objects/remote avatars are muted and can resume when the object becomes visible or InRealm mode exits; ambient/parcel streams are unaffected.
- Collision, physics, permissions, simulator coordinates and SL object state are unchanged by visibility filtering.
- Inventory/appearance previews and other non-world render contexts are unaffected.
- Region crossing, teleport, reconnect and logout clear stale region-bound visibility without affecting SL behavior.
- A new region-bound descriptor is required before visibility filtering is re-enabled after a region-context change.
- Disabling, exiting or failing InRealm restores all SL world content without stale hidden state.
- With InRealm disabled, disconnected, or failed, the Viewer behaves as a normal SL Viewer.
- Entering/exiting InRealm never changes the SL avatar's simulator coordinates or native movement authority.


## Scene descriptor freshness guard

The Viewer lifecycle API now exposes a 64-bit Scene-context revision. A Scene owner must capture it before asynchronous descriptor retrieval and pass it to `applySceneDescriptor(descriptor, expected_revision)`. Region invalidation and session lifecycle boundaries advance the revision, so late responses from prior contexts cannot reactivate stale parcel coordinates. No backend transport adapter is connected yet.


## 5B. Implemented region-observer owner slice (2026-12-10)

A minimal `LLInRealmSessionOwner` has been added to the Viewer source/build lists and wired to application lifecycle. It owns the isolated state machine, subscribes to the native Agent Region Changed signal, compares region UUID plus region handle to suppress duplicate notifications, and invalidates the region-local visibility policy only when the coordinate context actually changes. It disconnects before `gAgent.cleanup()` and clears visibility during shutdown.

This owner does not connect to an InRealm2 backend, request Scene descriptors, expose a UI entry point, or transition to ACTIVE automatically. Those steps remain blocked on the documented backend transport/session contract and the corresponding main-thread response dispatch. The revision guard remains mandatory for any future asynchronous descriptor response. Build and runtime validation for this addition are pending.


### Login/logout lifecycle correction

Region observation is started in `LLAppViewer::handleLoginComplete()`, not at process startup, and is stopped before `gAgent.cleanup()` in `disconnectViewer()`. This allows a Viewer process that logs out and then logs in again to re-subscribe for the new Agent/region context. Starting the observer does not connect to InRealm or transition its state to ACTIVE.


### Region context tracker tests

The pure `InRealm::RegionContextTracker` helper is covered by the InRealm visibility gtest target. The tests verify first observation, duplicate Region Changed notifications, UUID changes, handle-only changes, region loss/clear idempotence, and a fresh baseline after reconnect. This exercises the comparison logic independently of the global `gAgent`; it does not replace runtime testing of Boost.Signals2 subscription/unsubscription or the full Viewer lifecycle.


## Current owner implementation status correction (2026-12-10)

The minimal region-observer owner is implemented and wired to `handleLoginComplete()` / `disconnectViewer()`. It owns `LLInRealmState`, tracks Region UUID and handle, suppresses duplicate Region Changed notifications, and disconnects before Agent cleanup. It remains a local lifecycle/region-context owner only: no InRealm backend transport, Scene descriptor fetch, UI entry/exit, or ACTIVE transition is connected. The source implementation and runtime behavior still require a successful Viewer build and in-world regression validation.


## Native selection and object-manipulation audit (2026-12-10)

A source-level audit checked the native selection and interaction paths against the InRealm render-only boundary:

- `LLToolPie::handleMouseDown()`, `handleRightMouseDown()`, hover and release continue to use the existing `LLViewerWindow::pickImmediate()` flow. The right-click path still reaches native pie/context-menu handling.
- `LLPipeline::lineSegmentIntersectInWorld()` continues to traverse the normal SL spatial partitions and does not call the InRealm visibility predicate. Hidden out-of-Scene objects can therefore still be picked; this is deliberate and no pick rejection was added.
- `LLToolFace` continues to use asynchronous picking and native `LLSelectMgr` face selection. `LLSelectMgr::selectObjectOnly()` and `selectObjectAndFamily()` retain native permission checks, selection bookkeeping and simulator messages.
- `LLToolGrabBase` continues to use asynchronous picking, native grab messages and the existing drag lifecycle. No InRealm policy check was added to grab, drag, camera steering or input handling.
- The inspected selection, pie, face and grab files contain no InRealm visibility-policy calls. The only world-geometry gate remains the per-Drawable render submission check in `LLPipeline::stateSort(LLDrawable*, LLCamera&)`.

Conclusion: source inspection supports that objects inside the Scene retain the existing SL selection, face-edit, drag and context-menu code paths; this change does not rewrite or intercept those paths. It also intentionally does not make visually hidden outside objects unpickable. This is not runtime acceptance: build/edit, drag, right-click, land tools and attachment editing still require an in-world regression pass.


### Selection-overlay consistency correction (2026-12-10)

A follow-up audit found that selected-object silhouettes and mesh wireframes are drawn by `LLSelectMgr::renderSilhouettes()` in a separate UI pass, outside the Drawable state-sort filter. The selected-object and highlighted-object overlay loops now consult the same InRealm Drawable predicate for the live world pass. This suppresses stale outlines for selected/hovered out-of-Scene objects while preserving the selection records, native ray picking, edit permissions, drag handling and HUD selection pass. This is a presentation-only correction; it does not make hidden objects unpickable.

The selected-light radius sphere and selection manipulator handles are separate overlays in `LLViewerWindow::renderSelections()`. They have not been altered in this change because their selection-wide rendering semantics need separate review, particularly for mixed multi-selection. Runtime verification is still required.


### Light-radius and manipulator overlay audit (2026-12-10)

The selected-light radius sphere is drawn in `LLViewerWindow::renderSelections()`, separately from Drawable material rendering. Its per-object visitor now checks `InRealm::shouldRenderDrawable()` before drawing a selected light's radius. This hides only the out-of-Scene light visualization; selection records, light parameters and native edit operations remain unchanged.

Translate/rotate/scale handles are selection-wide tools rendered from the aggregate `LLObjectSelection` in `LLViewerWindow::renderSelections()`. They are intentionally not filtered per member: doing so by hiding or rewriting the selection would break native mixed-selection editing and SL permission behavior. In a mixed selection containing both visible and hidden members, the manipulator may remain visible as the native aggregate-selection control. This is accepted to preserve SL editing semantics; no member is silently removed from the selection.


HUD selection overlay exception: the light-radius visitor explicitly bypasses the InRealm Drawable predicate when rendering the HUD selection pass (`for_hud`). This preserves native HUD attachment editing/display even if the wearing avatar is outside the active Scene envelope. The InRealm predicate applies only to world-space light-radius overlays.
