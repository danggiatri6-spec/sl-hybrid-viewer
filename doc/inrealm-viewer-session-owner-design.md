# InRealm Viewer Session Owner Design

Status: design contract with a minimal region-observer owner implemented; transport remains unconnected
Target branch: `inrealm2-clean-sl-baseline`
Scope: Viewer client only

## 1. Purpose

The current `LLInRealmState` is a deterministic lifecycle state machine. A minimal `LLInRealmSessionOwner` now owns it and provides local Viewer lifecycle/Region observation; authenticated transport, active backend Scene identity, UI status, and descriptor retrieval remain unconnected.

The minimal Viewer-side `LLInRealmSessionOwner` is implemented. Further transport/UI expansion remains gated on clean-baseline ReleaseOS build and test validation plus a documented backend contract. The owner coordinates the optional InRealm client feature while leaving Second Life as the sole authority for Agent movement, simulator state, permissions, object interaction, and avatar transforms.

This design does not define or invent an InRealm2 backend endpoint, authentication protocol, websocket message, or persistence model. Those contracts must come from the backend project before a transport adapter is implemented.

## 2. Ownership boundary

The owner may own:

- the `LLInRealmState` lifecycle instance;
- the current authenticated InRealm session handle, once a documented transport exists;
- the current Scene identity and validated descriptor revision;
- InRealm-owned terrain/water presentation resources;
- the reason and status exposed to Viewer UI;
- cleanup of the visibility policy and InRealm presentation resources.

The owner must not own or modify:

- `LLAgent`, Agent region coordinates, movement/flying flags, camera state, or input dispatch;
- simulator object state, permissions, collision, physics, selection, or picking;
- avatar transforms, animation, attachments, HUD, inventory, or SL asset ownership;
- native SL login, region connection, logout, or simulator protocol.

No InRealm session state may be inferred from successful SL login.

## 3. Lifecycle contract

The intended transitions are:

1. Explicit user request to enter InRealm: `DISABLED -> CONNECTING`.
2. A documented InRealm transport authenticates and returns a valid active Scene identity: `CONNECTING -> ACTIVE`.
3. Before requesting a descriptor, the owner captures `LLInRealmState::getSceneContextRevision()`. A validated Scene descriptor is accepted only when the owner supplies that same revision to `applySceneDescriptor(descriptor, expected_revision)` and the revision remains current. while ACTIVE.
4. Explicit user exit: `ACTIVE/CONNECTING -> EXITING -> DISABLED`.
5. InRealm transport loss, authentication expiry, invalid session response, or unrecoverable Scene failure: `CONNECTING/ACTIVE -> FAILED`; immediately clear visibility and InRealm-owned presentation.
6. User retry after failure: `FAILED -> DISABLED -> CONNECTING`.

The current state machine already supports the core lifecycle and fail-open clearing. The owner must not bypass it or directly mutate the global visibility policy.

## 4. Region-scoped descriptor safety

The parcel polygon uses SL region-local XY coordinates. Those coordinates are meaningful only in the region coordinate frame for which the descriptor was issued.

Therefore:

- bind each accepted descriptor to the current SL region identity/context and a descriptor revision;
- clear the active visibility policy before the Viewer changes to a different region coordinate frame (teleport, region crossing, reconnect, or region reset);
- do not reuse a previous region's polygon in a new region;
- keep the InRealm session ACTIVE if its transport remains healthy, but leave visibility filtering fail-open until a fresh descriptor is validated for the new region;
- if the backend descriptor contract cannot identify or safely bind the Scene to a region context, do not activate parcel visibility.

This is a presentation safety rule only. It must not delay, reject, or alter SL teleport, region crossing, login, or simulator reconnection.

The existing descriptor v1 geometry fields remain unchanged by this design. Region identity/revision binding is an integration requirement to resolve with the backend contract, not a fabricated field added to the wire format.

## 5. Viewer integration points

The minimal owner is a Viewer-only object with explicit lifecycle calls:

- start region observation from `LLAppViewer::handleLoginComplete()`, after the Agent/region context is established;
- stop and disconnect the Region Changed subscription before `gAgent.cleanup()`;
- invalidate region-bound visibility when the observed Region UUID/handle context changes;
- clear region-local visibility on SL logout/disconnect without pretending that the independent InRealm transport necessarily failed;
- re-subscribe after a later successful login in the same Viewer process;
- keep explicit enter/exit UI and all network operations separate from this observer.

Do not put network I/O in `LLAppViewer::init()`, the per-frame idle loop, or native SL movement/input callbacks. Do not make startup or SL login depend on InRealm availability.

## 6. Visibility activation gate

Visibility filtering is permitted only when all conditions hold:

- the user explicitly entered InRealm;
- the InRealm session state is ACTIVE;
- the transport/session has not been reported failed;
- a descriptor has passed schema and geometry validation;
- the descriptor is bound to the current SL region context;
- the descriptor revision is current.

Any missing, stale, invalid, or mismatched condition clears the active policy (fail-open). Local avatar visibility remains unconditional as already specified by the visibility policy.

The descriptor must never be synthesized from local defaults, guessed parcel coordinates, or a successful SL login response.

## 7. Error and cleanup semantics

Cleanup must be idempotent. It must:

