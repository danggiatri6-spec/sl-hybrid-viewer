# SOURCE_INVESTIGATION — SL Hybrid World Viewer (PC Baseline)

> **Status**: M0 Complete (Local Source Verified)  
> **Inspection Date**: 2026-12-07  
> **Upstream Repository**: https://github.com/secondlife/viewer (`upstream`)  
> **Fixed Commit SHA**: `dafb28b207a4c0f96235a3789f289d5c843025a2` (`2026-12-04 13:50:36 -0800`, `Add per-axis response curve option to Game Control preferences (#6792)`)  
> **Development Branch**: `hybridworld-dev`  
> **License**: GNU Lesser General Public License v2.1 (`LICENSE`)

---

## 1. Environment & Repository Baseline

- **Local Workspace**: `J:\sl-hybrid-viewer` (cloned shallow `--depth 1` from `secondlife/viewer`, `origin` renamed to `upstream`).
- **OS**: Microsoft Windows 10 Pro (10.0.19041).
- **Available Tools**:
  - `git` 2.55.0
  - `python` 3.12.8 (`py -3.12`)
  - `autobuild` 3.10.2 (installed via `py -3.12 -m pip install --user autobuild`)
  - `cmake` 4.5.1 (`K:\UVW\tools\cmake\bin\cmake.exe`)
  - `ninja` (`K:\UVW\tools\ninja\ninja.exe`)
  - `clang++` 23.1.6 `x86_64-w64-windows-gnu` (`K:\UVW\tools\llvm-mingw\bin\clang++.exe`)
  - Visual Studio Professional 2022 (`17.12.3`) at `F:\Program Files\Microsoft Visual Studio\2022\Professional` — **Note**: `Microsoft.VisualStudio.Component.VC.Tools.x86.x64` (MSVC v143) is **not** installed.
- **Third-Party Viewer Policy / License**: Upstream is LGPL-2.1; any modified Viewer binary distribution must comply with LGPL-2.1 source disclosure and Linden Lab Third Party Viewer Policy.

---

## 2. Verified Source Map (Commit `dafb28b207a4c0f96235a3789f289d5c843025a2`)

### 2.1 Main Display & Render Pipeline (`llviewerdisplay.cpp`, `pipeline.h`, `pipeline.cpp`)

| Symbol / Location | Line | Verified Role |
|---|---|---|
| `display(bool rebuild, F32 zoom_factor, int subfield, bool for_snapshot)` | `indra/newview/llviewerdisplay.cpp:413` | Main frame render entry |
| Depth pre-pass `gPipeline.renderObjects(types[i], ...)` | `indra/newview/llviewerdisplay.cpp:1007` | Pre-pass for `PASS_SIMPLE`, `PASS_FULLBRIGHT`, `PASS_SHINY` |
| `gPipeline.renderGeomDeferred(*LLViewerCamera::getInstance(), true)` | `indra/newview/llviewerdisplay.cpp:1015, 1250` | Main deferred geometry pass |
| `gPipeline.renderDeferredLighting()` | `indra/newview/llviewerdisplay.cpp:1037, 1254` | Deferred lighting & IBL/shadows |
| `render_hud_attachments()` | `indra/newview/llviewerdisplay.cpp:1265` (called at `1502`) | Separate HUD camera + ortho render pass; toggles off world types, enables `RENDER_TYPE_HUD` & `RENDER_TYPE_HUD_PARTICLES` |
| `LLPipeline::eRenderType` | `indra/newview/pipeline.h:493-582` | Defines `RENDER_TYPE_SKY`, `RENDER_TYPE_WL_SKY`, `RENDER_TYPE_TERRAIN`, `RENDER_TYPE_WATER`, `RENDER_TYPE_VOIDWATER`, `RENDER_TYPE_AVATAR`, `RENDER_TYPE_CONTROL_AV`, `RENDER_TYPE_GLTF_PBR`, `RENDER_TYPE_HUD`, `RENDER_TYPE_PASS_*` |
| `LLPipeline::updateCull(LLCamera&, LLCullResult&)` | `indra/newview/pipeline.cpp:2494` | Culls region `LLSpatialPartition`s (`2538-2548`), `LLVOCachePartition` (`2551`), `gSky.mVOSkyp` (`2558`), `gSky.mVOWLSkyp` (`2568`) |
| `LLPipeline::stateSort(LLCamera&, LLCullResult&)` | `indra/newview/pipeline.cpp:3136` | Rebuilds dirty meshes, checks occlusion, calls `stateSort(LLSpatialGroup*)` / `stateSort(LLDrawable*)`, then `postSort(camera)` (`3256`) |
| `LLPipeline::stateSort(LLDrawable*, LLCamera&)` | `indra/newview/pipeline.cpp:3286` | Checks `drawablep->isAvatar()` (`3313`), `mDistance > LLVOAvatar::sRenderDistance` (`3316`), `avatarp->isVisible()` (`3322`), updates distance/LOD (`3345-3350`) |
| `LLPipeline::postSort(LLCamera&)` | `indra/newview/pipeline.cpp:3586` | Rebuilds geometry (`3606`), iterates `group->mDrawMap` and pushes `LLDrawInfo*` via `sCull->pushDrawInfo(j->first, info)` (`3640-3658`), pushes alpha & rigged alpha groups (`3660-3695`) |
| `LLPipeline::renderGeomDeferred(LLCamera&, bool)` | `indra/newview/pipeline.cpp:4007` | Updates reflection/hero probe uniforms (`4060-4062`), executes `poolp->renderDeferred(i)` (`4106`) |
| `LLPipeline::renderGeomShadow(LLCamera&)` | `indra/newview/pipeline.cpp:4288` | Renders shadow passes for all pools with `getNumShadowPasses() > 0` |
| `LLPipeline::renderObjects(...)` / `renderGLTFObjects(...)` | `indra/newview/pipeline.cpp:6838, 6857` | Pushes `LLRenderPass` batches & `GLTFSceneManager` |

