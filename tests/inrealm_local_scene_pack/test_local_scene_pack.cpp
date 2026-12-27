/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_local_scene_pack.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace hybridworld::inrealm::local_pack;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
} while (0)

#define CHECK_ERR(err, substr) do { \
    if ((err).find(substr) == std::string::npos) { \
        std::printf("FAIL %s:%d: expected error containing '%s', got '%s'\n", __FILE__, __LINE__, substr, (err).c_str()); \
        ++g_failures; \
    } \
} while (0)

std::vector<uint8_t> readFileBytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string fixture(const fs::path& dir, const std::string& name) {
    return (dir / (name + ".inrealm")).string();
}

void testSafePaths() {
    CHECK(isSafeAssetPath("manifest.json"));
    CHECK(isSafeAssetPath("assets/models/scene.glb"));
    CHECK(isSafeAssetPath("terrain/heightmap.png"));
    CHECK(isSafeAssetPath("a/b-c_d.e"));
    CHECK(!isSafeAssetPath(""));
    CHECK(!isSafeAssetPath("/abs"));
    CHECK(!isSafeAssetPath("../escape"));
    CHECK(!isSafeAssetPath("a/../b"));
    CHECK(!isSafeAssetPath("a/./b"));
    CHECK(!isSafeAssetPath("a//b"));
    CHECK(!isSafeAssetPath("a\\b"));
    CHECK(!isSafeAssetPath("C:evil"));
    CHECK(!isSafeAssetPath("a/b/"));
    CHECK(!isSafeAssetPath(std::string("a/") + std::string(600, 'x')));
    CHECK(!isSafeAssetPath("sp ace.txt"));
    CHECK(!isSafeAssetPath("bad\x01name"));
}

void testManifestParsing() {
    LocalScenePack pack;
    std::string err;

    // Minimal valid v1.
    const std::string v1 = R"JSON({
        "format": "inrealm-scene-pack", "formatVersion": 1,
        "scene": {"id": "scene_1", "title": "Scene One"},
        "content": {"models": [{"id": "main", "name": "Main", "asset": "assets/models/scene.glb",
                                 "position": [0, 0, 0], "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}]}
    })JSON";
    CHECK(parseManifestJson(v1, pack, err));
    CHECK(pack.scene_id == "scene_1" && pack.title == "Scene One" && pack.format_version == 1);
    CHECK(pack.assets.size() == 1 && pack.assets[0].path == "assets/models/scene.glb");

    // Valid v2 with layer fields + models.
    const std::string v2 = R"JSON({
        "format": "inrealm-scene-pack", "formatVersion": 2,
        "scene": {"id": "scene_2", "title": "Scene Two", "description": "desc"},
        "environment": {"useSlNativeSky": true, "useSlNativeLighting": true},
        "terrain": {"heightmap": "terrain/heightmap.png", "splatmap": "terrain/splatmap.png",
                     "sizeMeters": [128, 128], "heightRangeMeters": [-4, 28], "skirtDepthMeters": 8,
                     "materials": {"grass": {"roughness": 0.8, "albedo": "terrain/materials/grass.png"}},
                     "enableLocalCollision": false},
        "water": "water/water.json",
        "content": {"models": [{"id": "m1", "asset": "assets/models/a.glb"}]},
        "min_z": -20, "max_z": 90, "footprint_xy": [[0,0],[10,0],[10,10]], "layer_radius_z": 33,
        "audio_stream_url": "https://example.com/radio.mp3", "hide_outside_parcel": true,
        "ocean_enabled": true, "ground_type": "ocean", "env_settings": {"wave": 0.5}
    })JSON";
    CHECK(parseManifestJson(v2, pack, err));
    CHECK(pack.format_version == 2 && pack.assets.size() == 5);
    // Sorted asset paths.
    CHECK(pack.assets[0].path == "assets/models/a.glb");
    CHECK(pack.assets[1].path == "terrain/heightmap.png");
    CHECK(pack.assets[2].path == "terrain/materials/grass.png");
    CHECK(pack.assets[3].path == "terrain/splatmap.png");
    CHECK(pack.assets[4].path == "water/water.json");

    auto expect_fail = [&](const std::string& json, const char* substr) {
        LocalScenePack p;
        std::string e;
        CHECK(!parseManifestJson(json, p, e));
        CHECK_ERR(e, substr);
    };
    expect_fail("{", "not valid JSON");
    expect_fail("[]", "root must be an object");
    expect_fail(v1 + " trailing", "not valid JSON");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"t"},"content":{"models":[]},"terrain":{}})",
                "unsupported field");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a b","title":"t"},"content":{"models":[]}})",
                "scene.id");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"   "},"content":{"models":[]}})",
                "scene.title");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"t"},"content":{}})",
                "environment or models");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"t"},"content":{"models":[{"id":"a","asset":"/abs.glb"}]}})",
                "model asset");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"t"},"content":{"models":[{"id":"a","asset":"assets/models/a.glb"},{"id":"a","asset":"assets/models/b.glb"}]}})",
                "duplicate model id");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"t"},"content":{"models":[{"id":"a","asset":"assets/models/a.glb","position":[1,2]}]}})",
                "model.position");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"t"},"content":{"environment":{"type":"cubemap","image":"assets/environment/a.png"}}})",
                "equirectangular");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"terrain":{"heightmap":"../h.png"}})",
                "terrain.heightmap");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"terrain":{"heightmap":"terrain/h.gif"}})",
                "terrain.heightmap");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"water":"assets/water.json"})",
                "water config");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"objects":{"optionalGlb":"assets/models/a.glb"}})",
                "objects.optionalGlb");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"environment":{"useSlNativeSky":true}})",
                "no scene content");
    expect_fail(R"JSON({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"water":"water/a.json","audio_stream_url":"javascript:alert(1)"})JSON",
                "audio_stream_url");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"water":"water/a.json","min_z":"low"})",
                "min_z");
    expect_fail(R"({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"a","title":"t"},"water":"water/a.json","footprint_xy":[[0,0],[1,"x"]]})",
                "footprint_xy");
    // JSON duplicate key rejection.
    expect_fail(R"({"format":"inrealm-scene-pack","format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"a","title":"t"},"content":{"models":[]}})",
                "duplicate JSON object key");
}

