> **Status update — 2026-12-12:** Deferred optional extension only. This specification does not authorize the initial InRealm Mode to hide, filter, mute, or make unpickable native SL content. The initial Viewer integration preserves native SL object/avatar/terrain/particle/HUD/audio/selection rendering and interaction. Do not connect this policy to live render paths unless a separate product decision explicitly approves it.

# InRealm Parcel and Vertical Visibility Specification

Status: approved Viewer-side behavior contract
Scope: `sl-hybrid-viewer` client rendering only
Related plan: `doc/inrealm-viewer-integration-plan.md`

## 1. Product behavior

An InRealm Scene is presented through a bounded visibility window over the existing SL region. The resident continues to inhabit and operate in SL normally. InRealm does not create a second avatar, agent, movement system, simulator session, or interaction model.

When a Scene is active, the Viewer presents:
- SL objects whose spatial bounds intersect the Scene parcel footprint and allowed vertical range;
- SL avatars whose world positions are inside that footprint and vertical range;
- the resident's own avatar, always;
- InRealm-owned terrain and water presentation.

Everything outside that presentation volume is visually hidden from the world view. This is not an SL parcel permission change and must not send any hide/delete/update request to the simulator.

## 2. Scene visibility parameters

The Scene metadata consumed by the Viewer must provide:

- `parcel_footprint`: a valid polygon or equivalent bounded region in SL region-local XY coordinates, with a clearly specified coordinate origin and units (meters);
- `reference_plane_z`: the vertical reference plane in SL region-local meters;
- `min_height_below`: non-negative distance below the reference plane;
- `max_height_above`: non-negative distance above the reference plane.

The resulting vertical interval is inclusive:

```
z_min = reference_plane_z - min_height_below
z_max = reference_plane_z + max_height_above
```

The visibility volume is the intersection of the XY footprint and this vertical interval. The distances are configuration values, not hard-coded constants. If the Scene uses different terrain layers with different reference planes, the visibility contract must explicitly identify which Scene-level envelope applies to SL content; terrain-layer elevation alone must not silently redefine avatar/object visibility.

## 3. Classification rules

### 3.1 Objects

- Use world-space drawable/object bounds, not only the root prim origin.
- An object is visible if its bounds intersect both the parcel footprint prism and vertical interval.
- An object wholly outside either boundary is hidden.
- A linkset is classified consistently as a unit using the union of its root and descendant prim bounds; a boundary-crossing member keeps the whole linkset visible to avoid partial disappearance during editing.
- Every object directly or indirectly attached to an avatar is governed by the owning resident avatar, including animated-object attachments; do not classify it by the attachment/control-avatar origin independently.

### 3.2 Avatars

- Other avatars are visible only when their world position is inside the footprint and vertical interval.
- The local resident avatar is always visible, including when the camera or avatar bounds touch a boundary.
- Avatar attachments follow the owning avatar's visibility decision.
- Do not alter avatar transforms, animation state, name tags, mute state, or simulator presence.

### 3.3 Boundary behavior

- Use inclusive intersection with a small numeric tolerance (in meters) to prevent flicker at polygon edges and height thresholds. The tolerance is a Euclidean distance to the finite polygon edge/AABB boundary and is applied exactly once. Polygon edge-distance checks must normalize cross products by edge length; do not compare a square-metre cross product directly with a metre tolerance or independently expand both axes near corners.
- If an object straddles the boundary, keep it visible while any relevant world-space bounds intersect the allowed volume.
- Invalid or unavailable geometry, non-finite coordinates, or invalid height values disable filtering (fail open).

## 4. Rendering-only implementation constraints

- Implement as a read-only visibility predicate at render/culling time, with no persistent mutation of SL object/avatar state.
- Do not use `LLDrawable::FORCE_INVISIBLE` as the primary mechanism: it is persistent mutable state and risks stale hidden objects after exit, object updates, or errors.
- Do not change SL object list membership, simulator messages, permissions, parcel ownership, collision groups, physics shapes, ray casts, picking, selection, or build/edit logic.
- Do not suppress native input bindings, camera updates, agent updates, autopilot, fly controls, pie menus, or UI.
- Apply the policy at per-Drawable world render submission before faces enter their material render pools. This covers opaque, deferred, alpha/transparent and other face-pool submissions that share this path, and must also be evaluated for each world/shadow/reflection camera. Offscreen avatar-impostor generation is exempt so its cached representation is not partially generated; the final avatar Drawable remains subject to the world visibility policy.
- Do not apply it to avatar previews, inventory thumbnails, appearance editors, profile renderers, or other contexts that are not the live world scene.
- When InRealm is Disabled, Connecting, Exiting or Failed, the predicate returns visible for all SL content.

## 5. Native SL behavior guarantee inside the parcel

The visibility feature must not intercept or replace any SL-native behavior. In-parcel objects and avatars retain normal:
- walking, running, flying, turning, sitting and native camera control;
- right-click pie menus, object selection, build/edit, move/rotate/scale and land tools;
- object touch/use and normal SL interaction;
- avatar animation, appearance, attachments and HUD;
- inventory, chat/IM, search, friends/groups, map/teleport, voice and media.

