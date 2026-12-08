# InRealm Viewer First-Release Plan

**Status:** Product scope and implementation gates  
**Target:** The native Windows SL Hybrid Viewer, with InRealm as an independent world runtime  
**Release rule:** Free roaming, real-time multiplayer presence, and collaborative object editing ship together. None is deferred to a later release.

## 1. Product contract

The Viewer is one application with two coordinated modes:

- **SL native mode:** Second Life remains authoritative for SL regions, Agent state, Avatar appearance/attachments, inventory, HUD, chat, IM, social features, native object interactions, and Simulator-mediated actions.
- **InRealm mode:** InRealm is authoritative for its world, local character movement, collision, scene entities, presence, object editing, and persisted world state.
- **Transition layer:** A dedicated HybridWorld lifecycle coordinates input ownership, camera/presentation, scene resources, network sessions, and deterministic restoration of SL state.

These modes share the Viewer process and common rendering/UI infrastructure. They do not share object authority or world data models.

### Non-negotiable authority boundaries

1. SL Simulator position and region state remain SL-authoritative.
2. InRealm character position and motion are InRealm-authoritative.
3. The visible local Avatar is a presentation result; it must not write InRealm movement back into SL AgentUpdate.
4. InRealm entities are not `LLViewerObject` instances and must never be silently converted into SL objects.
5. SL-owned objects/HUD/attachments retain their existing permission and native interaction rules.
6. InRealm edits go through an InRealm Authoring API and are persisted by the InRealm runtime.
7. The SL anchor is a transition/presentation frame, not a substitute for the user's InRealm world position.

## 2. First-release vertical slice

A release candidate is not complete until this entire flow passes in a Windows Viewer:

1. Log in to SL and enter a locally or remotely provisioned InRealm scene package.
2. Load the scene and spawn at its declared InRealm spawn transform.
3. Walk, strafe, turn, look around, jump, fall, land, and collide with walls, furniture, slopes, and stairs without the SL Agent position pulling the presentation Avatar back.
4. A second authenticated user joins the same world and sees the first user's Avatar move smoothly; both users see join/leave and reconnect state correctly.
5. A user creates a supported InRealm primitive or places a GLB asset instance.
6. The second user sees the created entity; either authorized user can move, rotate, or scale it, and both clients converge on the same server-accepted revision.
7. Delete, save, undo/redo, reconnect, and re-enter preserve the authoritative world state and permissions.
8. Exit InRealm, teleport, disconnect, and failure paths restore SL movement, camera, Avatar root transform, picking, and native tools without residual HybridWorld input or presentation offsets.

A demo with one client, locally simulated peers, or client-only object changes does not satisfy this release gate.

## 3. Module boundaries

Keep `HybridWorldController` as a lifecycle/composition root. It must not become the implementation home for every subsystem.

| Module | Owns | Must not own |
|---|---|---|
| `core/lifecycle` | Mode transitions, cleanup, rollback, SL anchor snapshot | Physics, object persistence, network protocol |
| `scene` | Manifest, scene graph, asset resolution, environment, streaming, unload | Avatar input, server authority |
| `avatar` | Kinematic movement, collision queries, camera, presentation pose | SL authoritative Agent position |
| `multiplayer` | Authenticated session, transport, presence, replication, interpolation, AOI | Local scene rendering or UI |
| `editor` | Stable entity registry, selection, gizmos, authoring commands, undo/redo | SL object selection/permissions |
| `ui` | Scene browser, status, hierarchy, inspector, editor panels | Direct socket or persistence writes |
| `diagnostics` | FPS, frame time, memory, collision/network/streaming metrics | Runtime authority |

UI calls module interfaces; modules do not call UI controls. The controller wires dependencies and coordinates lifecycle only.

## 4. Dependency-ordered implementation plan

### Gate 0 — Build and integration baseline (parallel prerequisite)