- clear the active parcel/height visibility policy first;
- stop and release only InRealm-owned transport/session resources, if present;
- release only InRealm-owned scene/terrain/water resources;
- preserve all native SL state and resources;
- leave all SL world content visible when InRealm is disabled, connecting, exiting, failed, disconnected, or awaiting a region-matched descriptor.

A failure in InRealm must not call `forceDisconnect()`, alter SL connection state, or block normal Viewer shutdown.

## 8. Implementation gates

Before extending the owner beyond local lifecycle and Region observation:

1. Complete the current Windows and Ubuntu ReleaseOS Viewer/Tests matrix and inspect actual compiler/test output.
2. Resolve the macOS job failures from available runner metadata; if logs remain unavailable, record the limitation rather than guessing.
3. Obtain the documented backend session and Scene descriptor contract. Until then, transport methods remain interfaces/design only.
4. Add unit tests for explicit entry, retry, active transport loss, idempotent shutdown, region-context invalidation, stale descriptor rejection, and fail-open restoration.
5. Add integration tests proving SL region changes and logout do not interfere with native SL movement, camera, UI, selection, or simulator behavior.
6. Only then add the authenticated transport adapter and UI entry point in separate reviewable commits.

## 9. Current status

Implemented: isolated lifecycle state machine, validated parcel/height visibility policy, descriptor parser, drawable adapter, render-only filter, and `LLInRealmState::invalidateSceneContext()`. The invalidation API clears the region-local visibility policy without changing an ACTIVE InRealm session state; a fresh descriptor can then be applied.

Source review confirmed that `LLAgent::addRegionChangedCallback()` emits after the Agent region context is updated, including duplicate notifications when the region pointer is unchanged. The implemented owner subscribes to this signal, compares Region UUID and handle, and calls `invalidateSceneContext()` only for a real context change. No InRealm dependency is added to `LLAgent`.

Implemented: a 64-bit Scene-context revision token in `LLInRealmState`, captured before asynchronous descriptor requests and required by `applySceneDescriptor(descriptor, expected_revision)`. Stale responses are rejected without clearing a newer valid policy.

Not implemented: authenticated transport, backend descriptor retrieval, backend-defined Scene/SL Region binding, user-facing enter/exit UI, asynchronous main-thread response dispatch, owner-specific unit tests, or runtime acceptance tests.

The visibility policy is therefore dormant unless a caller explicitly supplies a valid descriptor while the state is ACTIVE. This is not an end-to-end InRealm session integration.


## Descriptor request freshness requirement

Every asynchronous descriptor request must capture the state revision before it is dispatched. On completion, the owner must apply the descriptor using that captured revision. Region invalidation and session lifecycle boundaries advance the revision. A stale response is rejected without clearing a newer valid descriptor. Descriptor application must be serialized onto the Viewer/main thread; the revision check does not make the state machine itself thread-safe.


## Region callback nuance

`LLAgent::setRegion()` emits the Region Changed signal after updating `mRegionp`, but the signal emission is outside the `mRegionp != regionp` conditional. The implemented owner therefore compares the current Region UUID/context with the last observed value and calls `invalidateSceneContext()` only when the actual region context changes. It does not invalidate the Scene on every callback unconditionally. The revision token prevents stale asynchronous responses, while the owner-side Region identity check prevents needless invalidation on repeated notifications.


## 10. Partial owner implementation (2026-12-10)

A minimal `LLInRealmSessionOwner` now exists in `indra/newview/inrealm/` and is wired to the Viewer lifecycle:

- It owns an `LLInRealmState` instance.
- It subscribes to `LLAgent::addRegionChangedCallback()` without adding InRealm dependencies to `LLAgent`.
- It snapshots the current region identity and handle, then compares both on each callback. Duplicate notifications for the same region context do not invalidate a valid descriptor.
- A real context change invalidates the region-local visibility policy while keeping a healthy InRealm state ACTIVE.
- `stop()` clears the region-local policy and disconnects the Boost.Signals2 connection before `gAgent.cleanup()`.
- The owner is lazily constructed by the Viewer and started from the existing login-complete hook after the Agent/region context is established; it does not start a network request or enter ACTIVE automatically.

This is deliberately only the lifecycle/region-observation slice. There is still no backend transport, no descriptor retrieval, no UI entry action, and no asynchronous response dispatch. A future transport must capture the state revision before dispatch, marshal the response to the Viewer mainloop, and call `applySceneDescriptor(descriptor, captured_revision)` there. No Scene descriptor is fabricated and no session is activated by SL login.

The owner has source-level integration only. Build, unit-test, and in-world runtime validation are pending on the latest PR head.


### Login/logout lifecycle clarification

The owner now starts from `LLAppViewer::handleLoginComplete()`, immediately before the existing login-completed signal, rather than during application initialization. This matters because Viewer logout can call `disconnectViewer()` and later return to the login screen without restarting the process. The owner stops before `gAgent.cleanup()`; a subsequent successful login starts the observer again and snapshots that login's current Region context. This observer start is not InRealm activation and performs no network request.


### Region context tracker tests

The pure `InRealm::RegionContextTracker` helper is covered by the InRealm visibility gtest target. The tests verify first observation, duplicate Region Changed notifications, UUID changes, handle-only changes, region loss/clear idempotence, and a fresh baseline after reconnect. This exercises the comparison logic independently of the global `gAgent`; it does not replace runtime testing of Boost.Signals2 subscription/unsubscription or the full Viewer lifecycle.
