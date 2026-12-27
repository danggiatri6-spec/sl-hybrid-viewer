#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Source guards for the InRealm Local ".inrealm" scene pack integration.

These checks complement the compiled unit tests in test_local_scene_pack.cpp:
they verify the offline pack path is actually wired into the host bridge,
chat commands, World menu and build, and that local loading does not depend
on any cloud configuration or download API.
"""
from __future__ import annotations

import pathlib
import re
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
FAILURES: list[str] = []


def read(rel: str) -> str:
    path = REPO / rel
    if not path.is_file():
        FAILURES.append(f"missing file: {rel}")
        return ""
    return path.read_text(encoding="utf-8")


def check(cond: bool, msg: str) -> None:
    if not cond:
        FAILURES.append(msg)


def func_body(src: str, signature: str) -> str:
    idx = src.find(signature)
    if idx < 0:
        FAILURES.append(f"signature not found: {signature[:70]}")
        return ""
    brace = src.find("{", idx)
    depth = 0
    i = brace
    while i < len(src):
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return src[brace : i + 1]
        i += 1
    FAILURES.append(f"unterminated body for: {signature[:70]}")
    return ""


def main() -> int:
    header = read("hybridworld/inrealm_mode/inrealm_sl_host_bridge.h")
    bridge = read("hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp")
    module_h = read("hybridworld/inrealm_mode/inrealm_local_scene_pack.h")
    module_cpp = read("hybridworld/inrealm_mode/inrealm_local_scene_pack.cpp")
    menu_xml = read("indra/newview/skins/default/xui/en/menu_viewer.xml")
    menu_cpp = read("indra/newview/llviewermenu.cpp")
    cmake = read("indra/newview/CMakeLists.txt")

    # ---- Module surface ---------------------------------------------------
    for sym in (
        "parseManifestJson",
        "isSafeAssetPath",
        "validateAssetBytes",
        "validatePackFile",
        "installPack",
        "listInstalledScenes",
        "findInstalledScene",
        "removeInstalledScene",
        "readInstalledManifest",
        "parseWaterJson",
    ):
        check(sym in module_h, f"module header missing {sym}")
    for sym in ("kPackFormat", "kMaxArchiveBytes", "kMaxManifestBytes", "kMaxFileBytes", "kMaxTotalBytes", "kMaxFiles"):
        check(sym in module_h, f"module header missing limit {sym}")
    check("inrealm-scene-pack" in module_h, "module header must define the inrealm-scene-pack format id")
    check("manifest.json" in module_h, "module header must define manifest.json")
    check("WaterSystemSpec" in module_h, "module header must expose parsed water runtime data")
    check("boundaryPoints" in module_cpp and "streams" in module_cpp, "water parser must support lake polygons and river splines")
    check("upsertWaterSystem" in read("hybridworld/inrealm_mode/inrealm_water_renderer.h"),
          "water renderer must accept parsed scene water systems")
    water_h = read("hybridworld/inrealm_mode/inrealm_water_renderer.h")
    water_cpp = read("hybridworld/inrealm_mode/inrealm_water_renderer.cpp")
    terrain_h = read("hybridworld/inrealm_mode/inrealm_terrain_renderer.h")
    terrain_cpp = read("hybridworld/inrealm_mode/inrealm_terrain_renderer.cpp")
    check("sampleHeightAt" in terrain_h and "InRealmTerrainRenderer::sampleHeightAt" in terrain_cpp,
          "terrain renderer must expose bilinear world-space height sampling")
    check("renderLocalRiverSurfaces" in water_cpp and "sampleHeightAt" in water_cpp,
          "river ribbons must follow sampled scene terrain rather than ocean level")
    check("kMaxSampleSpacing" in water_cpp and "kMaxRiverSamples" in water_cpp and "centerline" in water_cpp,
          "river mesh must subdivide long spans and cap generated terrain samples")
    check("const InRealmTerrainRenderer* terrain" in water_h,
          "water renderer must accept the terrain sampler")
    check("renderWaterLayers(elapsed_seconds, cam, &controller_.terrainRenderer())" in bridge,
          "viewer post-alpha water pass must supply the scene terrain sampler")
    check("upsertWaterSystem(scene_id, anchor_pos, water_system)" in bridge,
          "scene asset loader must connect parsed water systems to renderer")
    for guard in ("ZIP64", "isSafeAssetPath", "CRC", "inflateInit2"):
        check(guard in module_cpp, f"module implementation missing guard token {guard}")

    # ---- Bridge header ----------------------------------------------------
    check('#include "inrealm_local_scene_pack.h"' in header, "bridge header must include inrealm_local_scene_pack.h")
    for sym in (
        "openLocalScenePackFile",
        "openInstalledLocalScene",
        "closeLocalScenePack",
        "isLocalScenePackActive",
        "localSceneLibraryRoot",
        "describeLocalSceneLibrary",
        "importLocalScenePackFile",
        "removeInstalledLocalScene",
        "loadLocalSceneEntry",
        "clearLocalScenePackState",
        "local_pack_active_",
    ):
        check(sym in header, f"bridge header missing local pack member {sym}")
    check("const std::string& local_asset_root" in header, "loadDownloadedLayerAssets must accept local_asset_root")

    # ---- Bridge implementation: asset loading -----------------------------
    check(
        bridge.count("InRealmAssetLoader::downloadAndVerifyGrant(") == 1,
        "all asset bytes must flow through the single load_verified_asset lambda (one downloadAndVerifyGrant call)",
    )
    body = func_body(bridge, "bool InRealmSlHostBridge::loadDownloadedLayerAssets(")
    for tok in ("const bool local_mode = !local_asset_root.empty();", "readLocalPackAssetFile(local_asset_root", "asset_available(", "load_verified_asset("):
        check(tok in body, f"loadDownloadedLayerAssets missing local path token: {tok}")
    check("grants_by_path.find(hm_path)" not in body, "heightmap must not bypass asset_available/load_verified_asset")
    check("grants_by_path.find(water_path)" not in body, "water must not bypass asset_available/load_verified_asset")
    check("grants_by_path.find(m_asset)" not in body, "models must not bypass asset_available/load_verified_asset")

    # ---- Bridge implementation: offline library + local loader -----------
    root_body = func_body(bridge, "std::string InRealmSlHostBridge::localSceneLibraryRoot() const")
    check("LL_PATH_USER_SETTINGS" in root_body and "inrealm_local_scenes" in root_body,
          "local scene library must live under LL_PATH_USER_SETTINGS/inrealm_local_scenes")

    loader_body = func_body(bridge, "bool InRealmSlHostBridge::loadLocalSceneEntry(")
    for tok in (
        "local_pack::readInstalledManifest(entry, manifest_json, out_error)",
        "entry.directory",
        "parseLayerVisibilityExtensions(manifest_obj, fl, explicit_z_valid",
        "deriveLayerVerticalBounds(fl.anchor_z_region",
        "rebuildVisibilitySnapshotLocked(floorState())",
        'controller_.onParcelChanged(parcel_uuid, parcel_local_id, true, "Local: " + entry.title)',
        "applySharedEnvSettingsObject",
        "++parcel_request_generation_;",
    ):
        check(tok in loader_body, f"loadLocalSceneEntry missing: {tok}")
    # Local loading must never depend on cloud configuration, tokens or HTTP.
    for forbidden in ("cloud_api_base_", "gateway_token_", "InRealmCloudApiBase", "InRealmGatewayToken", "LLCore::Http", "LLCoros"):
        check(forbidden not in loader_body, f"loadLocalSceneEntry must stay offline; found {forbidden}")

    open_file_body = func_body(bridge, "bool InRealmSlHostBridge::openLocalScenePackFile(")
    for tok in ("local_pack::installPack(pack_path, library_root, entry, &replaced, err)", "loadLocalSceneEntry(entry, err)"):
        check(tok in open_file_body, f"openLocalScenePackFile missing: {tok}")
    for forbidden in ("cloud_api_base_", "gateway_token_", "InRealmCloudApiBase", "LLCore::Http"):
        check(forbidden not in open_file_body, f"openLocalScenePackFile must stay offline; found {forbidden}")

    open_id_body = func_body(bridge, "bool InRealmSlHostBridge::openInstalledLocalScene(")
    for tok in ("local_pack::findInstalledScene(library_root, scene_id, entry)", "loadLocalSceneEntry(entry, err)"):
        check(tok in open_id_body, f"openInstalledLocalScene missing: {tok}")

    close_body = func_body(bridge, "bool InRealmSlHostBridge::closeLocalScenePack()")
    for tok in (
        "clearLocalScenePackState()",
        "controller_.terrainRenderer().clearAll()",
        "controller_.waterRenderer().clearAll()",
        "scene_builder_.clearCloudModels()",
        "clearFloorVisibilityState()",
        "controller_.onParcelChanged(\"\", -1, false, \"\")",
        "onAgentParcelChanged()",
    ):
        check(tok in close_body, f"closeLocalScenePack missing teardown/restore step: {tok}")

    import_body = func_body(bridge, "bool InRealmSlHostBridge::importLocalScenePackFile(")
    for tok in (
        "local_pack::installPack(pack_path, library_root, entry, &replaced, err)",
        "local_pack_active_ && local_pack_scene_id_ == entry.scene_id",
        "loadLocalSceneEntry(entry, reload_err)",
    ):
        check(tok in import_body, f"importLocalScenePackFile missing update/replace behavior: {tok}")

    # ---- Bridge: parcel handling prefers local over cloud ----------------
    parcel_body = func_body(bridge, "void InRealmSlHostBridge::onAgentParcelChanged()")
    local_pos = parcel_body.find("if (local_pack_active_)")
    cloud_pos = parcel_body.find("if (cloud_api_base_.empty())")
    check(local_pos > 0, "onAgentParcelChanged must handle active local scene")
    check(cloud_pos > 0 and local_pos < cloud_pos, "local scene branch must run before the cloud API check")
    check("skipping cloud query" in parcel_body, "local branch must skip cloud scene queries")
    check("clearLocalScenePackState()" in parcel_body, "no-parcel branch must clear local pack state")

    shutdown_body = func_body(bridge, "void InRealmSlHostBridge::shutdown()")
    check("clearLocalScenePackState()" in shutdown_body, "shutdown must clear local pack state")

    # ---- Bridge: chat commands -------------------------------------------
    chat_body = func_body(bridge, "bool InRealmSlHostBridge::handleChatCommand(")
    for tok in (
        'lower_verb == "local"',
        "describeLocalSceneLibrary()",
        "importLocalScenePackFile(rest, msg)",
        "openInstalledLocalScene(rest)",
        "openLocalScenePackFile(rest)",
        "closeLocalScenePack()",
        "removeInstalledLocalScene(rest, msg)",
        '".inrealm"',
    ):
        check(tok in chat_body, f"chat command missing local subcommand token: {tok}")
    local_cmd_pos = chat_body.find('lower_verb == "local"')
    cloud_cfg_pos = chat_body.find('gSavedSettings.getString("InRealmCloudApiBase")')
    check(local_cmd_pos > 0 and cloud_cfg_pos > 0 and local_cmd_pos < cloud_cfg_pos,
          "local chat commands must be handled before the cloud configuration check")

    # ---- Menu XML ---------------------------------------------------------
    for tok in (
        'label="Open Local InRealm Scene..."',
        'function="InRealm.OpenLocalScene"',
        'label="Close Local InRealm Scene"',
        'function="InRealm.CloseLocalScene"',
    ):
        check(tok in menu_xml, f"menu_viewer.xml missing: {tok}")
    world_pos = menu_xml.find('name="World"')
    open_pos = menu_xml.find('function="InRealm.OpenLocalScene"')
    check(world_pos > 0 and open_pos > world_pos, "local scene menu items must live in the World menu")

    # ---- Menu listeners ---------------------------------------------------
    check('#include "../../hybridworld/inrealm_mode/inrealm_sl_host_bridge.h"' in menu_cpp,
          "llviewermenu.cpp must include the InRealm host bridge header")
    check('#include "llappviewer.h"' in menu_cpp, "llviewermenu.cpp must include llappviewer.h for quitRequested()")
    for tok in (
        "class LLInRealmOpenLocalScene",
        "class LLInRealmCloseLocalScene",
        "LLFilePickerReplyThread::startPicker(",
        "LLFilePicker::FFLOAD_ALL",
        "openLocalScenePackFile(filenames[0])",
        "closeLocalScenePack()",
        'view_listener_t::addMenu(new LLInRealmOpenLocalScene(), "InRealm.OpenLocalScene")',
        'view_listener_t::addMenu(new LLInRealmCloseLocalScene(), "InRealm.CloseLocalScene")',
    ):
        check(tok in menu_cpp, f"llviewermenu.cpp missing: {tok}")

    # ---- Build ------------------------------------------------------------
    check("../../hybridworld/inrealm_mode/inrealm_local_scene_pack.cpp" in cmake,
          "CMakeLists.txt must compile inrealm_local_scene_pack.cpp")
    check("../../hybridworld/inrealm_mode/inrealm_local_scene_pack.h" in cmake,
          "CMakeLists.txt must list inrealm_local_scene_pack.h")

    # ---- Local export (Creator save, separated from cloud publish) --------
    check("writePackFile" in module_h and "LocalPackFile" in module_h, "module header missing writePackFile / LocalPackFile")
    for tok in ("0x04034b50u", "0x02014b50u", "0x06054b50u", "crc32(", "validatePackFile(tmp.string()", "fs::rename(tmp, out"):
        check(tok in module_cpp, f"pack writer missing: {tok}")

    builder_h = read("hybridworld/inrealm_mode/inrealm_scene_builder.h")
    builder_cpp = read("hybridworld/inrealm_mode/inrealm_scene_builder.cpp")
    check("exportLocalPack" in builder_h, "scene builder header missing exportLocalPack")
    check("localPackSceneIdForTitle" in builder_h, "scene builder header missing localPackSceneIdForTitle")
    export_body = func_body(builder_cpp, "bool InRealmSceneBuilder::exportLocalPack(")
    for tok in (
        "localPackSceneIdForTitle(clean_title)",
        "buildManifestJson(scene_id, clean_title)",
        "local_pack::writePackFile(out_path, manifest_json, files, out_error)",
        "isValidModelAssetPath(asset_rel)",
    ):
        check(tok in export_body, f"exportLocalPack missing: {tok}")
    for forbidden in ("cloud_api_base", "gateway_token", "InRealmOwnerApiKey", "saveAndPublishSceneAsync", "LLCore", "LLCoros", "/api/v1/"):
        check(forbidden not in export_body, f"exportLocalPack must stay offline; found {forbidden}")

    check("exportLocalScenePackToFile" in header and "publishCurrentSceneToCloud" in header and "defaultLocalExportDirectory" in header,
          "bridge header missing export/publish separation methods")
    export_bridge = func_body(bridge, "bool InRealmSlHostBridge::exportLocalScenePackToFile(")
    for tok in (
        'gSavedSettings.getBOOL("InRealmCreatorMode")',
        'LLStringUtil::endsWith(lower_path, ".inrealm")',
        "scene_builder_.exportLocalPack(clean_title, path, err)",
        'showSystemTipSafe("InRealm Local: saved " + path)',
    ):
        check(tok in export_bridge, f"exportLocalScenePackToFile missing: {tok}")
    for forbidden in ("cloud_api_base_", "gateway_token_", "InRealmOwnerApiKey", "saveAndPublishSceneAsync", "LLCore", "LLCoros"):
        check(forbidden not in export_bridge, f"exportLocalScenePackToFile must stay offline; found {forbidden}")

    default_dir_body = func_body(bridge, "std::string InRealmSlHostBridge::defaultLocalExportDirectory() const")
    check("LL_PATH_USER_SETTINGS" in default_dir_body and "inrealm_exports" in default_dir_body,
          "default export directory must use LL_PATH_USER_SETTINGS/inrealm_exports")

    publish_bridge = func_body(bridge, "void InRealmSlHostBridge::publishCurrentSceneToCloud(")
    for tok in (
        'gSavedSettings.getBOOL("InRealmCreatorMode")',
        'gSavedSettings.getString("InRealmCloudApiBase")',
        'gSavedSettings.getString("InRealmOwnerApiKey")',
        "saveAndPublishSceneAsync(",
    ):
        check(tok in publish_bridge, f"publishCurrentSceneToCloud missing: {tok}")
    # Chat export_local block must precede save_scene/cloud config and not publish.
    export_cmd_pos = chat_body.find('lower_verb == "export_local"')
    save_scene_pos = chat_body.find('lower_verb == "save_scene"')
    check(export_cmd_pos > 0 and save_scene_pos > export_cmd_pos, "export_local chat command missing or misplaced")
    export_chat_block = chat_body[export_cmd_pos:save_scene_pos if save_scene_pos > export_cmd_pos else export_cmd_pos + 1200]
    for forbidden in ("InRealmOwnerApiKey", "saveAndPublishSceneAsync", "InRealmGatewayToken"):
        check(forbidden not in export_chat_block, f"export_local must stay separate from cloud publish; found {forbidden}")
    check("defaultLocalExportDirectory()" in export_chat_block and "exportLocalScenePackToFile(" in export_chat_block,
          "export_local chat command must use cross-platform export directory and local export")

    # No hardcoded Windows save directories in the save/export code paths.
    for rel, src in (("bridge", bridge), ("scene_builder", builder_cpp), ("llviewermenu", menu_cpp)):
        for bad in ('"C:\\', '"C:/', "/Users/", "\\\\Users\\\\", "AppData"):
            check(bad not in src, f"{rel} contains hardcoded path token {bad}")

    # Menus for export + publish.
    for tok in (
        'label="Export Local InRealm Scene..."',
        'function="InRealm.ExportLocalScene"',
        'label="Publish InRealm Scene to Cloud..."',
        'function="InRealm.PublishScene"',
    ):
        check(tok in menu_xml, f"menu_viewer.xml missing: {tok}")
    for tok in (
        "class LLInRealmExportLocalScene",
        "class LLInRealmPublishScene",
        "LLFilePicker::FFSAVE_ALL",
        "localPackSceneIdForTitle(title)",
        "exportLocalScenePackToFile(title, filenames[0], msg)",
        "publishCurrentSceneToCloud(\"\")",
        'view_listener_t::addMenu(new LLInRealmExportLocalScene(), "InRealm.ExportLocalScene")',
        'view_listener_t::addMenu(new LLInRealmPublishScene(), "InRealm.PublishScene")',
    ):
        check(tok in menu_cpp, f"llviewermenu.cpp missing: {tok}")

    if FAILURES:
        print(f"InRealm local scene pack source guards FAILED: {len(FAILURES)}")
        for f in FAILURES:
            print("  - " + f)
        return 1
    print("InRealm local scene pack source guards OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