- Pin the Windows build configuration and record the exact Viewer source revision/toolchain.
- Build the current branch before expanding the patch surface.
- Configure and run the standalone HybridWorld CMake tests and CTest.
- Add a repeatable Windows build/CTest workflow where repository infrastructure permits.
- Record failures as blockers; do not treat source inspection or a green unrelated workflow as proof of this branch.

**Acceptance:** A clean checkout builds the Windows Viewer and passes all standalone tests. The test report records commit SHA, compiler/toolchain, commands, and results.

### Gate 1 — Runtime ownership and lifecycle contract

- Formalize SL-native, InRealm-active, entering, exiting, reconnecting, and failed states.
- Make input, camera, picking, Avatar presentation, scene, and network ownership transitions explicit and reversible.
- Ensure all exit paths share idempotent cleanup.
- Add state-transition tests for failed load, failed connect, teleport, region change, SL disconnect, and repeated enter/exit.

**Acceptance:** Every failure/exit path returns the Viewer to native SL behavior; no stuck keys, mouse capture, camera override, selected InRealm entity, network worker, or presentation delta remains.

### Gate 2 — Complete local locomotion and camera (first-release P0)

- Implement a kinematic character controller with normalized diagonal movement, forward/backward, strafe, independent turn, mouse look, jump edge detection, gravity, grounded state, fall/land, and optional flight only if explicitly enabled by world permissions.
- Replace the current ambiguous A/D behavior with distinct strafe and turn bindings; preserve a configurable key map.
- Add capsule-vs-world collision or an equivalent swept-volume controller. AABB-only overlap tests are a temporary compatibility path, not the final collision contract.
- Support walkable slopes, configurable step height, stair traversal, ceilings, wall sliding, and stable grounding.
- Add third-person follow camera, first-person toggle, mouse capture/release, camera obstruction handling, and camera collision.
- Keep camera pose in InRealm coordinates and map presentation through the same immutable space transform.
- Add deterministic simulation time-step handling and prevent large frame hitches from tunnelling through colliders.

**Acceptance:** In a test scene containing walls, corners, furniture, stairs, ramps, low ceilings, and uneven terrain, a user can continuously move in all directions, turn independently, look around, jump, and land without penetration, falling through the floor, camera clipping, or SL AgentUpdate snapping the Avatar back. Chat/text focus, Alt-Tab, mouse release, and mode exit always stop movement safely.

### Gate 3 — Authenticated InRealm multiplayer (first-release P0)

- Replace the experimental raw WebSocket path with the production InRealm session contract: authenticated user/session, world membership, protocol version, heartbeat, server snapshot, join/leave, reconnect, and explicit error states.
- Use secure transport (TLS/WSS) and short-lived credentials supplied by the InRealm authentication/session layer. Never embed credentials or a reusable WebSocket key in the Viewer.
- Make the InRealm server authoritative for accepted movement, world membership, entity revisions, and permissions. Client prediction is presentation only.
- Send input or bounded movement intents where feasible; validate speed, acceleration, teleport distance, world bounds, sequence, timestamp, and ownership server-side.
- Interpolate remote Avatar snapshots using a time buffer; handle jitter, packet loss, stale/out-of-order sequence numbers, disconnect, and rejoin snapshot.
- Add AOI/interest management so clients receive only relevant presences/entities.
- Replicate motion state needed by the Avatar presentation layer (idle/walk/run/jump/fall/land and supported animation state).
- Expose network RTT, jitter, packet loss, queue depth, and reconnect count to diagnostics.

**Acceptance:** Two or more separately authenticated Viewer clients in the same InRealm world see each other's join/leave and movement with smooth interpolation. Disconnect/reconnect restores the authoritative presence snapshot. A modified client cannot force an invalid authoritative position or impersonate another user. Tests must run against the actual InRealm service contract, not only a local echo server.

### Gate 4 — Stable InRealm entity model and collaborative editing (first-release P0)

- Introduce a persistent entity model independent of SL objects:
  `entity_id`, `world_id`, `asset_id`, transform, primitive/model type, material, owner, permissions, revision, and lifecycle timestamps.