### 2.2 Object-Level Ownership & Attachment Tree (`llviewerobject.h/cpp`, `llvovolume.cpp`, `lldrawpool.cpp`)

| Symbol / Location | Line | Verified Role |
|---|---|---|
| `LLViewerObject::isAttachment()` | `indra/newview/llviewerobject.h:189` | Base virtual returns `false` |
| `LLVOVolume::isAttachment()` | `indra/newview/llvovolume.cpp:4033` | Returns `mAttachmentState != 0` |
| `LLVOVolume::isHUDAttachment()` | `indra/newview/llvovolume.cpp:4038` | Checks `ATTACHMENT_ID_FROM_STATE(mAttachmentState) >= 31 && <= 38` |
| `LLViewerObject::getAvatar()` | `indra/newview/llviewerobject.cpp:7662` | Returns `getControlAvatar()` if Animesh, else if `isAttachment()` walks `getParent()` until `asAvatar()` |
| `LLViewerObject::getAvatarAncestor()` | `indra/newview/llviewerobject.cpp:6402` | Walks `getParent()` until `asAvatar()` (returns wearing avatar even for Animesh attachments) |
| `LLRenderPass::pushBatches` / `pushRiggedBatches` / `pushGLTFBatches` | `indra/newview/lldrawpool.cpp:431, 473, 787` | Iterates `gPipeline.beginRenderMap(type)`..`endRenderMap(type)` |
| `LLDrawPoolGLTFPBR::renderDeferred` | `indra/newview/lldrawpoolpbropaque.cpp:53` | Renders `GLTFSceneManager::renderOpaque()`, `pushGLTFBatches`, `render(true, true)`, `pushRiggedGLTFBatches` |
| `LLDrawPoolAvatar::renderDeferred` | `indra/newview/lldrawpoolavatar.cpp:216` | Renders avatar skin & rigged passes |

**Key M1 Finding**: Filtering inside `LLPipeline::postSort` (around `pipeline.cpp:3640-3695` when pushing `LLDrawInfo*` and alpha groups) preserves `group->rebuildGeom()`, spatial octree updates, and `LLVOAvatar` / attachment rendering across Simple, Alpha, Fullbright, Bump, and GLTF PBR pools without disabling any `LLDrawPool` globally. An attachment check must inspect `vobj->isAttachment() || vobj->getAvatar() != nullptr || vobj->getAvatarAncestor() != nullptr` (and `vobj->isAvatar()`), and `LLPipeline::toggleRenderType` can cleanly hide `RENDER_TYPE_TERRAIN`, `RENDER_TYPE_WATER`, `RENDER_TYPE_VOIDWATER`, `RENDER_TYPE_SKY`, `RENDER_TYPE_WL_SKY`, `RENDER_TYPE_CLOUDS`, `RENDER_TYPE_GRASS`, `RENDER_TYPE_TREE` while keeping `mReflectionMapManager` / `mHeroProbeManager` and `renderDeferredLighting()` active!

### 2.3 glTF 2.0 Scene Capabilities (`gltfscenemanager.h/cpp`, `indra/newview/gltf/`)

