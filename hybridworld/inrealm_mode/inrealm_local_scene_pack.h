/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

// Viewer-side support for local ".inrealm" scene packages: the Viewer can
// import, validate, list, open, replace and remove local scene packs without
// any InRealm cloud access (InRealm Local product mode).
//
// A .inrealm file is a ZIP archive (deflate or stored) containing:
//   * manifest.json  -- "inrealm-scene-pack" formatVersion 1 or 2
//   * the exact asset files referenced by the manifest (no extra files).
//
// This module is pure C++17 + zlib so it can be unit-tested standalone; the
// Viewer bridge calls it and then feeds the extracted manifest/assets into the
// existing InRealm scene loading pipeline (terrain / water / GLB models).

#include <cstdint>
#include <string>
#include <vector>

#include "inrealm_mode_types.h"

namespace hybridworld::inrealm::local_pack {

constexpr const char* kPackFormat = "inrealm-scene-pack";
constexpr const char* kManifestName = "manifest.json";

// Hard limits (mirrors backend packages/scene_pack/inrealm_scene_pack.py).
constexpr uint64_t kMaxArchiveBytes = 256ull * 1024 * 1024;
constexpr uint64_t kMaxManifestBytes = 1ull * 1024 * 1024;
constexpr uint64_t kMaxFileBytes = 64ull * 1024 * 1024;
constexpr uint64_t kMaxTotalBytes = 256ull * 1024 * 1024;
constexpr uint32_t kMaxFiles = 2000;
constexpr uint32_t kMaxCompressionRatio = 1000;
constexpr uint32_t kMaxStoredNameBytes = 512;

struct LocalSceneAsset {
    std::string path;     // normalized relative asset path inside the pack
    uint64_t size{0};     // uncompressed size in bytes
};

// Validated manifest information (no extraction).
struct LocalScenePack {
    std::string format;
    int format_version{0};
    std::string scene_id;
    std::string title;
    std::string description;
    std::string manifest_json;             // raw manifest.json text
    std::string water_asset_path;          // v2 water/water.json path, empty when absent
    std::vector<LocalSceneAsset> assets;   // referenced assets, sorted by path
    uint64_t total_asset_bytes{0};
};

// One installed local scene in the Viewer's local scene library.
struct LocalSceneEntry {
    std::string scene_id;
    std::string title;
    std::string description;
    std::string directory;    // installed directory (<library_root>/<scene_id>)
    int64_t imported_unix_time{0};
    uint64_t total_asset_bytes{0};
    uint32_t asset_count{0};
    std::vector<LocalSceneAsset> assets;
};

// ---------------------------------------------------------------------------
// Pure manifest parsing / validation
// ---------------------------------------------------------------------------

// Validate manifest JSON text (v1 or v2, plus the optional Viewer layer fields
// min_z / max_z / footprint_xy / layer_radius_z / audio_stream_url / ...).
// Fills scene_id/title/description/assets; does NOT touch the filesystem.
bool parseManifestJson(const std::string& manifest_json, LocalScenePack& out, std::string& out_error);

// Asset path safety: normalized relative POSIX path, ASCII [A-Za-z0-9._/-],
// no empty / "." / ".." components, no leading slash, at most 512 bytes.
bool isSafeAssetPath(const std::string& path);

// Per-file content checks: PNG/JPEG/WebP signatures (2:1 for equirectangular
// environment images), GLB 2.0 header + chunk layout + embedded glTF JSON
// (asset.version 2.0, no external URIs), glTF JSON equivalent.
bool validateAssetBytes(const std::string& path, const std::vector<uint8_t>& data, std::string& out_error);

// ---------------------------------------------------------------------------
// Archive operations
// ---------------------------------------------------------------------------

// Validate a .inrealm ZIP archive end to end without writing anything to disk:
// ZIP layout, entry names, sizes / compression ratio, manifest rules, exact
// archive file set and every asset's content header.
bool validatePackFile(const std::string& pack_path, LocalScenePack& out, std::string& out_error);

// Validate and extract a .inrealm archive into
// <library_root>/<scene_id>/. Re-importing the same scene_id atomically
// replaces the previously installed copy (scene update). Extraction happens in
// a staging directory first; failures leave the previous install untouched.
bool installPack(const std::string& pack_path,
                 const std::string& library_root,
                 LocalSceneEntry& out_entry,
                 bool* out_replaced,
                 std::string& out_error);

// Scan <library_root> for installed local scenes (sorted by scene_id).
bool listInstalledScenes(const std::string& library_root, std::vector<LocalSceneEntry>& out_entries);

// Locate one installed scene by scene_id.
bool findInstalledScene(const std::string& library_root, const std::string& scene_id, LocalSceneEntry& out_entry);

// Delete an installed scene from the library.
bool removeInstalledScene(const std::string& library_root, const std::string& scene_id, std::string& out_error);

// Read the installed manifest.json text for a library entry.
bool readInstalledManifest(const LocalSceneEntry& entry, std::string& out_manifest_json, std::string& out_error);

// Parse Imago/Cloud Scene Pack v2 waterDocument JSON into scene-root-local
// runtime data. Coordinates remain metres in the Imago X/Z plane.
bool parseWaterJson(const std::string& water_json, WaterSystemSpec& out, std::string& out_error);


// One asset file supplied to writePackFile (relative pack path + raw bytes).
struct LocalPackFile {
    std::string path;
    std::vector<uint8_t> data;
};

// Create a .inrealm ZIP archive locally (stored entries + CRC32) from manifest
// JSON and exactly the asset files it references. The manifest and every asset
// are validated with the same rules as installPack (so a written pack can be
// re-imported by installPack / opened via InRealm Local), and the written
// archive is re-validated with validatePackFile before it is atomically moved
// into place. No cloud, network or owner credential is involved.
bool writePackFile(const std::string& out_path,
                   const std::string& manifest_json,
                   const std::vector<LocalPackFile>& files,
                   std::string& out_error);

// Library root directory used by the Viewer when a settings path is given.
// (Pure string join; does not create directories.)
std::string joinLibraryPath(const std::string& library_root, const std::string& child);

} // namespace hybridworld::inrealm::local_pack