- Create an object registry mapping runtime render instances to stable entity IDs. GLTF node/primitive indices remain asset-local hit metadata only; they are not persistent entity identity.
- Support create cube/sphere/cylinder/cone and place a GLB asset instance.
- Implement selection, visible selection outline, translate/rotate/scale gizmos, numeric transform fields, delete, duplicate, and basic material changes.
- Add undo/redo as authoring commands with server-accepted revisions, not as local-only scene snapshots.
- Define conflict behavior: optimistic local preview, server validation, revision check, authoritative acknowledgement/rejection, and rollback/rebase on conflict.
- Add permissions for owner/editor/visitor and enforce them on the server for create, transform, delete, and publish.
- Persist all accepted entity changes in the InRealm world runtime. Re-entering or reconnecting must load the same state.
- Keep imported static scene geometry distinct from editable entity instances; do not mutate the source GLB asset when editing an instance.

**Acceptance:** Two clients can create and manipulate the same entity concurrently. Both converge to one server-authoritative transform/revision; unauthorized edits are rejected; delete/create/transform survive reconnect and re-entry; undo/redo produces the same result on both clients.

### Gate 5 — Scene package lifecycle and scalable loading

- Keep the existing manifest/GLB/collision/heightmap validation as the initial package format.
- Expand the manifest into a versioned scene package contract for environment/sky, terrain, water, collision, entity seeds, asset dependencies, and coordinate metadata.
- Add asynchronous loading, progress reporting, cancellation, bounded retry, clear error states, and safe rollback.
- Add asset resolver and connect the content-addressed cache to authenticated InRealm manifests/downloads. Cache hits must still respect authorization and manifest trust.
- Add region/chunk streaming, visibility culling, LOD, dependency tracking, active-use leases, and deterministic unload.
- Keep collision data available before allowing a user to walk into an unloaded area; define conservative streaming boundaries.
- Treat remote manifest authenticity separately from SHA-256 integrity. Require a trusted signature or authenticated server binding before production distribution.

**Acceptance:** Small indoor, medium residential, and large outdoor scenes load without blocking the render thread. Progress/error/retry are visible. Moving between streamed areas does not expose missing collision or unload active assets. Repeated load/unload does not leak memory or invalidate active entities.

### Gate 6 — First-release Viewer UI

- Add an InRealm scene entry/browser panel within the native Viewer; do not create a separate Preview application.
- Add world status (connecting, connected, reconnecting, saving, error), loading progress, and explicit enter/exit controls.
- Add editor toolbar, scene hierarchy, object inspector, transform controls, and permission-aware actions.
- Keep SL chat, IM, HUD, inventory, and native social surfaces available according to the chosen input/focus policy.
- Add clear keyboard/mouse focus rules and a visible way to release mouse capture.

**Acceptance:** A new user can select a world, enter it, understand connection/loading/saving state, edit an object, and exit without changing debug settings or manually editing local config files.

### Gate 7 — Release performance and soak validation

- Instrument FPS/frame time, CPU/GPU/memory, visible entity count, draw calls, collision time, scene load time, cache hit/miss, RTT/jitter, packet queue depth, and entity replication rate.
- Test indoor, residential, and large outdoor scenes; 2, 10, and target-scale concurrent users; simultaneous editing; network impairment; and long-running sessions.
- Verify resource release and stable memory after repeated scene changes.
- Establish minimum supported hardware and target performance budgets before public release.

**Acceptance:** No critical crash, state corruption, stuck input, unbounded memory growth, or divergence of authoritative world state during the agreed soak and load tests. Performance budgets are documented and reproducible.

## 5. Current code audit: what exists and what it proves