The Viewer continues to use the SL simulator as the authority for movement, collision, object state, permissions and interactions. InRealm contributes only additional scene presentation and a render visibility filter.

## 6. Exit and error recovery

- Exiting or failing InRealm immediately disables the filter.
- No per-object hidden-state bookkeeping should be required to restore the world.
- A malformed Scene configuration must not leave the Viewer with a partially hidden SL world.
- Re-entering with a different parcel or height range must replace the previous immutable filter configuration atomically.

## 7. Regression test matrix

| Case | Expected result |
|---|---|
| InRealm disabled | All SL objects and avatars render normally |
| Object fully inside parcel and height range | Visible and fully editable/interactable |
| Object fully outside parcel | Hidden from world rendering |
| Object below minimum height | Hidden from world rendering |
| Object above maximum height | Hidden from world rendering |
| Object intersects parcel edge | Visible |
| Object intersects vertical boundary | Visible |
| Other avatar inside allowed volume | Visible and normal SL interaction remains |
| Other avatar outside parcel | Hidden |
| Other avatar outside vertical range | Hidden |
| Local avatar outside configured bounds | Still visible |
| Local avatar attachment | Still visible |
| Object collision / physics | Unchanged |
| Hidden outside object selected by existing SL mechanics | No new selection/picking restriction introduced by this feature |
| Build/edit inside parcel | Native SL tools and pie menus work |
| Inventory/appearance preview | Unfiltered |
| Exit while objects are hidden | All SL objects and avatars return |
| Invalid polygon or height values | Fail open; all SL content returns |
| Scene reconnects with changed bounds | New filter applies atomically; no stale prior bounds |

## 8. Implementation status (2026-12-10)

The first Viewer-side render integration slice is now present:

- `indra/newview/inrealm/llinrealmvisibility.h/.cpp`: validated polygon/height policy plus atomic active-policy replacement/clear API.
- `indra/newview/inrealm/llinrealmvisibilityviewer.cpp`: converts SL drawable bounds, avatar positions and attachment ownership into policy inputs. It uses the owning avatar ancestor for direct/indirect attachments and unions root/descendant prim bounds so linksets are classified as a unit. If any live linkset member has malformed/non-finite bounds, the aggregate is treated as invalid and filtering fails open for that linkset.
- `indra/newview/inrealm/llinrealmvisibility.cpp`: applies polygon boundary tolerance as a Euclidean distance to finite segments and AABB edges, once only. Point-to-segment endpoint checks and point-to-AABB corner checks avoid diagonal tolerance inflation. Tests cover short/long parcel edges, 5 mm versus 15 mm object gaps under a 10 mm tolerance, and a diagonal parcel-corner gap.
- `indra/newview/inrealm/llinrealmvisibilitydescriptor.cpp`: parses and validates the `visibility` map in a Scene LLSD descriptor; malformed or missing values clear the policy and fail open.
- `doc/inrealm-viewer-scene-visibility-descriptor-v1.md`: defines the Viewer-side descriptor field names, units and coordinate frame.
- `indra/newview/pipeline.cpp`: checks the policy per Drawable in `LLPipeline::stateSort(LLDrawable*, LLCamera&)`, before its faces are enqueued for rendering. A spatial group containing both inside and outside objects is therefore classified per Drawable rather than hidden as a whole.
- `indra/newview/inrealm/llinrealmstate.cpp`: clears the active policy on connect start, failure, exit start, exit completion and failure reset.
- `indra/newview/gtests/llinrealmvisibility_test.cpp`: geometry, concave-polygon/notch intersection, parcel-enclosing object bounds, self-intersection rejection, default descriptor tolerance, explicit descriptor disable, policy lifecycle, descriptor activation/rejection, oversized-polygon rejection and exit/failure restoration tests.
- Viewer and test source registration is present in `indra/newview/CMakeLists.txt`.

The adapter uses region-local SL Agent coordinates. Object bounds are converted from the SL oriented `LLBBox` to an axis-aligned envelope. Attachments inherit their owning avatar's visibility, and the local avatar is exempt.

Remaining limitations:
- The descriptor parser and activation API are implemented, but the actual Scene owner/UI lifecycle does not yet call `applyVisibilityConfigFromSceneDescriptor` after entering ACTIVE. The filter therefore remains dormant until the Viewer receives and applies a valid descriptor.
- The currently published InRealm2 Viewer delivery contract (`docs/contracts/scene-asset-panorama-delivery-v1.md`) defines parcel identity and panorama delivery, but not the parcel footprint polygon or vertical visibility envelope. The Viewer must not guess or hard-code these values; the policy stays fail-open until the Viewer receives them through an agreed Scene descriptor.
- The state-sort hook applies to the Viewer camera IDs `CAMERA_WORLD` through `NUM_CAMERAS` (the main world, sun/spot shadow maps, and water-reflection cameras). UI and inventory/appearance preview cameras are outside that enum. Cube snapshots and avatar-impostor generation are explicitly exempt. This is source-level coverage only; shadow/water/reflection, avatar impostor and preview behavior still require runtime verification and are not yet accepted as fully validated.
- Picking, selection, collision, physics, simulator messages and permissions are deliberately unchanged.
- Full Viewer build and in-world regression tests are still required.