| Symbol / Location | Line | Verified Role |
|---|---|---|
| `GLTFSceneManager::load(const std::string& filename)` | `indra/newview/gltfscenemanager.cpp:318` | Loads `LL::GLTF::Asset` via `asset->load(filename, true)` and attaches it to the selected `LLViewerObject` (`mObjects`) |
| `GLTFSceneManager::render(bool opaque, bool rigged, bool unlit)` | `indra/newview/gltfscenemanager.cpp:578` | Dispatches `render(U8 variant)` |
| `GLTFSceneManager::render(Asset& asset, U8 variant)` | `indra/newview/gltfscenemanager.cpp:638` | Directly renders any `LL::GLTF::Asset` using current `gGLModelView` & bound PBR shader! |
| `indra/newview/gltf/README.md` | `indra/newview/gltf/README.md` | Prototype glTF loader; supports meshes, nodes, transforms, PBR materials, textures; lacks blend shapes and multiple texcoords |

**Key M1 Finding**: The viewer already includes `LL::GLTF::Asset` and `GLTFSceneManager::render(Asset&, U8 variant)`! M1 does **not** need a third-party glTF parser; `HybridWorldScene` can own a `std::shared_ptr<LL::GLTF::Asset>` directly, apply the Y-up → Z-up root transform (`+90°` around X) once at scene root, and render it inside `LLDrawPoolGLTFPBR::renderDeferred` / `LLDrawPoolAlpha` using the viewer's native `gGLModelView`, depth buffer, and PBR lighting!

### 2.4 Avatar, Dual-Coordinate & Input Paths (`llvoavatar.cpp`, `llviewerobject.cpp`, `llagentcamera.cpp`, `llviewerinput.cpp`, `llviewermessage.cpp`)

| Symbol / Location | Line | Verified Role |
|---|---|---|
| `LLVOAvatar::processUpdateMessage` | `indra/newview/llvoavatar.cpp:2746` | Receives simulator object/avatar updates |
| `LLVOAvatar::idleUpdate` | `indra/newview/llvoavatar.cpp:2852` | Updates `mLastRootPos = mRoot->getWorldPosition()` (`3018`), calls `updateCharacter(agent)` (`3019`), `idleCalcNameTagPosition` (`3025`), `idleUpdateNameTag` (`3038`) |
| `LLVOAvatar::updateSpatialExtents` | `indra/newview/llvoavatar.cpp:1367` | Computes spatial AABB from `mPelvisp->getWorldPosition()` & `mLastAnimExtents` |
| `LLVOAvatar::updateCharacter` (root pos) | `indra/newview/llvoavatar.cpp:4866-4880` | Sets `mRoot->setWorldPosition(newPosition)` from `gAgent.getPosAgentFromGlobal(root_pos)` |
| `LLVOAvatar::renderSkinned` / `renderRigid` | `indra/newview/llvoavatar.cpp:5348, 5585` | Submits skinned & rigid avatar geometry |
| `LLViewerObject::setPositionAgent` | `indra/newview/llviewerobject.cpp:5032` | Authoritative agent->region position setter (must **not** be called by Otherlife locomotion) |
| `LLAgentCamera::calcCameraPositionTargetGlobal` | `indra/newview/llagentcamera.cpp:1845` | Computes camera target in global/agent space |
| `LLViewerInput::handleKey` / `handleMouse` | `indra/newview/llviewerinput.cpp:1274, 2029` | Central keyboard & mouse dispatch; `mKeyHandledByUI` tracks UI focus |
| `AgentUpdate` sender | `indra/newview/llviewermessage.cpp:3380` | Sends control flags & look-at to simulator |

**Key M2 Finding**:
- `LLVOAvatar::updateCharacter` overwrites `mRoot->setWorldPosition(newPosition)` every frame from `gAgent.getPosAgentFromGlobal(root_pos)` (`llvoavatar.cpp:4866-4880`).
- Therefore, `HybridWorldPresentationAdapter` must apply `world_transform - sl_transform` **after** `updateCharacter` / in `updateSpatialExtents` and `LLDrawPoolAvatar` / `LLVOVolume::getRenderMatrix` / `LLAgentCamera::calcCameraPositionTargetGlobal`, AND bypass `sRenderDistance` / frustum culling on `sl_transform` when `use_world_transform` is active.

---

## 3. Go / No-Go Decision for M0.5 -> M1

1. **Build Feasibility**: `autobuild configure -c ReleaseOS` failed on this machine because Visual Studio 2022 (`17.12.3`) lacks the C++ MSVC v143 workload (`AUTOBUILD_VSVER=170 unsupported`). **M0.5 full-viewer linking is BLOCKED** until MSVC v143 + Windows SDK are installed.
2. **Mitigation**: Per Section 3.2 of the mission rules, we record the M0.5 blocker in `docs/BUILD_BASELINE.md` and `logs/m0_5_build.log`, and immediately proceed with implementing M1–M4 C++ modules, upstream hooks, standalone C++ unit tests (built & executed with `cmake` + `ninja` + `clang++` 23.1.6), and the M4 localhost WebSocket sync server + dual-client integration test.
