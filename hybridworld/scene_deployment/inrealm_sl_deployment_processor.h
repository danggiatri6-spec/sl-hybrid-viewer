#pragma once

#include "inrealm_deployment_types.h"
#include "inrealm_glb_scene_planner.h"
#include <functional>
#include <string>
#include <vector>

namespace hybridworld::scene_deployment {

// Abstract interface implemented by SL Hybrid Viewer C++ host (wraps LLGLTFLoader,
// LLMeshRepository::uploadModel, LLGLTFMaterialList / LLAssetStorage, and LLMessageSystem RezObject).
class ISlNativeHostBridge {
public:
    virtual ~ISlNativeHostBridge() = default;

    // Downloads GLB bytes from Cloud signed delivery URL
    virtual bool downloadGlbBytes(
        const std::string& url,
        std::vector<uint8_t>& out_bytes,
        std::string& out_error
    ) = 0;

    // Uploads parsed mesh into SL Mesh Asset service & creates Inventory Item; returns SL Mesh Asset UUID
    virtual bool uploadSlMeshAsset(
        const std::vector<uint8_t>& glb_bytes,
        int mesh_index,
        const std::string& mesh_name,
        std::string& out_mesh_asset_uuid,
        std::string& out_error
    ) = 0;

    // Uploads or creates native SL PBR Material asset (LLGLTFMaterial); returns SL Material Asset UUID
    virtual bool uploadSlPbrMaterial(
        const std::vector<uint8_t>& glb_bytes,
        const PbrMaterialSpec& material_spec,
        std::string& out_material_asset_uuid,
        std::string& out_error
    ) = 0;

    // Rezzes SL Object in target region, applies Mesh + PBR Material + Transform; returns SL Object UUID
    virtual bool rezSlObjectWithAssets(
        const std::string& region_name,
        const std::string& object_name,
        const std::string& mesh_asset_uuid,
        const std::string& material_asset_uuid,
        const NodeTransform& sl_transform,
        std::string& out_sl_object_uuid,
        std::string& out_error
    ) = 0;

    // Reports real-time deployment stage & node mappings back to Cloud API
    virtual void reportProgressToCloud(const DeploymentReport& report) = 0;
};

class SceneDeploymentProcessor {
public:
    explicit SceneDeploymentProcessor(ISlNativeHostBridge& bridge);

    // Executes the end-to-end deployment pipeline for a claimed Cloud deployment job
    DeploymentReport executeJob(
        const DeploymentJob& job,
        const std::array<float, 3>& region_anchor_pos
    );

private:
    ISlNativeHostBridge& bridge_;
};

} // namespace hybridworld::scene_deployment
