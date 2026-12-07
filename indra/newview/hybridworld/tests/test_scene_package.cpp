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
  "scene_sha256": "54267b825b3110a5cdaba82e19d4a7a89a2fa1fc73f37efa0b56e496120e22f6",
  "coordinate_system": "gltf_y_up",
  "collision_file": "collision/boxes.csv",
  "collision_sha256": "19d95cdb701a5a350806d196695981dfecea51ed9025aac6bf865ba2f8695b68",
  "heightmap_file": "terrain/height.csv",
  "heightmap_sha256": "ef992d69142e05d7a32b0af9ba7a0769e6a68ccb12a82023d6e8521af8caf355",
  "spawn_x": 1.0,
  "spawn_y": 2.0,
  "spawn_z": 3.0,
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
    std::string unknown = validManifest;
    unknown.insert(unknown.rfind('}'), ",\\\"unexpected_field\\\": true");
    assert(!parseScenePackageManifest(unknown, manifest, error));

    const std::string traversal = R"({"schema_version":1,"scene_id":"x","scene_version":"1","scene_file":"../escape.glb","coordinate_system":"sl_z_up","spawn_x":0,"spawn_y":0,"spawn_z":0,"ground_z":0,"license":"owned","source":"test"})";
    assert(!parseScenePackageManifest(traversal, manifest, error));

    const std::string duplicate = R"({"schema_version":1,"scene_id":"x","scene_id":"y","scene_version":"1","scene_file":"scene.glb","coordinate_system":"sl_z_up","spawn_x":0,"spawn_y":0,"spawn_z":0,"ground_z":0,"license":"owned","source":"test"})";
    assert(!parseScenePackageManifest(duplicate, manifest, error));

    const std::string unsupported = R"({"schema_version":2,"scene_id":"x","scene_version":"1","scene_file":"scene.glb","coordinate_system":"sl_z_up","spawn_x":0,"spawn_y":0,"spawn_z":0,"ground_z":0,"license":"owned","source":"test"})";
    assert(!parseScenePackageManifest(unsupported, manifest, error));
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

static void testScenePackageLoadBindsCollision()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "hybridworld_scene_package_load_test";
    fs::remove_all(root);
    fs::create_directories(root / "scene");
    fs::create_directories(root / "collision");
    fs::create_directories(root / "terrain");

    // Minimal GLB header is sufficient for the standalone scene loader's file validation.
    {
        std::ofstream glb(root / "scene" / "main.glb", std::ios::binary);
        const char header[12] = {'g','l','T','F', 2,0,0,0, 12,0,0,0};
        glb.write(header, sizeof(header));
    }
    std::ofstream(root / "collision" / "boxes.csv")
        << "-2,-2,0,2,2,0,0\n"
        << "3,-1,0,4,1,2,0\n";
    std::ofstream(root / "terrain" / "height.csv") << "2,2,0,0,1\n0,1\n2,3\n";
    std::ofstream(root / "scene_manifest.json") << validManifest;

    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene((root / "scene_manifest.json").string(), true, error));
    assert(scene.isLoaded());
    assert(scene.getPackageColliders().size() == 2);
    assert(scene.hasPackageGroundZ());
    assert(scene.getPackageGroundZ() == 0.0f);
    assert(scene.getPackageSpawn().x == 1.0f);
    assert(scene.hasPackageHeightField());
    assert(scene.getPackageHeightField().samples.size() == 4);

    scene.unloadScene();
    assert(!scene.isLoaded());
    assert(scene.getPackageColliders().empty());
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
    testPackagePathContainment();
    testScenePackageLoadBindsCollision();
    std::cout << "ALL SCENE PACKAGE TESTS PASSED" << std::endl;
    return 0;
}