void testAssetValidation() {
    std::string err;
    // 8x8 PNG (1:1).
    const std::vector<uint8_t> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
                                      0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
                                      0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x08};
    CHECK(validateAssetBytes("terrain/heightmap.png", png, err));
    // Equirectangular: 1:1 is rejected, 2:1 (8x4) accepted.
    CHECK(!validateAssetBytes("assets/environment/sky.png", png, err));
    CHECK_ERR(err, "2:1");
    auto png_2to1 = png;
    png_2to1[23] = 0x04; // height = 4 (width 8)
    CHECK(validateAssetBytes("assets/environment/sky.png", png_2to1, err));
    CHECK(!validateAssetBytes("terrain/heightmap.png", std::vector<uint8_t>{1, 2, 3}, err));
    CHECK_ERR(err, "PNG");

    const std::vector<uint8_t> jpg = {0xFF, 0xD8, 0xFF, 0xD9};
    CHECK(validateAssetBytes("assets/environment/a.jpg", jpg, err));
    CHECK(!validateAssetBytes("assets/environment/a.jpg", std::vector<uint8_t>{0x00, 0x01}, err));
    const std::vector<uint8_t> webp = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P'};
    CHECK(validateAssetBytes("assets/environment/a.webp", webp, err));
    CHECK(!validateAssetBytes("assets/environment/a.webp", std::vector<uint8_t>{'R', 'I', 'F', 'F'}, err));

    // Minimal valid GLB: header + JSON chunk + BIN chunk.
    auto make_glb = [](const std::string& json_text, bool add_bin, bool bad_len) {
        std::string json = json_text;
        while (json.size() % 4) json.push_back(' ');
        std::vector<uint8_t> out = {'g', 'l', 'T', 'F'};
        auto push32 = [&out](uint32_t v) {
            out.push_back(static_cast<uint8_t>(v & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
            out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
        };
        const uint32_t bin_len = add_bin ? 4u : 0u;
        const uint32_t total = 12u + 8u + static_cast<uint32_t>(json.size()) + (add_bin ? 8u + bin_len : 0u);
        push32(2);
        push32(total + (bad_len ? 4u : 0u));
        push32(static_cast<uint32_t>(json.size()));
        push32(0x4E4F534A);
        out.insert(out.end(), json.begin(), json.end());
        if (add_bin) {
            push32(bin_len);
            push32(0x004E4942);
            out.insert(out.end(), 4, 0);
        }
        return out;
    };
    CHECK(validateAssetBytes("assets/models/a.glb", make_glb(R"({"asset":{"version":"2.0"}})", true, false), err));
    CHECK(validateAssetBytes("assets/models/a.glb", make_glb(R"({"asset":{"version":"2.0"}})", false, false), err));
    CHECK(!validateAssetBytes("assets/models/a.glb", make_glb(R"({"asset":{"version":"2.0"}})", true, true), err));
    CHECK_ERR(err, "declared length");
    CHECK(!validateAssetBytes("assets/models/a.glb", make_glb(R"({"asset":{"version":"1.0"}})", false, false), err));
    CHECK_ERR(err, "asset.version");
    CHECK(!validateAssetBytes("assets/models/a.glb", make_glb(R"({"asset":{"version":"2.0"},"images":[{"uri":"tex.png"}]})", false, false), err));
    CHECK_ERR(err, "external URI");
    CHECK(!validateAssetBytes("assets/models/a.glb", std::vector<uint8_t>{'g', 'l', 'T', 'F'}, err));

    const std::string gltf_ok = R"({"asset":{"version":"2.0"},"buffers":[{"uri":"data:application/octet-stream;base64,AAAA","byteLength":4}]})";
    CHECK(validateAssetBytes("assets/models/a.gltf", std::vector<uint8_t>(gltf_ok.begin(), gltf_ok.end()), err));
    const std::string gltf_bad = R"({"asset":{"version":"2.0"},"buffers":[{"uri":"a.bin","byteLength":4}]})";
    CHECK(!validateAssetBytes("assets/models/a.gltf", std::vector<uint8_t>(gltf_bad.begin(), gltf_bad.end()), err));
    CHECK_ERR(err, "external URI");
}

void testWaterJsonParsing() {
    const std::string water = R"JSON({
      "enabled": true, "levelY": 20, "shallowColor": "#2dd4bf", "deepColor": "#0f766e",
      "ocean": {"enabled": true, "levelMeters": 20, "shallowColor": "#2dd4bf",
        "deepColor": "#0f766e", "waveAmplitude": 0.8, "waveFrequency": 2.5, "horizonFog": true},
      "lakes": [{"id":"lake_a","center":{"x":10,"z":20},"radiusMeters":30,
        "elevationMeters": 22.5,"rippleStrength":0.3,
        "boundaryPoints":[{"x":0,"z":0},{"x":20,"z":0},{"x":15,"z":18},{"x":2,"z":16}]}],
      "streams": [{"id":"river_a","points":[{"x":-10,"z":0},{"x":0,"z":2},{"x":10,"z":5}],
        "widthMeters":4.5,"flowSpeed":1.8,"foamIntensity":0.4}]
    })JSON";
    WaterSystemSpec parsed;
    std::string err;
    CHECK(parseWaterJson(water, parsed, err));
    CHECK(parsed.ocean_enabled && parsed.ocean_level_meters == 20.0f);
    CHECK(parsed.lakes.size() == 1 && parsed.lakes[0].boundary_points.size() == 4);
    CHECK(parsed.lakes[0].boundary_points[2].x == 15.0f);
    CHECK(parsed.rivers.size() == 1 && parsed.rivers[0].points.size() == 3);
    CHECK(parsed.rivers[0].width_meters == 4.5f && parsed.rivers[0].flow_speed == 1.8f);

    CHECK(!parseWaterJson(R"({"ocean":{},"lakes":[],"streams":[]})", parsed, err));
    CHECK(!parseWaterJson(R"({"ocean":{"enabled":true,"levelMeters":0,"shallowColor":"#fff","deepColor":"#000","waveAmplitude":1,"waveFrequency":1,"horizonFog":true},"lakes":[],"streams":[]})", parsed, err));
    CHECK(!parseWaterJson(R"({"ocean":{"enabled":true,"levelMeters":0,"shallowColor":"#ffffff","deepColor":"#000000","waveAmplitude":1,"waveFrequency":1,"horizonFog":true},"lakes":[{"id":"x","center":{"x":0,"z":0},"radiusMeters":2,"elevationMeters":0,"rippleStrength":0.1,"boundaryPoints":[{"x":0,"z":0},{"x":1,"z":0}]}],"streams":[]})", parsed, err));
}

void testFixtures(const fs::path& fix_dir) {
    struct Expect { bool ok; const char* error; };
    const std::map<std::string, Expect> expectations = {
        {"v1_models", {true, ""}},
        {"v1_models_deflate", {true, ""}},
        {"v1_env", {true, ""}},
        {"v1_env_jpg", {true, ""}},
        {"v1_env_webp", {true, ""}},
        {"v2_terrain", {true, ""}},
        {"v2_terrain_deflate", {true, ""}},
        {"v2_models", {true, ""}},
        {"v2_optional_glb", {true, ""}},
        {"v2_water_only", {true, ""}},
        {"v2_with_dir_entries", {true, ""}},
        {"gltf_data_uri", {true, ""}},
        {"v1_replace_a", {true, ""}},
        {"v1_replace_b", {true, ""}},
        {"zip_slip", {false, "unsafe archive entry path"}},
        {"abs_path", {false, "unsafe archive entry path"}},
        {"symlink_entry", {false, "symbolic links"}},
        {"unreferenced", {false, "unreferenced"}},
        {"missing_asset", {false, "missing assets"}},
        {"duplicate_entry", {false, "duplicate archive entry"}},
        {"encrypted_entry", {false, "encrypted"}},
        {"unsupported_method", {false, "unsupported ZIP compression method"}},
        {"bad_crc", {false, "CRC mismatch"}},
        {"bad_glb_length", {false, "correct declared length"}},
        {"bad_glb_first_bin", {false, "JSON chunk must be first"}},
        {"bad_gltf_version", {false, "asset.version must be 2.0"}},
        {"gltf_external_uri", {false, "external URI"}},
        {"bad_png_sig", {false, "invalid PNG signature"}},
        {"env_not_2to1", {false, "2:1"}},
        {"manifest_wrong_format", {false, "unsupported Scene Pack format"}},
        {"manifest_unknown_version", {false, "unsupported Scene Pack formatVersion"}},
        {"manifest_v1_extra_key", {false, "unsupported field"}},
        {"manifest_bad_json", {false, "not valid JSON"}},
        {"no_manifest", {false, "missing manifest.json"}},
        {"empty_zip", {false, "file count"}},
        {"v2_unknown_terrain_field", {false, "terrain contains unsupported field"}},
        {"water_traversal", {false, "water config"}},
        {"audio_bad_scheme", {false, "audio_stream_url"}},
        {"v2_no_content", {false, "no scene content"}},
        {"footprint_bad", {false, "footprint_xy"}},
        {"ratio_bomb", {false, "compression ratio"}},
        {"oversize_file", {false, "per-file limit"}},
        {"oversize_total", {false, "total uncompressed"}},
        {"unused_directory", {false, "unused directory"}},
        {"oversize_manifest", {false, "manifest exceeds size limit"}},
        {"zip64_marker", {false, "ZIP64"}},
        {"not_a_zip", {false, "not a valid ZIP"}},
    };
    for (const auto& kv : expectations) {
        LocalScenePack pack;
        std::string err;
        const std::string path = fixture(fix_dir, kv.first);
        const bool ok = validatePackFile(path, pack, err);
        if (ok != kv.second.ok) {
            std::printf("FAIL fixture %s: expected ok=%d got ok=%d err='%s'\n",
                        kv.first.c_str(), kv.second.ok, ok, err.c_str());
            ++g_failures;
            continue;
        }
        if (!ok) {
            if (err.find(kv.second.error) == std::string::npos) {
                std::printf("FAIL fixture %s: expected error '%s', got '%s'\n",
                            kv.first.c_str(), kv.second.error, err.c_str());
                ++g_failures;
            }
        } else if (kv.first == "v2_terrain") {
            CHECK(pack.scene_id == "scene_terrain" && pack.title == "Terrain Scene");
            CHECK(pack.assets.size() == 3 && pack.total_asset_bytes > 0);
        } else if (kv.first == "v1_models_deflate") {
            CHECK(pack.scene_id == "scene_demo" && pack.assets.size() == 1 && pack.assets[0].size > 20);
        }
    }
}

void testInstallLifecycle(const fs::path& fix_dir, const fs::path& lib_root) {
    std::error_code ec;
    fs::remove_all(lib_root, ec);
    const std::string lib = lib_root.string();
    LocalSceneEntry entry;
    std::string err;

    // Empty library root rejected.
    bool replaced = true;
    CHECK(!installPack(fixture(fix_dir, "v1_models"), "", entry, &replaced, err));
    CHECK(replaced == false);

    // Install v2 terrain pack into a not-yet-existing library.
    CHECK(installPack(fixture(fix_dir, "v2_terrain"), lib, entry, &replaced, err));
    CHECK(!replaced);
    CHECK(entry.scene_id == "scene_terrain");
    CHECK(entry.title == "Terrain Scene");
    CHECK(entry.asset_count == 3);
    CHECK(entry.directory == (fs::path(lib) / "scene_terrain").string());
    CHECK(fs::exists(fs::path(entry.directory) / "manifest.json"));
    CHECK(fs::exists(fs::path(entry.directory) / "terrain" / "heightmap.png"));
    CHECK(fs::exists(fs::path(entry.directory) / "water" / "water.json"));
    CHECK(entry.total_asset_bytes > 0 && entry.imported_unix_time > 0);

    // Installed manifest round-trips to the same scene.
    std::string manifest;
    CHECK(readInstalledManifest(entry, manifest, err));
    LocalScenePack reparsed;
    CHECK(parseManifestJson(manifest, reparsed, err));
    CHECK(reparsed.scene_id == "scene_terrain" && reparsed.title == "Terrain Scene");

    // Deflated v1 pack.
    CHECK(installPack(fixture(fix_dir, "v1_models_deflate"), lib, entry, &replaced, err));
    CHECK(!replaced && entry.scene_id == "scene_demo");

    std::vector<LocalSceneEntry> listed;
    CHECK(listInstalledScenes(lib, listed));
    CHECK(listed.size() == 2);
    if (listed.size() == 2) {
        CHECK(listed[0].scene_id == "scene_demo" && listed[1].scene_id == "scene_terrain");
        CHECK(listed[0].title == "Demo Scene");
    }

    // Find installed scene + missing / invalid ids.
    LocalSceneEntry found;
    CHECK(findInstalledScene(lib, "scene_terrain", found));
    CHECK(found.scene_id == "scene_terrain" && found.asset_count == 3);
    CHECK(!findInstalledScene(lib, "scene_missing", found));
    CHECK(!findInstalledScene(lib, "../escape", found));

    // Install original, then replace with a new revision of the same scene id.
    CHECK(installPack(fixture(fix_dir, "v1_replace_a"), lib, entry, &replaced, err));
    CHECK(!replaced && entry.title == "Original Title");
    const std::string replace_dir = (fs::path(lib) / "scene_replace").string();
    CHECK(fs::exists(fs::path(replace_dir) / "assets" / "models" / "scene.glb"));
    CHECK(installPack(fixture(fix_dir, "v1_replace_b"), lib, entry, &replaced, err));
    CHECK(replaced);
    CHECK(entry.title == "Replaced Title");
    CHECK(fs::exists(fs::path(replace_dir) / "assets" / "models" / "v2.glb"));
    CHECK(!fs::exists(fs::path(replace_dir) / "assets" / "models" / "scene.glb")); // old asset removed
    CHECK(findInstalledScene(lib, "scene_replace", found));
    CHECK(found.title == "Replaced Title" && found.asset_count == 1);
    // Title came from the new manifest.
    CHECK(listInstalledScenes(lib, listed));
    CHECK(listed.size() == 3);

    // A failing re-install (scene_demo with corrupt GLB) must leave the old copy intact
    // and must not leave staging directories behind.
    CHECK(installPack(fixture(fix_dir, "v1_models"), lib, entry, &replaced, err));
    CHECK(findInstalledScene(lib, "scene_demo", found));
    const std::vector<uint8_t> before = readFileBytes(fs::path(found.directory) / "assets" / "models" / "scene.glb");
    LocalSceneEntry failed_entry;
    replaced = true;
    CHECK(!installPack(fixture(fix_dir, "bad_glb_length"), lib, failed_entry, &replaced, err));
    CHECK_ERR(err, "correct declared length");
    CHECK(replaced == false);
    CHECK(findInstalledScene(lib, "scene_demo", found));
    const std::vector<uint8_t> after = readFileBytes(fs::path(found.directory) / "assets" / "models" / "scene.glb");
    CHECK(before == after);
    int hidden_entries = 0;
    for (const auto& de : fs::directory_iterator(lib)) {
        if (de.path().filename().string().rfind('.', 0) == 0) ++hidden_entries;
    }
    CHECK(hidden_entries == 0);

    // Tampered installed manifest is skipped by listing/find.
    {
        std::ofstream bad(fs::path(replace_dir) / "manifest.json", std::ios::trunc);
        bad << "{broken";
    }
    CHECK(!findInstalledScene(lib, "scene_replace", found));
    CHECK(listInstalledScenes(lib, listed));
    CHECK(listed.size() == 2);
    for (const auto& e : listed) CHECK(e.scene_id != "scene_replace");

    // Remove installed scenes.
    CHECK(removeInstalledScene(lib, "scene_replace", err));
    CHECK(!fs::exists(replace_dir));
    CHECK(!removeInstalledScene(lib, "scene_replace", err));
    CHECK_ERR(err, "not installed");
    CHECK(!removeInstalledScene(lib, "../escape", err));
    CHECK(removeInstalledScene(lib, "scene_demo", err));
    CHECK(listInstalledScenes(lib, listed));
    CHECK(listed.size() == 1 && listed[0].scene_id == "scene_terrain");

    // Missing library root lists as empty without error.
    CHECK(listInstalledScenes((fs::path(lib) / "nope").string(), listed));
    CHECK(listed.empty());
}


void testWritePack(const fs::path& lib_root) {
    const fs::path out_dir = lib_root / "exports";
    std::string err;

    // Minimal valid GLB 2.0 (JSON chunk only) and 8x8 PNG (for terrain heightmap).
    const std::vector<uint8_t> glb = [&]() {
        std::string json = "{\"asset\":{\"version\":\"2.0\"}}";
        while (json.size() % 4 != 0) json.push_back(' ');
        std::vector<uint8_t> out = {'g', 'l', 'T', 'F'};
        auto put32 = [&out](uint32_t v) {
            out.push_back(v & 0xFF); out.push_back((v >> 8) & 0xFF);
            out.push_back((v >> 16) & 0xFF); out.push_back((v >> 24) & 0xFF);
        };
        put32(2);
        put32(static_cast<uint32_t>(12 + 8 + json.size()));
        put32(static_cast<uint32_t>(json.size()));
        put32(0x4E4F534A);
        out.insert(out.end(), json.begin(), json.end());
        return out;
    }();
    const std::vector<uint8_t> png = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
                                      0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
                                      0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x08};

    // ---- v1: manifest + one GLB model.
    const std::string v1_manifest = R"JSON({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"export_v1","title":"Export V1"},"content":{"models":[{"id":"m1","name":"M1","asset":"assets/models/m1.glb","position":[1,2,3],"rotation":[0,0,0,1],"scale":[1,1,1]}]}})JSON";
    const std::string pack1 = (out_dir / "nested" / "export_v1.inrealm").string();
    CHECK(writePackFile(pack1, v1_manifest, {{"assets/models/m1.glb", glb}}, err));
    {
        LocalScenePack parsed;
        CHECK(validatePackFile(pack1, parsed, err));
        CHECK(parsed.format_version == 1 && parsed.scene_id == "export_v1" && parsed.title == "Export V1");
        CHECK(parsed.assets.size() == 1 && parsed.assets[0].path == "assets/models/m1.glb");
        CHECK(parsed.assets[0].size == glb.size());
        // Round-trip: install the exported pack and verify the extracted bytes.
        LocalSceneEntry entry;
        bool replaced = true;
        CHECK(installPack(pack1, (lib_root / "written_lib").string(), entry, &replaced, err));
        CHECK(!replaced && entry.scene_id == "export_v1" && entry.asset_count == 1);
        CHECK(readFileBytes(fs::path(entry.directory) / "assets" / "models" / "m1.glb") == glb);
        CHECK(!fs::exists(pack1 + ".writing"));
    }

    // ---- v2: terrain heightmap only.
    const std::string v2_manifest = R"JSON({"format":"inrealm-scene-pack","formatVersion":2,"scene":{"id":"export_v2","title":"Export V2"},"terrain":{"heightmap":"terrain/heightmap.png","splatmap":"","sizeMeters":[128,128],"heightRangeMeters":[-4,28],"skirtDepthMeters":8}})JSON";
    const std::string pack2 = (out_dir / "export_v2.inrealm").string();
    CHECK(writePackFile(pack2, v2_manifest, {{"terrain/heightmap.png", png}}, err));
    {
        LocalScenePack parsed;
        CHECK(validatePackFile(pack2, parsed, err));
        CHECK(parsed.format_version == 2 && parsed.assets.size() == 1 && parsed.assets[0].path == "terrain/heightmap.png");
    }

    // ---- Overwriting an existing export (same path) must succeed and replace content.
    const std::string v1_manifest_b = R"JSON({"format":"inrealm-scene-pack","formatVersion":1,"scene":{"id":"export_v1","title":"Export V1 Revised"},"content":{"models":[{"id":"m1","name":"M1","asset":"assets/models/m1.glb"},{"id":"m2","name":"M2","asset":"assets/models/m2.glb"}]}})JSON";
    const std::vector<uint8_t> glb2 = glb;
    CHECK(writePackFile(pack1, v1_manifest_b, {{"assets/models/m1.glb", glb}, {"assets/models/m2.glb", glb2}}, err));
    {
        LocalScenePack parsed;
        CHECK(validatePackFile(pack1, parsed, err));
        CHECK(parsed.title == "Export V1 Revised" && parsed.assets.size() == 2);
    }

    // ---- Writer validation failures.
    const std::string bad_out = (out_dir / "bad.inrealm").string();
    CHECK(!writePackFile("", v1_manifest, {{"assets/models/m1.glb", glb}}, err));
    CHECK_ERR(err, "output path is empty");
    CHECK(!writePackFile(bad_out, "{not json", {{"assets/models/m1.glb", glb}}, err));
    CHECK(!writePackFile(bad_out, v1_manifest, {}, err));
    CHECK_ERR(err, "missing asset");
    CHECK(!writePackFile(bad_out, v1_manifest, {{"assets/models/m1.glb", glb}, {"assets/models/extra.glb", glb}}, err));
    CHECK_ERR(err, "does not reference");
    CHECK(!writePackFile(bad_out, v1_manifest, {{"assets/models/m1.glb", glb}, {"assets/models/m1.glb", glb}}, err));
    CHECK_ERR(err, "duplicate asset");
    CHECK(!writePackFile(bad_out, v1_manifest, {{"../escape.glb", glb}}, err));
    CHECK_ERR(err, "unsafe asset path");
    CHECK(!writePackFile(bad_out, v1_manifest, {{"assets/models/m1.glb", {1, 2, 3, 4}}}, err));
    CHECK(!writePackFile(bad_out, R"({"format":"wrong","formatVersion":1,"scene":{"id":"a","title":"b"},"content":{"models":[]}})", {}, err));
    CHECK(!writePackFile(bad_out, std::string(kMaxManifestBytes + 1, ' '), {}, err));
    CHECK_ERR(err, "1 MiB");
    CHECK(!fs::exists(bad_out));
    CHECK(!fs::exists(bad_out + ".writing"));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: %s <fixtures_dir> <temp_library_dir>\n", argv[0]);
        return 2;
    }
    const fs::path fix_dir(argv[1]);
    const fs::path lib_root(argv[2]);

    testSafePaths();
    testManifestParsing();
    testAssetValidation();
    testWaterJsonParsing();
    testFixtures(fix_dir);
    testInstallLifecycle(fix_dir, lib_root);
    testWritePack(lib_root);

    if (g_failures != 0) {
        std::printf("InRealm local scene pack tests FAILED: %d failures\n", g_failures);
        return 1;
    }
    std::printf("InRealm local scene pack unit tests OK\n");
    return 0;
}
