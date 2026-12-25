#include "../hybridworld_scene_package.h"
#include "../hybridworld_scene.h"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace hybridworld;

static const char* validManifest = R"({
  "schema_version": 1,
  "scene_id": "starter_forest",
  "scene_version": "1.0.0",
  "scene_file": "scene/main.glb",
  "scene_sha256": "d52ea15ab28b6a8dbc5a7623dd23c044eaa0f6460322c22030cc6b976e365637",
  "coordinate_system": "gltf_y_up",
  "collision_file": "collision/boxes.csv",
  "collision_sha256": "19d95cdb701a5a350806d196695981dfecea51ed9025aac6bf865ba2f8695b68",
  "heightmap_file": "terrain/height.csv",
  "heightmap_sha256": "ef992d69142e05d7a32b0af9ba7a0769e6a68ccb12a82023d6e8521af8caf355",
  "spawn_x": 1.0,
  "spawn_y": 2.0,
  "spawn_z": 3.0,
  "spawn_yaw": 1.25,
  "ground_z": 0.0,
  "license": "CC0-1.0",
  "source": "InRealm test scene"
})";

static void testManifestValidation()
{
    HybridWorldScenePackageManifest manifest;
    std::string error;
    assert(parseScenePackageManifest(validManifest, manifest, error));
    assert(manifest.scene_id == "starter_forest");
    assert(manifest.scene_file == "scene/main.glb");
    assert(manifest.scene_sha256.size() == 64);
    assert(manifest.collision_file == "collision/boxes.csv");
    assert(manifest.coordinate_system == "gltf_y_up");
    assert(manifest.spawn.x == 1.0f && manifest.spawn.y == 2.0f && manifest.spawn.z == 3.0f);
    assert(std::abs(manifest.spawn_yaw - 1.25f) < 0.0001f);

    std::string legacy_manifest = validManifest;
    const size_t yaw_field = legacy_manifest.find("  \"spawn_yaw\": 1.25,\n");
    assert(yaw_field != std::string::npos);
    legacy_manifest.erase(yaw_field, std::string("  \"spawn_yaw\": 1.25,\n").size());
    assert(parseScenePackageManifest(legacy_manifest, manifest, error));
    assert(manifest.spawn_yaw == 0.0f);

    std::string invalid_yaw = validManifest;
    invalid_yaw.replace(invalid_yaw.find("\"spawn_yaw\": 1.25"),
                         std::string("\"spawn_yaw\": 1.25").size(),
                         "\"spawn_yaw\": 7.0");
    assert(!parseScenePackageManifest(invalid_yaw, manifest, error));

    std::string unknown = validManifest;
    unknown.insert(unknown.rfind('}'), ",\"unexpected_field\": true");
    assert(!parseScenePackageManifest(unknown, manifest, error));

    std::string traversal = validManifest;
    traversal.replace(traversal.find("scene/main.glb"), std::string("scene/main.glb").size(), "../escape.glb");
    assert(!parseScenePackageManifest(traversal, manifest, error));

    std::string duplicate = validManifest;
    duplicate.insert(duplicate.find("\n  \"scene_version\""), "\n  \"scene_id\": \"duplicate\",");
    assert(!parseScenePackageManifest(duplicate, manifest, error));

    std::string unsupported = validManifest;
    unsupported.replace(unsupported.find("\"schema_version\": 1"), std::string("\"schema_version\": 1").size(), "\"schema_version\": 2");
    assert(!parseScenePackageManifest(unsupported, manifest, error));

    std::string with_water = validManifest;
    with_water.insert(with_water.find("  \\"spawn_x\\""),
        "  \\"water_file\\": \\"water/water.json\\",\\n"
        "  \\"water_sha256\\": \\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\\",\\n");
    assert(parseScenePackageManifest(with_water, manifest, error));
    assert(manifest.water_file == "water/water.json");
    assert(manifest.water_sha256.size() == 64);

    std::string water_without_hash = validManifest;
    water_without_hash.insert(water_without_hash.find("  \\"spawn_x\\""),
        "  \\"water_file\\": \\"water/water.json\\",\\n");
    assert(!parseScenePackageManifest(water_without_hash, manifest, error));

    std::string water_traversal = with_water;
    water_traversal.replace(water_traversal.find("water/water.json"),
        std::string("water/water.json").size(), "../water.json");
    assert(!parseScenePackageManifest(water_traversal, manifest, error));
}

static void testCollisionCsvValidation()
{
    std::vector<AABBCollider> colliders;
    std::string error;
    assert(parseSceneCollisionCsv("# min/max bounds and ramp flag\n-2,-2,0,2,2,0,0\n3,-1,0,4,1,2,0\n", colliders, error));
    assert(colliders.size() == 2);
    assert(!colliders[0].is_ramp);
    assert(!colliders[1].is_ramp);

    assert(!parseSceneCollisionCsv("0,0,0,0,1,1,0\n", colliders, error));
    assert(!parseSceneCollisionCsv("0,0,0,1,1,1,2\n", colliders, error));
    assert(!parseSceneCollisionCsv("0,0,nan,1,1,1,0\n", colliders, error));
}



static void testHeightmapCsvAndSha256()
{
    HeightField field;
    std::string error;
    assert(parseSceneHeightmapCsv("2,2,0,0,1\n0,1\n2,3\n", field, error));
    assert(field.width == 2 && field.height == 2);
    assert(field.samples.size() == 4);
    assert(field.samples[0] == 0.0f && field.samples[3] == 3.0f);
    assert(!parseSceneHeightmapCsv("2,2,0,0,1\n0,1\n2\n", field, error));
    assert(!parseSceneHeightmapCsv("1,2,0,0,1\n0,1\n", field, error));

    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / "hybridworld_sha256_test.txt";
    std::ofstream(file, std::ios::binary) << "abc";
    assert(verifyScenePackageFileSha256(file.string(),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", error));
    assert(!verifyScenePackageFileSha256(file.string(), std::string(64, '0'), error));
    fs::remove(file);
}


static void testControllerWalksOnHeightField()
{
    HybridWorldCharacterController controller;
    HeightField field;
    field.width = 2;
    field.height = 2;
    field.origin_x = 0.0f;
    field.origin_y = 0.0f;
    field.cell_size = 1.0f;
    field.samples = {0.0f, 1.0f, 2.0f, 3.0f};
    controller.setGroundZ(0.0f);
    controller.setHeightField(field);
    controller.reset({0.5f, 0.5f, 1.0f});
    controller.step(0.016f, MovementInputState{});
    assert(std::abs(controller.getPosition().z - 1.5f) < 0.0001f);
    assert(controller.isGrounded());
}


static void testControllerBlocksHeightfieldCliffs()
{
    HybridWorldCharacterController controller;
    HeightField field;
    field.width = 2;
    field.height = 2;
    field.origin_x = 0.0f;
    field.origin_y = 0.0f;
    field.cell_size = 1.0f;
    field.samples = {0.0f, 3.0f, 0.0f, 3.0f};
    controller.setGroundZ(0.0f);
    controller.setHeightField(field);
    controller.reset({0.2f, 0.5f, 0.6f});
    MovementInputState input;
    input.forward = true;
    controller.step(0.1f, input);
    assert(std::abs(controller.getPosition().x - 0.2f) < 0.0001f);
}

static void testScenePackageLoadBindsCollision()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "hybridworld_scene_package_load_test";
    fs::remove_all(root);
    fs::create_directories(root / "scene");
    fs::create_directories(root / "collision");
    fs::create_directories(root / "terrain");

    // Minimal valid GLB v2 JSON-only asset for the standalone scene loader.
    {
        std::ofstream glb(root / "scene" / "main.glb", std::ios::binary);
        const std::string json = "{\"asset\":{\"version\":\"2.0\"}} ";
        const auto write_u32 = [&glb](uint32_t value) {
            const char bytes[4] = {
                static_cast<char>(value & 0xff), static_cast<char>((value >> 8) & 0xff),
                static_cast<char>((value >> 16) & 0xff), static_cast<char>((value >> 24) & 0xff)
            };
            glb.write(bytes, sizeof(bytes));
        };
        glb.write("glTF", 4);
        write_u32(2);
        write_u32(static_cast<uint32_t>(12 + 8 + json.size()));
        write_u32(static_cast<uint32_t>(json.size()));
        write_u32(0x4E4F534A);
        glb.write(json.data(), static_cast<std::streamsize>(json.size()));
    }
    std::ofstream(root / "collision" / "boxes.csv")
        << "-2,-2,0,2,2,0,0\n"
        << "3,-1,0,4,1,2,0\n";
    std::ofstream(root / "terrain" / "height.csv") << "2,2,0,0,1\n0,1\n2,3\n";
    std::ofstream(root / "scene_manifest.json") << validManifest << "\n";

    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene((root / "scene_manifest.json").string(), true, error));
    assert(scene.isLoaded());
    assert(scene.getPackageColliders().size() == 2);
    assert(scene.hasPackageGroundZ());
    assert(scene.getPackageGroundZ() == 0.0f);
    assert(scene.getPackageSpawn().x == 1.0f);
    assert(std::abs(scene.getPackageSpawnYaw() - 1.25f) < 0.0001f);
    assert(scene.hasPackageHeightField());
    assert(scene.getPackageHeightField().samples.size() == 4);

    scene.unloadScene();
    assert(!scene.isLoaded());
    assert(scene.getPackageColliders().empty());
    assert(scene.getPackageSpawnYaw() == 0.0f);

    const std::string external_json = "{\"asset\":{\"version\":\"2.0\"},\"images\":[{\"uri\":\"../../outside.png\"}]}  ";
    {
        std::ofstream glb(root / "scene" / "external.glb", std::ios::binary);
        const auto write_u32 = [&glb](uint32_t value) {
            const char bytes[4] = {
                static_cast<char>(value & 0xff), static_cast<char>((value >> 8) & 0xff),
                static_cast<char>((value >> 16) & 0xff), static_cast<char>((value >> 24) & 0xff)
            };
            glb.write(bytes, sizeof(bytes));
        };
        glb.write("glTF", 4);
        write_u32(2);
        write_u32(static_cast<uint32_t>(12 + 8 + external_json.size()));
        write_u32(static_cast<uint32_t>(external_json.size()));
        write_u32(0x4E4F534A);
        glb.write(external_json.data(), static_cast<std::streamsize>(external_json.size()));
    }
    std::string external_manifest = validManifest;
    external_manifest.replace(external_manifest.find("scene/main.glb"), std::string("scene/main.glb").size(), "scene/external.glb");
    external_manifest.replace(external_manifest.find("d52ea15ab28b6a8dbc5a7623dd23c044eaa0f6460322c22030cc6b976e365637"),
                              64, "da9ae5df09fd1b2eb89c0e6714f0206e64fa68a86784e0d304f9631d3973bdcb");
    std::ofstream(root / "scene_manifest.json") << external_manifest;
    assert(!scene.loadScene((root / "scene_manifest.json").string(), true, error));
    assert(!scene.isLoaded());
    assert(error.find("external") != std::string::npos || error.find("embed") != std::string::npos);
    fs::remove_all(root);
}

static void testPackagePathContainment()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "hybridworld_scene_package_test";
    fs::remove_all(root);
    fs::create_directories(root / "scene");
    std::ofstream(root / "scene" / "main.glb", std::ios::binary).put('x');

    std::string resolved, error;
    assert(resolveScenePackagePath(root.string(), "scene/main.glb", resolved, error));
    assert(!resolveScenePackagePath(root.string(), "../outside.glb", resolved, error));
    assert(!resolveScenePackagePath(root.string(), "missing.glb", resolved, error));
    fs::remove_all(root);
}

int main()
{
    testManifestValidation();
    testCollisionCsvValidation();
    testHeightmapCsvAndSha256();
    testControllerWalksOnHeightField();
    testControllerBlocksHeightfieldCliffs();
    testPackagePathContainment();
    testScenePackageLoadBindsCollision();
    std::cout << "ALL SCENE PACKAGE TESTS PASSED" << std::endl;
    return 0;
}
