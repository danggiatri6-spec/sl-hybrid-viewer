#include "inrealm_sl_deployment_processor.h"
#include <unordered_map>

namespace hybridworld::scene_deployment {

SceneDeploymentProcessor::SceneDeploymentProcessor(ISlNativeHostBridge& bridge)
    : bridge_(bridge) {}

DeploymentReport SceneDeploymentProcessor::executeJob(
    const DeploymentJob& job,
    const std::array<float, 3>& region_anchor_pos
) {
    DeploymentReport report;
    report.deployment_id = job.deployment_id;

    // Stage 1: Download GLB from Cloud
    report.stage = DeploymentStage::Downloading;
    report.upload_progress = 0;
    report.deploy_progress = 10;
    bridge_.reportProgressToCloud(report);

    std::vector<uint8_t> glb_bytes;
    std::string err;
    if (!bridge_.downloadGlbBytes(job.glb_download_url, glb_bytes, err)) {
        report.stage = DeploymentStage::Failed;
        report.error_message = "GLB download failed: " + err;
        bridge_.reportProgressToCloud(report);
        return report;
    }

    // Stage 2: Verify SHA-256 & Parse GLB 2.0 Hierarchy
    report.stage = DeploymentStage::Parsing;
    report.deploy_progress = 25;
    bridge_.reportProgressToCloud(report);

    ParsedGlbScene parsed_scene;
    if (!GlbScenePlanner::parseGlb2(glb_bytes, job.expected_glb_sha256, parsed_scene, err)) {
        report.stage = DeploymentStage::Failed;
        report.error_message = "GLB validation/parse failed: " + err;
        bridge_.reportProgressToCloud(report);
        return report;
    }

    const auto plan = GlbScenePlanner::buildDeploymentPlan(parsed_scene, region_anchor_pos);

    // Stage 3: Upload PBR Materials (Metallic-Roughness -> SL PBR Material)
    report.stage = DeploymentStage::UploadingMaterials;
    report.deploy_progress = 40;
    bridge_.reportProgressToCloud(report);

    std::unordered_map<int, std::string> uploaded_materials;
    for (size_t i = 0; i < parsed_scene.materials.size(); ++i) {
        std::string mat_uuid;
        if (!bridge_.uploadSlPbrMaterial(glb_bytes, parsed_scene.materials[i], mat_uuid, err)) {
            report.stage = DeploymentStage::Failed;
            report.error_message = "PBR material upload failed (" + parsed_scene.materials[i].name + "): " + err;
            bridge_.reportProgressToCloud(report);
            return report;
        }
        uploaded_materials[static_cast<int>(i)] = mat_uuid;
    }

    // Stage 4: Upload SL Mesh Assets (deduplicated by geometry_hash)
    report.stage = DeploymentStage::UploadingMeshes;
    report.deploy_progress = 55;
    bridge_.reportProgressToCloud(report);

    std::unordered_map<std::string, std::string> uploaded_meshes_by_hash;
    for (size_t i = 0; i < plan.size(); ++i) {
        const auto& item = plan[i];
        if (item.mesh_index < 0) continue;

        if (!item.geometry_hash.empty() && uploaded_meshes_by_hash.count(item.geometry_hash) > 0) {
            continue; // Instanced mesh reuse
        }

        std::string mesh_uuid;
        if (!bridge_.uploadSlMeshAsset(glb_bytes, item.mesh_index, item.object_name, mesh_uuid, err)) {
            report.stage = DeploymentStage::Failed;
            report.error_message = "SL Mesh upload failed (" + item.object_name + "): " + err;
            bridge_.reportProgressToCloud(report);
            return report;
        }
        if (!item.geometry_hash.empty()) {
            uploaded_meshes_by_hash[item.geometry_hash] = mesh_uuid;
        }
        report.upload_progress = static_cast<int>(((i + 1) * 100) / std::max<size_t>(1, plan.size()));
        bridge_.reportProgressToCloud(report);
    }
    report.upload_progress = 100;

    // Stage 5 & 6: Rez SL Objects & Apply Transform + Material
    report.stage = DeploymentStage::CreatingObjects;
    report.deploy_progress = 75;
    bridge_.reportProgressToCloud(report);

    for (size_t i = 0; i < plan.size(); ++i) {
        const auto& item = plan[i];
        DeploymentNodeMapping mapping;
        mapping.source_node_id = item.source_node_id;
        mapping.transform = item.target_sl_transform;

        auto mesh_it = uploaded_meshes_by_hash.find(item.geometry_hash);
        if (mesh_it != uploaded_meshes_by_hash.end()) {
            mapping.mesh_asset_id = mesh_it->second;
        }
        auto mat_it = uploaded_materials.find(item.material_index);
        if (mat_it != uploaded_materials.end()) {
            mapping.material_asset_id = mat_it->second;
        }

        std::string sl_obj_uuid;
        if (!bridge_.rezSlObjectWithAssets(
                job.region_name,
                item.object_name,
                mapping.mesh_asset_id,
                mapping.material_asset_id,
                item.target_sl_transform,
                sl_obj_uuid,
                err)) {
            mapping.deployment_status = "failed";
            report.node_mappings.push_back(std::move(mapping));
            report.stage = DeploymentStage::Failed;
            report.error_message = "SL Object rez failed (" + item.object_name + "): " + err;
            bridge_.reportProgressToCloud(report);
            return report;
        }

        mapping.sl_object_id = sl_obj_uuid;
        mapping.deployment_status = "rezzed";
        report.node_mappings.push_back(std::move(mapping));
        report.sl_object_count = static_cast<int>(report.node_mappings.size());
        report.deploy_progress = 75 + static_cast<int>(((i + 1) * 20) / std::max<size_t>(1, plan.size()));
        bridge_.reportProgressToCloud(report);
    }

    // Stage 7: Completed
    report.stage = DeploymentStage::Completed;
    report.deploy_progress = 100;
    bridge_.reportProgressToCloud(report);
    return report;
}

} // namespace hybridworld::scene_deployment
