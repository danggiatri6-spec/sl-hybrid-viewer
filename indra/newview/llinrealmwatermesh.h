/**
 * @file llinrealmwatermesh.h
 * @brief CPU-side mesh generation for InRealm water surfaces.
 */
#ifndef LL_INREALM_WATER_MESH_H
#define LL_INREALM_WATER_MESH_H

#include "llinrealmterrainquery.h"
#include <cstdint>
#include <vector>

namespace InRealm
{
    struct WaterMeshVertex
    {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        double u = 0.0;
        double v = 0.0;
    };

    struct WaterSurfaceMesh
    {
        std::string body_id;
        WaterBodyType body_type = WaterBodyType::Lake;
        std::uint64_t body_version = 0;
        std::vector<WaterMeshVertex> vertices;
        std::vector<std::uint32_t> indices;

        bool empty() const { return vertices.empty() || indices.empty(); }
        void clear()
        {
            vertices.clear();
            indices.clear();
            body_id.clear();
        }
    };

    struct WaterMeshBuildOptions
    {
        std::uint32_t ellipse_segments = 96;
        double ocean_center_x = 0.0;
        double ocean_center_y = 0.0;
        double ocean_half_extent = 512.0;
    };

    // Generates a triangulated surface in the canonical InRealm X/Y/Z frame.
    // Ocean is a camera/region-centered finite patch; the caller should rebuild
    // it when the scene camera moves beyond the patch margin.
    bool buildWaterSurfaceMesh(
        const WaterBodyDefinition& body,
        WaterSurfaceMesh& out_mesh,
        const WaterMeshBuildOptions& options,
        std::string& error);

    bool buildWaterSurfaceMeshes(
        const WaterBodyRegistry& registry,
        std::vector<WaterSurfaceMesh>& out_meshes,
        const WaterMeshBuildOptions& options,
        std::string& error);
}

#endif
