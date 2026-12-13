# Legacy HybridWorld SL-Native Regression Audit

Date: 2026-12-10

## Scope and conclusion

This audit compares the legacy `hybridworld-dev` implementation against the clean Viewer baseline `dafb28b207a4c0f96235a3789f289d5c843025a2`, and verifies that the corresponding core files on `inrealm2-clean-sl-baseline` contain no HybridWorld/InRealm hooks.

The reported loss of SL-native behavior is explained by explicit control-flow changes in the legacy implementation. It is not an inherent limitation of adding an InRealm scene renderer.

**Architecture decision:** do not port the legacy HybridWorld control hooks into InRealm2. SL Viewer remains authoritative for Agent movement, avatar state, camera, input, menus, picking, tools, simulator communication, and UI. InRealm may add scene/terrain/water presentation, but must not replace or suppress those systems.

## Verified findings

| Area | Legacy implementation | User-visible consequence | Priority |
|---|---|---|---|
| Agent locomotion | `llagent.cpp::LLAgent::updateAgentPosition()` skips `propagate()` and `rotate()` while HybridWorld is active and clears general camera keys. | SL walking, turning and native Agent movement stop. | P0 |
| Native movement producers | `llappviewer.cpp` suppresses Agent autopilot and game-control updates while active; entry also stops autopilot, clears locomotion state, and sends STOP control flags. | Click-to-walk, game-controller movement, and other native movement paths are interrupted. | P0 |
| Keyboard bindings | `llviewerinput.cpp::isHybridWorldBlockedAgentBinding()` blocks jump, fly, walk/run, turn, sit, teleport/walk-to and other Agent-mutating bindings; `scanKey()` enforces the block, including remapped bindings. | Fly, jump, movement, sit and related shortcuts fail by design. | P0 |
| Right mouse | `llviewerwindow.cpp::handleRightMouseDown()` captures world-view right-click for HybridWorld camera dragging and returns before native mouse handling. | Native SL Pie Menu/right-click actions do not receive the event. | P0 |
| Camera | `llappviewer.cpp` calls `HybridWorldViewerBridge::updateCamera()` after the native camera/flycam update. | Native camera results can be overwritten by the HybridWorld camera. | P0 |
| Avatar presentation | `llvoavatar.cpp` applies and later reverses a HybridWorld presentation offset/rotation on the avatar root. | Avatar presentation is coupled to InRealm state and risks visual/transform inconsistency. | P1 |
| SL render filtering | `pipeline.cpp` skips selected SL terrain, water, grass and tree partitions when configured to hide them, while separately drawing the HybridWorld scene. | SL terrain/world objects disappear; this is presentation filtering, not a replacement collision/physics system. | P1 |
| Object picking | `pipeline.cpp` skips selected SL partitions during ray picking and rejects hits through `shouldRenderViewerObject()`. | Selection, context actions and visible/pickable object behavior can diverge. | P1 |
| Build/edit tools | Legacy hooks were added in manipulator, move, object panel, brush, placer, select and pie-tool source files. | Build/edit behavior is at risk of being redirected or filtered in HybridWorld. Each hook needs a separate native regression check. | P1 |
| Search | The reviewed HybridWorld hooks do not establish that Search failure is caused by mode switching. PR #47 changes Search/CEF fallback separately. | Search/CEF must be diagnosed independently; do not attribute it to InRealm without reproducing and tracing it. | Separate investigation |

## Key code paths reviewed

- `indra/newview/llagent.cpp`: HybridWorld include, region-change exit path, locomotion-state clearing, and active-mode branch in `updateAgentPosition()`.
- `indra/newview/llappviewer.cpp`: active-mode suppression of native movement producers; entry/exit handling; post-native camera override.
- `indra/newview/llviewerinput.cpp`: movement-key routing and Agent-binding suppression.
- `indra/newview/llviewerwindow.cpp`: right-button camera capture, mouse drag routing, and HybridWorld camera zoom/mode handling.
- `indra/newview/pipeline.cpp`: SL spatial partition render filtering, HybridWorld scene render calls, and object-picking filters.
- `indra/newview/llvoavatar.cpp`: presentation transform offset/rotation application and restoration.
- Build/edit hooks also exist in `llmaniprotate.cpp`, `llmanipscale.cpp`, `llmaniptranslate.cpp`, `llmoveview.cpp`, `llpanelobject.cpp`, `llpanelvolume.cpp`, `llselectmgr.cpp`, `lltoolbrush.cpp`, `lltoolpie.cpp`, `lltoolplacer.cpp`, and `lltoolselect.cpp`.

## Required InRealm2 implementation rules

1. **No Agent interlock:** do not suppress `propagate()`, `rotate()`, autopilot, game-control updates, AgentUpdate, fly/jump/sit, or native key bindings.
2. **No input interception:** do not consume or remap standard SL keyboard/mouse events for InRealm locomotion. InRealm mode toggle may use a dedicated UI command, not a replacement movement router.
3. **No camera takeover:** do not call an InRealm camera update after SL's native camera update. The native SL camera remains the sole camera controller.
4. **No right-click capture:** preserve the complete native mouse event path and Pie Menu.
5. **No Avatar transform rewrite:** InRealm scene transforms must not offset/rotate the SL Agent or avatar root.
6. **Rendering is additive and scoped:** InRealm terrain/water/scene rendering must not require disabling SL Agent, tools, object lifecycle, collision, or simulator systems. Any optional SL visual hiding must be a render-only policy with independent picking semantics and explicit user choice.
7. **Picking remains native:** do not skip SL picking partitions as a side effect of scene rendering. Define a deliberate selection policy without breaking SL context menus or editing.
8. **Fail open:** if InRealm scene loading, rendering, or connection fails, the viewer continues as a normal SL Viewer.

## Repair sequence on the clean branch

The clean branch has been checked for the five core files below; none currently contains HybridWorld/InRealm hooks:

- `llappviewer.cpp`
- `llagent.cpp`
- `llviewerinput.cpp`
- `llviewerwindow.cpp`
- `pipeline.cpp`

Therefore the preferred repair is **not** to transplant and patch the legacy implementation. Continue from the clean branch and implement only isolated presentation integration:

1. Keep the existing SL Agent/input/camera/tool code paths unchanged.
2. Add InRealm scene lifecycle behind a separate controller/state machine that has no Agent/input/camera dependencies.
3. Add terrain and water rendering through a clearly scoped render extension; keep native SL rendering and picking intact by default.
4. Add a minimal InRealm menu/status UI using existing Viewer UI patterns.
5. Add regression tests before enabling optional SL visual filtering.

## Acceptance tests before calling InRealm2 functional

- Walk, run, turn, jump, fly, land, sit/stand, autopilot and game-controller movement work exactly as in ordinary SL.
- Mouse-look, camera orbit/zoom, first/third-person and flycam work normally.
- Right-click on an avatar, object, terrain and empty world opens the expected native SL context menu.
- Search, Inventory, Chat/IM, Friends/Groups, Map/Teleport, Voice/Media and native UI remain available.
- Build/Edit, select, move, rotate, scale, place and terrain tools retain native SL behavior.
- SL objects remain selectable and their native interaction/collision behavior is unchanged.
- Enabling, disabling, failing to load, or disconnecting InRealm does not alter SL Agent position, rotation, movement state, or camera state.
- Repeat all tests both before and after entering/exiting InRealm.

## Important distinction

The above audit proves that the legacy code contains explicit suppressions/overrides matching several reported failures. It does not prove that every reported issue (especially Search/CEF) has the same cause, nor does it establish that a new InRealm implementation has passed a full Windows Viewer build. A full build and in-world regression pass are still required.
