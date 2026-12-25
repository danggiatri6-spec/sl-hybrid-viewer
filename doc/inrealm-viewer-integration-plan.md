# InRealm Viewer Integration Plan

Status: baseline-first implementation plan
Target branch: `inrealm2-clean-sl-baseline`
Baseline: `dafb28b207a4c0f96235a3789f289d5c843025a2`

> **Architecture correction — 2026-12-12:** The initial InRealm Mode must not hide, filter, mute, or make unpickable any native SL world content. SL objects, avatars, terrain, sky, particles, HUD, attached audio, selection overlays and native interaction remain on their existing Viewer paths. The parcel/height visibility subsystem described in the historical sections below is deferred and is not connected to native rendering. This correction supersedes any earlier paragraph in this document that describes active SL-world filtering.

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
- Optional future visibility extension: parcel footprint and vertical envelope (deferred; not part of initial InRealm Mode)
- UI entry point: a small menu/floater to enter, inspect status, configure visibility bounds, and exit InRealm

The backend adapter must consume documented InRealm2 APIs; it must not own backend business logic.

## 4. Coordinate, parcel and rendering rules

- SL Agent/avatar coordinates remain exclusively in the SL simulator region. The InRealm Scene never owns or updates the avatar's activity transform.
- Scene-local terrain and water data use their own documented coordinate frame and are adapted only at the rendering boundary.
- InRealm terrain/water are additive presentation layers. They do not replace SL region authority, mutate SL terrain samples, send simulator terrain edits, or change SL collision/physics.
- Keep native SL world objects, avatars, trees, grass, particles, HUD, attached audio, selection overlays and all picking/editing paths visible and operational in both modes.
- Do not apply a parcel-footprint or vertical-envelope predicate to SL Drawable submission, avatar/HUD rendering, particles, audio, selection, picking, collision or permissions.
- Preserve native SL sky, sun, clouds, environment lighting and water behavior unless a separately approved adapter explicitly supplies an InRealm surface without suppressing SL content.
- Any future visibility feature requires a separate product decision, explicit UI semantics and independent regression coverage. It must not be implicitly activated by the initial InRealm Scene descriptor.

## 5. Failure and lifecycle behavior

- InRealm is opt-in and disabled by default.
- Connection, parsing, asset, transport-loss, or rendering failures transition to Failed without blocking SL login or native Viewer operation. The state machine accepts both CONNECTING -> FAILED and ACTIVE -> FAILED.
- Exiting or failing InRealm releases only InRealm-owned resources and restores the normal SL presentation path, including all previously visible SL content. Session loss after activation (not only initial connection failure) must transition ACTIVE -> FAILED and clear visibility immediately.
- Missing or invalid optional visibility metadata must never affect native SL content; the initial mode does not filter SL content at all.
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
- Native SL objects and avatars remain rendered while InRealm is active, regardless of parcel footprint.
- Native SL objects and avatars remain rendered regardless of the optional vertical envelope.
- Parcel/height boundary filtering is deferred and is not applied to native SL rendering.
- All SL avatars and attachments remain visible through the native Viewer paths.
- Native avatar name tags, chat bubbles and HUD attachments remain visible and use native picking.
- Attached and standalone Animesh remain on the native SL rendering path.
- Hover/debug text remains on the native SL HUD path.
- Voice/speaking indicators and SL voice processing remain unchanged.
- HUD icons remain visible and use native picking.
- Native world and HUD particles remain visible.
- Object-attached sounds, ambient streams and parcel audio remain on native SL audio rules.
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
