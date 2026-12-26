#!/usr/bin/env python3
# $LicenseInfo:firstyear=2026&license=viewerlgpl$
# InRealm Viewer Source Code
# Copyright (C) 2026, InRealm contributors.
# Licensed under the GNU Lesser General Public License, version 2.1.
# $/LicenseInfo$

"""Source guards for the unified InRealm visibility policy wiring.

Locks in:
  * inrealm_sl_host_bridge.cpp routes object / avatar / bounds visibility and
    per-layer audio through the unified policy module and the SL parcel bitmap;
  * the fixed anchor_z-50/+80 band helpers no longer exist;
  * each region-scenes layer gets its own *derived* vertical range;
  * SceneBuilder exposes a world-space bounds query for content measurement;
  * the new module is registered in the newview CMake build.
"""
import pathlib

ROOT = pathlib.Path(__file__).resolve().parents[2]


def extract_body(text, sig):
    idx = text.find(sig)
    assert idx >= 0, sig
    brace = text.index("{", idx)
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[brace:i + 1]
    raise AssertionError(sig)


def main():
    bridge = (ROOT / "hybridworld/inrealm_mode/inrealm_sl_host_bridge.cpp").read_text()
    header = (ROOT / "hybridworld/inrealm_mode/inrealm_sl_host_bridge.h").read_text()
    sb_cpp = (ROOT / "hybridworld/inrealm_mode/inrealm_scene_builder.cpp").read_text()
    sb_h = (ROOT / "hybridworld/inrealm_mode/inrealm_scene_builder.h").read_text()
    cmake = (ROOT / "indra/newview/CMakeLists.txt").read_text()

    # Module registration
    assert "inrealm_visibility_policy.cpp" in cmake
    assert "inrealm_visibility_policy.h" in cmake
    assert 'include "inrealm_visibility_policy.h"' in bridge
    assert "struct InRealmLayerContentBounds" in header
    assert "InRealmLayerContentBounds* out_content_bounds = nullptr" in header

    # Old fixed vertical band (anchor_z-50/+80) is gone.
    assert "isRegionZWithinVerticalBand" not in bridge
    assert "isRegionZRangeWithinVerticalBand" not in bridge

    # Unified policy helpers exist.
    for helper in ("visibilityLayerFromFloor", "rebuildVisibilitySnapshotLocked",
                   "snapshotVisibilityLayers", "isRegionPointVisibleInActiveLayers",
                   "isRegionBoundsVisibleInActiveLayers", "floorLayerContainsAgent",
                   "deriveLayerVerticalBounds", "agentParcelOverlayReady",
                   "isGlobalPosInAgentParcelFootprint", "clearFloorVisibilityState"):
        assert helper in bridge, helper

    # Per-layer parsing: optional authoritative min_z/max_z and footprint_xy.
    assert 'layer.if_contains("min_z")' in bridge
    assert 'layer.if_contains("max_z")' in bridge
    assert 'layer.if_contains("footprint_xy")' in bridge
    assert "visibility::sanitizePolygon(polygon)" in bridge
    assert "deriveLayerVerticalBounds(applied.anchor_z_region" in bridge
    assert "rebuildVisibilitySnapshotLocked(floorState())" in bridge

    # Content bounds: terrain range + skirt, water level ± wave pad, model bounds.
    load = extract_body(bridge, "bool InRealmSlHostBridge::loadDownloadedLayerAssets(")
    assert "InRealmLayerContentBounds* out_content_bounds,\n    const std::string& local_asset_root)" in bridge
    assert "terrain.height_range_meters[0] - terrain.skirt_depth_meters" in load
    assert "terrain.height_range_meters[1]" in load
    assert "water.anchor_position[2] + water.local_water_level_offset" in load
    assert "scene_builder_.computeWorldBounds(model_min, model_max)" in load
    assert "loadCloudModel(" in load

    # Object visibility: unified point policy + parcel footprint bitmap, fail-closed identity rules kept.
    obj = extract_body(bridge, "bool InRealmSlHostBridge::shouldRenderObject(")
    assert "obj->isHUDAttachment()" in obj
    assert "isRegionPointVisibleInActiveLayers(pos_region.mV[VX], pos_region.mV[VY], pos_region.mV[VZ])" in obj
    assert "isGlobalPosInAgentParcelFootprint(pos_global, obj_parcel_local_id, pcfg.active_parcel_local_id)" in obj
    assert "shouldRenderSlObject(" in obj
    assert "isRegionZWithinVerticalBand" not in obj

    # Bounds visibility: fail-closed on unresolved identity, unified bounds policy, bitmap probes.
    bounds = extract_body(bridge, "bool InRealmSlHostBridge::shouldRenderObjectBoundsAgent(")
    fail_region = bounds[bounds.find("!region || !agent_parcel"):]
    assert "return false;" in fail_region[:260]
    assert "isRegionBoundsVisibleInActiveLayers(obj_min_x" in bounds
    assert "agentParcelOverlayReady(pm)" in bounds
    assert "visibility::buildRectProbePoints(" in bounds
    assert "pm->inAgentParcel(probe_global)" in bounds

    # Avatar visibility: self always visible, unified policy, parcel bitmap for others.
    av = extract_body(bridge, "bool InRealmSlHostBridge::shouldRenderAvatar(")
    assert "avatar->isSelf()" in av
    assert "isRegionPointVisibleInActiveLayers(avatar_region.mV[VX], avatar_region.mV[VY], avatar_region.mV[VZ])" in av
    assert "isGlobalPosInAgentParcelFootprint(avatar_global, avatar_parcel_local_id, pcfg.active_parcel_local_id)" in av
    assert "shouldRenderSlAvatar(" in av

    # Audio: per-layer footprint + vertical range, no layer_radius_z-only band.
    audio = extract_body(bridge, "void updateFloorStreamAudio(")
    assert "floorLayerContainsAgent(l, agent_x, agent_y, agent_z)" in audio

    # Snapshot cleared when leaving InRealm / shutting down.
    shutdown = extract_body(bridge, "void InRealmSlHostBridge::shutdown()")
    assert "clearFloorVisibilityState()" in shutdown
    assert 'controller_.onParcelChanged("", -1, false, "")' in shutdown
    parcel_change = extract_body(bridge, "void InRealmSlHostBridge::onAgentParcelChanged()")
    assert "clearFloorVisibilityState()" in parcel_change

    # SceneBuilder world bounds.
    assert "bool computeWorldBounds(std::array<float, 3>& out_min, std::array<float, 3>& out_max) const;" in sb_h
    wb = extract_body(sb_cpp, "bool InRealmSceneBuilder::computeWorldBounds(")
    assert "computeModelBBoxFromCpu(" in wb
    assert "st.gpu_models.find(item.model_key)" in wb
    assert "st.pending_models.find(item.model_key)" in wb
    assert "std::lock_guard<std::mutex> model_lock(st.model_mtx);" in wb
    assert "if (items.empty()) return false;" in wb
    cpu = extract_body(sb_cpp, "static bool computeModelBBoxFromCpu(")
    assert "acc.minValues.size() >= 3" in cpu and "acc.maxValues.size() >= 3" in cpu
    assert "acc.ByteStride(bv)" in cpu
    assert "const float sy = -wz;" in cpu and "const float sz = wy;" in cpu
    assert "node.translation.size() == 3" in cpu
    # Model validation count stays pinned (cloud + bounded local helper).
    assert sb_cpp.count("validateLoadedGlbModel(model") == 2

    print("InRealm visibility policy source guards OK")


if __name__ == "__main__":
    main()
