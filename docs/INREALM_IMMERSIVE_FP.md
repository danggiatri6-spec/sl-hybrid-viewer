# InRealm Immersive First Person (`InRealmImmersiveFP`)

Client-side only; no server changes. Master switch **off** restores native Mouselook with no residual walk phase, strafe roll or FOV offset.

## Architecture

| File | Purpose |
|---|---|
| `hybridworld/inrealm_mode/inrealm_immersive_fp.h/.cpp` | Pure C++ core: math, walk/footstep phase, dynamic FOV, head attachment ID policy (no LL dependencies, unit-testable). |
| `indra/newview/llinrealmimmersivefp.h/.cpp` | Viewer bridge: reads `gSavedSettings`, samples camera/agent velocity, applies origin offset + strafe roll + silent dynamic FOV + local footstep, tracks base FOV to avoid per-frame `AgentFOV` broadcasts. |
| `indra/newview/llfloaterinrealmimmersivefp.h/.cpp` + `skins/default/xui/en/floater_inrealm_immersive_fp.xml` | Collapsible right-side panel: master switch, motion-strength slider (0–100%), head-forward slider (0–10 cm), dynamic FOV / local footsteps / mesh-head collapse toggles, reset defaults. |

## Viewer integration points

1. **True body without head clipping**
   - `LLAgent::needsRenderAvatar()` allows the self avatar when immersive Mouselook is active even if `FirstPersonAvatarVisible` is off.
   - `LLAgent::needsRenderHead()` hides system head/eyes/hair only in the main Mouselook pass; shadow, reflection, impostor and mirror/probe passes keep the full head.
   - `LLVOAvatarSelf::updateAttachmentVisibility()` keeps torso/arms/hands/body attachments visible and culls only head/neck attachment points (`isHeadAttachmentPoint`: Skull=2, Mouth=11, Chin=12, ears=13/14, eyeballs=15/16, Nose=17, Neck=39, Jaw=47, alt ears/eyes=48–51, Tongue=52) in the main pass.
   - `LLVOAvatar::renderSkinned()` temporarily scales the `mHead` joint to `0.001` (and restores it) for combined mesh bodies (Ruth/Roth, AK) in the main pass only.
   - Camera origin gets a forward nudge (default 5 cm, slider 0–10 cm) before rendering.
2. **Procedural camera** — `LLAgentCamera::updateCamera()` replaces the base `setView()` call with `applyCameraFov()` and calls `applyCameraMotion()` at the very end: idle breathing, walk/run bob, smoothed strafe roll, dynamic FOV kick (~65° → 70°).
3. **Local footsteps** — `LLVOAvatar::updateFootstepSounds()` still resolves ground material, but its default trigger is suppressed while immersive FP is active; `LLInRealmImmersiveFP` fires `triggerInRealmFootstep(left/right)` on walk-phase troughs using the same material sound table, parcel audibility and mute checks.
4. **Master switch restore** — `llviewercontrol.cpp` listens to `InRealmImmersiveFP` and calls `onSettingsChanged()` which resets core state, silently restores base FOV and refreshes attachment visibility immediately.

## Settings (`settings.xml`)

| Setting | Type | Default | Meaning |
|---|---|---|---|
| `InRealmImmersiveFP` | Boolean | 0 | Master switch (off = zero residual state) |
| `InRealmImmersiveMotionStrength` | Integer | 50 | Motion strength 0–100%; 0 keeps true body + dynamic FOV |
| `InRealmImmersiveHeadOffsetCm` | Integer | 5 | Camera forward nudge 0–10 cm |
| `InRealmImmersiveDynamicFov` | Boolean | 1 | Dynamic FOV kick |
| `InRealmImmersiveFootsteps` | Boolean | 1 | Local client-side footsteps |
| `InRealmImmersiveCollapseMeshHead` | Boolean | 1 | Head-joint collapse for combined mesh bodies |

Entry point: native **World → 沉浸第一人称…** (`InRealm.OpenImmersiveFP`), or the floater `inrealm_immersive_fp` registered in `llviewerfloaterreg.cpp`.

## Verification

```bash
./tests/inrealm_immersive_fp/run.sh
```

Runs pure C++ tests (motion amplitudes, FOV bounds, strafe roll clamp, footstep alternation, disabled/reset neutral state, head attach ID policy) plus source-wiring guards for all viewer integration points. Verified in this environment: pure tests and source guards pass; related existing InRealm pure test suites pass. A full viewer binary compile/run is not performed in this environment.