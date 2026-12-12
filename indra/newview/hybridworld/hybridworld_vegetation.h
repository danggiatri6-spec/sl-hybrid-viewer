#pragma once

#include "hybridworld_types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld
{

// CPU-side, renderer-independent vegetation description. Coordinates are
// InRealm scene-local, right-handed, Z-up. One generated plant is deterministic
// for a given species definition and seed.
enum class PlantGeneratorType : uint8_t
{
    Palm = 0,
    RecursiveBranching = 1
};

struct PlantRange
{
    float min = 1.0f;
    float max = 1.0f;
};

struct PlantSpeciesDefinition
{
    uint32_t schema_version = 1;
    std::string species_id;
    PlantGeneratorType generator = PlantGeneratorType::RecursiveBranching;

    // Shared dimensions and structural controls.
    PlantRange height{8.0f, 10.0f};
    float trunk_radius = 0.22f;
    float trunk_taper = 0.72f;
    float trunk_curve = 0.025f;
    float branch_length = 2.5f;
    float branch_droop = 0.18f;
    float branch_twist = 2.39996323f; // golden angle, radians
    float branch_scale_step = 0.68f;
    float branch_taper = 0.72f;
    float branch_noise = 0.12f;
    uint8_t branch_count = 5;
    uint8_t recursion_depth = 3;

    // Palm-specific crown controls.
    uint8_t frond_count = 12;
    uint8_t frond_leaflet_pairs = 18;
    float frond_length = 5.5f;
    float frond_drop = 0.42f;
    float frond_curl = 0.18f;
    float leaflet_width = 0.12f;

    // Foliage representation. Texture/material keys are resolved by the asset layer.
    std::string bark_material;
    std::string leaf_material;
    std::string billboard_asset;
    float foliage_density = 1.0f;

    // Wind response is consumed by a later GPU deformation stage.
    float wind_trunk_stiffness = 0.75f;
    float wind_branch_stiffness = 0.42f;
    float wind_leaf_stiffness = 0.18f;
};

struct PlantBranchSegment
{
    HWVec3 start;
    HWVec3 end;
    float start_radius = 0.05f;
    float end_radius = 0.03f;
    uint8_t generation = 0;
};

struct PlantFoliageCard
{
    HWVec3 center;
    HWVec3 direction{0.0f, 1.0f, 0.0f};
    float length = 1.0f;
    float width = 0.25f;
    float roll = 0.0f;
    uint8_t generation = 0;
};

struct GeneratedPlant
{
    std::string species_id;
    uint64_t seed = 0;
    std::vector<PlantBranchSegment> branches;
    std::vector<PlantFoliageCard> foliage;
    HWVec3 bounds_min;
    HWVec3 bounds_max;
};

// Packed CPU mesh payload. The renderer uploads this once per generated plant
// (or merges many plants into a species batch); wind_weight is consumed by a
// later vertex shader and does not require per-frame CPU regeneration.
struct PlantRenderVertex
{
    HWVec3 position;
    HWVec3 normal;
    float u = 0.0f;
    float v = 0.0f;
    float wind_weight = 0.0f;
};

struct PlantRenderMesh
{
    std::vector<PlantRenderVertex> vertices;
    std::vector<uint32_t> indices;
    uint32_t branch_index_count = 0;
    HWVec3 bounds_min;
    HWVec3 bounds_max;
};

bool buildPlantRenderMesh(const GeneratedPlant& plant,
                          PlantRenderMesh& out_mesh,
                          std::string& out_error);

bool validatePlantSpeciesDefinition(const PlantSpeciesDefinition& species,
                                    std::string& out_error);

bool generatePlant(const PlantSpeciesDefinition& species,
                   uint64_t seed,
                   GeneratedPlant& out_plant,
                   std::string& out_error);

} // namespace hybridworld
