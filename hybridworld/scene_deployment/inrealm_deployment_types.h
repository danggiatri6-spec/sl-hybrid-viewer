#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld::scene_deployment {

enum class DeploymentStage {
    Queued,
    Downloading,
    Parsing,
    UploadingMeshes,
    UploadingMaterials,
    CreatingObjects,
    ApplyingTransforms,
    Completed,
    Failed
};

enum class NodeDeployStrategy {
    IndividualObject,   // Interactive, named, or animated node -> standalone SL Object
    MergedStaticGroup,  // Small static geometry sharing material/parent -> merged SL Linkset/Mesh
    InstancedReuse,     // Repeated mesh/material signature -> reuse uploaded mesh_asset_id
    SplitByLimit        // Exceeds SL 65,536 vertices / 8 materials / 64m scale -> split into sub-objects
};

struct NodeTransform {
    std::array<float, 3> position{0.0f, 0.0f, 0.0f};
    std::array<float, 4> rotation{0.0f, 0.0f, 0.0f, 1.0f}; // quaternion [x, y, z, w]
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
};

struct PbrMaterialSpec {
    std::string material_id;
    std::string name;
    std::array<float, 4> base_color_factor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallic_factor{0.0f};
    float roughness_factor{1.0f};
    std::array<float, 3> emissive_factor{0.0f, 0.0f, 0.0f};
    std::string alpha_mode{"OPAQUE"}; // OPAQUE | MASK | BLEND
    float alpha_cutoff{0.5f};
    bool double_sided{false};

    // Embedded image indices inside GLB (-1 if factor-only)
    int base_color_texture_index{-1};
    int metallic_roughness_texture_index{-1};
    int normal_texture_index{-1};
    int emissive_texture_index{-1};

    std::vector<std::string> unsupported_warnings;
};

struct GlbSceneNodeSpec {
    std::string source_node_id;
    std::string name;
    int mesh_index{-1};
    int material_index{-1};
    uint32_t vertex_count{0};
    uint32_t triangle_count{0};
    uint32_t primitive_count{0};
    bool has_animation{false};
    NodeTransform world_transform;
    std::string geometry_hash; // SHA-256 of mesh accessor data for instancing reuse
};

struct PlannedSlObject {
    std::string source_node_id;
    std::string object_name;
    NodeDeployStrategy strategy{NodeDeployStrategy::IndividualObject};
    int mesh_index{-1};
    int material_index{-1};
    std::string geometry_hash;
    NodeTransform target_sl_transform;
    bool reuse_existing_mesh{false};
};

struct DeploymentNodeMapping {
    std::string source_node_id;
    std::string mesh_asset_id;
    std::string material_asset_id;
    std::string sl_object_id;
    NodeTransform transform;
    std::string deployment_status{"pending"};
};

struct DeploymentJob {
    std::string deployment_id;
    std::string scene_id;
    int revision_number{0};
    std::string region_name;
    std::string region_corner;
    std::string glb_download_url;
    std::string expected_glb_sha256;
};

struct DeploymentReport {
    std::string deployment_id;
    DeploymentStage stage{DeploymentStage::Queued};
    int upload_progress{0};
    int deploy_progress{0};
    int sl_object_count{0};
    std::vector<DeploymentNodeMapping> node_mappings;
    std::string error_message;
};

} // namespace hybridworld::scene_deployment
