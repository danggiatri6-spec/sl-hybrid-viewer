# Firestorm 7.2.5 InRealm Integration Risk Register

Date: 2026-12-24
Target: `FirestormViewer/phoenix-firestorm:Firestorm_7.2.5`
Audited upstream baseline: `4ac201fdc56127de27de34567286885f4e75d194`
Migration source: `danggiatri6-spec/sl-hybrid-viewer:migration/firestorm-7.2.5`

## Status

This is a pre-build risk register based on recovered InRealm sources and declaration spot-checks. It is not a compile/test report. No Firestorm-side source changes have been applied yet because a writable Firestorm fork/checkout has not been supplied.

## Risks and required treatment

| Area | Risk | Required check / treatment | Gate |
|---|---|---|---|
| CMake source registration | Legacy viewer source lists or relative paths copied incorrectly | Add the seven InRealm CPPs to Firestorm's existing `viewer_SOURCE_FILES`; do not replace the list | Stage A |
| Include paths | Recovered headers may rely on legacy project include roots | Build against the actual Firestorm target; fix include paths in source/CMake rather than adding broad global include directories | Stage A |
| API drift | InRealm module methods may use old viewer types/signatures | Compile each module against the exact 7.2.5 headers; record each actual diagnostic and make minimal adapter changes | Stage A |
| TinyGLTF ODR | Duplicate implementation can cause multiple-definition failures | Keep Firestorm's existing TinyGLTF implementation; no `TINYGLTF_IMPLEMENTATION` in InRealm scene builder | Stage A |
| Coroutine lifetime | Async HTTP callbacks can outlive controller/bridge | Add cancellation or generation/lifetime guards; prove shutdown and mode-toggle paths cannot write into destroyed objects | Stage B |
| Main-thread access | Agent, parcel and viewer state may be touched from worker/coroutine context | Marshal viewer-state reads/writes to required main coroutine/thread; inspect every callback boundary | Stage B |
| Parcel callback lifecycle | Callback may fire after controller shutdown or during region transition | Store connection, disconnect deterministically, and guard callback against uninitialized/transitioning state | Stage B |
| GL state leakage | Custom renderer may leave blend/depth/cull/texture/VAO state altered | Save/restore all touched state; validate render pass, context and thread; test native scene immediately afterward | Stage B |
| Native audio conflict | InRealm streams may override parcel music or native fade behavior | Implement an audio coordinator; never let raw stream start/stop bypass native parcel audio lifecycle | Stage B |
| Visibility/privacy | Filter may hide distant avatars/objects incorrectly or fail open during transitions | Default OFF; test parcel boundary, teleport, reconnect, height/range, and restoration of native visibility | Stage C |
| Environment layering | Custom terrain/water may conflict with SL sky/water/environment | Preserve native sky/sun/clouds; isolate InRealm terrain/water and test toggling without persistent state corruption | Stage C |
| Asset loading | GLB network/file failures, malformed assets, or stale async responses | Validate URL/format, cancellation, error reporting, resource cleanup, and repeated load/unload | Stage C |
| Regression | Hooking too many systems at once obscures failures | Land source-only compile first; then feature gate; enable parcel filter, scene renderer and audio independently | Stage C |

## Integration sequence

1. Fork the official Firestorm repository and create a branch from the exact `Firestorm_7.2.5` upstream branch, not from the default branch.
2. Copy the recovered `hybridworld/inrealm_mode/` module into the Firestorm checkout.
3. Register seven CPP files in the existing Firestorm CMake viewer source list; keep runtime hooks untouched.
4. Build the viewer target and fix actual compiler/linker errors without placeholder implementations.
5. Resolve coroutine, main-thread, callback and GL/audio lifecycle risks.
6. Add a default-OFF InRealm feature gate and wire one runtime feature at a time.
7. Run native Firestorm regression tests before considering the feature usable.

## Completion criteria

- [ ] Exact 7.2.5 branch ancestry verified.
- [ ] Seven module CPPs registered in Firestorm CMake.
- [ ] Source-only viewer build completes.
- [ ] No duplicate TinyGLTF implementation.
- [ ] Coroutine/controller shutdown safety reviewed and tested.
- [ ] Native parcel audio coordination implemented.
- [ ] GL state restoration verified.
- [ ] Feature gate defaults OFF.
- [ ] Login, teleport, parcel crossing, reconnect, toggle, inventory, native audio and native-world regressions pass.
- [ ] GLB load/unload and privacy visibility behavior pass in runtime tests.

## Current blocker

A writable Firestorm fork is needed before applying the actual Firestorm CMake patch or reporting a Firestorm build. The connected upstream repository is read-only. The InRealm migration branch remains a source recovery and preparation branch, not a Firestorm checkout.