| Area | Existing foundation | Gap before first release |
|---|---|---|
| Space mapping | PR #14 reversible SL-anchor/InRealm transform and presentation separation | End-to-end runtime verification; camera, collision, editor, and network must all use the same frame |
| Scene package | PR #10 manifest, GLB integrity/path validation, AABB collision CSV, heightfield grounding | Synchronous local load; no streaming, authenticated remote download, full terrain/environment, or triangle collision |
| Locomotion | Local controller with forward/backward, A/D strafe, arrow-key turning, normalized diagonal speed, run, jump, gravity, basic AABB/ramp/heightfield handling | Mouse-look/camera system is absent; collision and step handling are not yet a robust character controller |
| Multiplayer | Experimental WebSocket client and pose packet path | Not production-authenticated; no proven InRealm auth binding, authoritative movement, AOI, snapshot lifecycle, robust interpolation, or production transport validation |
| Picking | SL/HybridWorld click routing and GLTF triangle raycast; PR #14 currently includes a visible wireframe overlay | No stable editable identity for imported mesh subparts, no transform gizmo or authoring command pipeline |
| Editing | Registered scene objects and basic proxy rendering/selection | No complete primitive/GLB instance workflow, persistent entity model, permissions, undo/redo, or collaborative revision control |
| Cache | PR #11 content-addressed cache design/storage primitive | Not yet connected to authenticated manifest/download/asset resolver; injected hash provider and production hardening remain |
| UI | Existing Viewer UI infrastructure | No complete InRealm world browser/status/editor workspace |
| Validation | Standalone test sources and prior source-level reviews | Current PR head has not been proven by Windows build, CTest, or full multi-client GUI acceptance |

## 6. Existing PR reuse and integration order

Do not discard these branches or claim they complete the first-release feature set.

| PR | Reuse decision | Integration note |
|---|---|---|
| #1 — hidden SL object picking | Reuse | Preserve native SL selection/picking isolation; regression-test HUD, attachments, avatar, and allowed SL objects |
| #2 — SL object rendering/interaction allowlist | Reuse | Preserve permission-aware native rendering; verify SL click/sit/media behavior during mode transitions |
| #8 — parcel-aware SL object allowlist | Reuse | Keep SL ownership admission separate from InRealm entity permissions |
| #10 — scene package loading | Reuse | Local package validation is a foundation only; extend it for authenticated remote resolution and streaming |
| #11 — asset cache | Reuse selectively | Storage primitive is not a production asset pipeline until hash provider, auth, downloader, resolver, leases, and tests are integrated |
| #12 — free-roam heading/anchor decoupling | Reuse | Removes a heading gate; does not itself complete locomotion, camera, or collision |
| #14 — space transform foundation | Reuse | Retain transform/anchor/ray/picking/selection-overlay work; do not interpret it as proof of movement, multiplayer, or editing completion |

Keep the existing stacked-PR base relationships intact. Do not merge or rebase stacked branches as part of this plan without an explicit integration review.

## 7. Immediate next engineering tasks

The next code work should proceed in this order:

1. Establish a reproducible Windows build and run current standalone tests against the exact PR head.
2. [Implemented in commit `d34c90e`] Split locomotion input semantics into A/D strafe vs arrow-key turn, normalize diagonal speed, prevent movement keys from leaking to SL while UI focus is active, and add automated movement test source. Execution of the test binary is still pending.
3. Design and implement the dedicated camera controller and integrate it with the same InRealm-to-presentation transform.
4. Replace the current AABB overlap approximation with a swept capsule/character collision contract and stair/slope tests.
5. In parallel, define the InRealm production multiplayer protocol with the backend team; do not extend the experimental client as if it were already production-ready.
6. Define the stable InRealm entity schema and Authoring API contract before adding drag gizmos.
7. Integrate multiplayer entity commands and server revision handling; then implement editor gizmos and undo/redo.
8. Add the world browser/status/editor UI and run the complete multi-client vertical-slice acceptance.

## 8. Merge and release policy

- No PR is merged solely because its source diff looks complete or its GitHub mergeability flag is true.
- No feature is marked complete without automated tests plus Windows Viewer validation for the relevant path.
- No local echo-server test is counted as production multiplayer acceptance.
- No client-only object transform is counted as collaborative editing.
- No local GLB loading success is counted as production scene distribution.
- Release readiness is determined by the end-to-end vertical slice in Section 2, not PR count or line count.