### 8.1 Render-submission and attachment audit (2026-12-10)

A source-level pass audit was completed against the clean branch:

- `LLPipeline::stateSort(LLCamera&, LLCullResult&)` resets draw orders for the active render pass, marks visible spatial-group drawables, and then processes the visible-Drawable list. The InRealm predicate is evaluated in `stateSort(LLDrawable*, LLCamera&)` before that Drawable's faces are enqueued into their material pools. This is a per-pass/per-Drawable decision, not a one-time spatial-group visibility flag.
- Because the filter runs before face-pool enqueue, opaque, deferred, alpha-mask, fullbright-alpha and transparent faces that use the normal Drawable submission path share the same visibility decision. The shadow and water-reflection passes call the same state-sort entry point with their respective world-render camera IDs.
- The object-picking and selection paths are not routed through this render-only predicate. This is intentional: hidden world geometry is not submitted for display, but the feature does not add a picking, selection, collision or permission restriction.
- `LLViewerObject::getAvatarAncestor()` walks the parent chain and returns the actual avatar parent, including indirect and animated-object attachment hierarchies. It does not return the avatar itself. Therefore the adapter's order is correct: attachments inherit their owner first; avatar Drawables themselves are then classified by the avatar branch.
- Local-avatar attachments, including local HUD attachments represented as avatar descendants, inherit the local avatar's unconditional visible result. Attachments owned by an out-of-volume remote avatar follow that remote avatar's visibility.
- Avatar-impostor generation remains exempt from the filter, while the final world Avatar Drawable is still classified. This avoids baking a partially clipped impostor while preventing an out-of-volume avatar from being submitted to the final world pass.

This is source inspection, not runtime acceptance. Render-pool parity, shadow/reflection behavior, HUD behavior and selection/build regressions still require a full Viewer build and in-world tests.

## 9. Implementation order

1. Complete the Scene descriptor parser and fail-open tests.
2. Connect the Scene owner to apply the descriptor only after successful InRealm activation.
3. Audit attachments, impostors, shadows, reflections and deferred/alpha passes.
4. Verify all preview contexts and every non-Active state remain unfiltered.
5. Run full Windows build and in-world regression tests before enabling the feature by default.


### 8.2 Native selection and manipulation audit (2026-12-10)

The following native code paths were inspected on the InRealm2 branch:

- `LLToolPie` uses `pickImmediate()` for left/right click, hover and context-menu selection.
- `LLPipeline::lineSegmentIntersectInWorld()` traverses the normal SL volume, bridge, avatar, control-avatar, terrain, tree and grass partitions without consulting InRealm visibility.
- `LLToolFace` uses `pickAsync()` and delegates face selection to `LLSelectMgr`.
- `LLSelectMgr` retains its native selectability/permission checks, selection-node bookkeeping, and reliable `ObjectSelect` simulator message.
- `LLToolGrabBase` uses `pickAsync()`, the native object-grab message and existing drag/capture lifecycle.

No InRealm predicate was found in the inspected selection manager, pie tool, face tool, grab tool or world ray-intersection function. The presentation-only filter therefore does not prevent in-parcel objects from entering native SL selection/edit flows. Conversely, out-of-Scene objects may remain pickable even when not rendered; changing that would require a separate interaction-policy decision and is intentionally not part of this implementation.

Source-level audit only. Full build and in-world tests for select, face edit, move/rotate/scale, drag, right-click pie menus, land tools and attachments remain outstanding.


### 8.3 Selection overlay parity (2026-12-10)

Selected-object silhouettes and mesh wireframes are emitted by `LLSelectMgr::renderSilhouettes()`, not by the ordinary Drawable material-pool path. The selected and highlighted object loops now call the active InRealm Drawable predicate in the world-selection pass, preventing a previously selected or hovered out-of-Scene object from leaving a visible outline after its world geometry is filtered. HUD selection rendering is unchanged. The selection nodes and native pick/edit paths remain intact; visually hidden objects may still be picked according to native SL behavior.

Separate selected-light radius and manipulator-handle overlays in `LLViewerWindow::renderSelections()` remain outside this correction. They are intentionally left unchanged pending a dedicated mixed-selection review. This patch is source-level only and requires a full build plus in-world verification.


### 8.4 Light-radius and manipulator overlays (2026-12-10)

Selected-light radius spheres are now filtered per Drawable by the active InRealm presentation policy in `LLViewerWindow::renderSelections()`. This affects only the visualization and leaves native selection and light editing untouched.

Translate/rotate/scale handles are aggregate-selection controls. They remain governed by the native selection and permission checks, rather than filtering individual members or mutating the selection. Consequently, a handle may remain visible for a mixed selection that includes an out-of-Scene object; this is deliberate to avoid breaking native multi-object edit semantics. No selection member is removed or made uneditable by this presentation feature.


HUD exception: InRealm visibility filtering for selected-light radius spheres applies only to world-space selection overlays. The HUD render pass bypasses this predicate, preserving native HUD attachment overlays and editing behavior.
