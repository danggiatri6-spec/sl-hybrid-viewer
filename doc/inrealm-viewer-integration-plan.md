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
- UI entry point: a small menu/floater to enter, inspect status, and exit InRealm

The backend adapter must consume documented InRealm2 APIs; it must not own backend business logic.

## 4. Coordinate and rendering rules

- SL Agent/avatar coordinates remain exclusively in the SL simulator region.
- InRealm scene coordinates describe scene geometry only; they do not move or re-home the SL avatar.
- Scene terrain and water are rendered as an additional presentation layer, isolated from SL land collision and simulator authority.
- Preserve the native SL sky, sun, clouds, environment lighting, and existing rendering behavior unless a later approved design explicitly adds a compatible extension.
- A scene may combine land and ocean. Each terrain layer carries its own horizontal reference plane and vertical bounds. Water is rendered as inland river/lake water when enclosed by land and as ocean water around land boundaries. If edited terrain rises above the configured water surface, water is not rendered over that terrain.

## 5. Failure and lifecycle behavior

- InRealm is opt-in and disabled by default.
- Connection, parsing, asset, or rendering failures transition to Failed without blocking SL login or native Viewer operation.
- Exiting or failing InRealm releases only InRealm-owned resources and restores the normal SL presentation path.
- No InRealm dependency may become mandatory for startup, login, movement, or simulator connectivity.

## 6. Implementation sequence

1. Build and validate the unmodified clean baseline on Windows.
2. Record the native SL regression checklist and baseline results.
3. Add isolated module scaffolding and state lifecycle, with no native input/avatar hooks.
4. Add the UI entry point and backend adapter behind the disabled-by-default feature gate.
5. Add scene metadata and terrain/water rendering in small, independently testable changes.
6. Run the native SL regression checklist after every integration step.

## 7. Acceptance checklist

- Clean Windows ReleaseOS build completes.
- SL login and simulator connectivity work.
- Walk/run/fly and camera controls work.
- Search opens, accepts input, submits queries, and displays results.
- Inventory, chat/IM, build/edit, pie menus, map and teleport work.
- Voice/media are tested separately where the local environment supports them.
- With InRealm disabled, disconnected, or failed, the Viewer behaves as a normal SL Viewer.
- Entering/exiting InRealm never changes the SL avatar's simulator coordinates or native movement authority.
