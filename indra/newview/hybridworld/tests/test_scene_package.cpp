#include "../hybridworld_scene_package.h"
#include "../hybridworld_scene.h"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace hybridworld;

static const char* validManifest = R"({
  "schema_version": 1,
  "scene_id": "starter_forest",
  "scene_version": "1.0.0",
  "scene_file": "scene/main.glb",
  "coordinate_system": "gltf_y_up",
  "collision_file": "collision/boxes.csv",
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
    assert(manifest.collision_file == "collision/boxes.csv");
    assert(manifest.coordinate_system == "gltf_y_up");
    assert(manifest.spawn.x == 1.0f && manifest.spawn.y == 2.0f && manifest.spawn.z == 3.0f);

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


static void testScenePackageLoadBindsCollision()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "hybridworld_scene_package_load_test";
    fs::remove_all(root);
    fs::create_directories(root / "scene");
    fs::create_directories(root / "collision");

    // Minimal GLB header is sufficient for the standalone scene loader's file validation.
    {
        std::ofstream glb(root / "scene" / "main.glb", std::ios::binary);
        const char header[12] = {'g','l','T','F', 2,0,0,0, 12,0,0,0};
        glb.write(header, sizeof(header));
    }
    std::ofstream(root / "collision" / "boxes.csv")
        << "-2,-2,0,2,2,0,0\\n"
        << "3,-1,0,4,1,2,0\\n";
    std::ofstream(root / "scene_manifest.json") << validManifest;

    HybridWorldScene scene;
    std::string error;
    assert(scene.loadScene((root / "scene_manifest.json").string(), true, error));
    assert(scene.isLoaded());
    assert(scene.getPackageColliders().size() == 2);
    assert(scene.hasPackageGroundZ());
    assert(scene.getPackageGroundZ() == 0.0f);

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
    testPackagePathContainment();
    testScenePackageLoadBindsCollision();
    std::cout << "ALL SCENE PACKAGE TESTS PASSED" << std::endl;
    return 0;
}
