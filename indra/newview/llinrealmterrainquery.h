/**
 * @file llinrealmterrainquery.h
 * @brief Scene-local terrain samples and terrain-derived InRealm water depth.
 *
 * InRealm coordinates are independent of SL region coordinates. This small
 * value/query layer deliberately has no dependency on LLWorld or LLViewerRegion.
 */

#ifndef LL_INREALM_TERRAIN_QUERY_H
#define LL_INREALM_TERRAIN_QUERY_H

#include <cmath>
#include <cstdint>

namespace InRealm
{
    struct TerrainSample
    {
        bool available = false;
        double elevation = 0.0;
        std::uint64_t version = 0;

        static TerrainSample unavailable()
        {
            return TerrainSample{};
        }

        static TerrainSample loaded(double elevation_z, std::uint64_t terrain_version)
        {
            TerrainSample sample;
            if (std::isfinite(elevation_z))
            {
                sample.available = true;
                sample.elevation = elevation_z;
                sample.version = terrain_version;
            }
            return sample;
        }

        bool isUsable() const
        {
            return available && std::isfinite(elevation);
        }
    };

    // Implemented by an InRealm scene/chunk adapter. Coordinates are
    // scene-local metres; implementations must return unavailable for chunks
    // that are not loaded rather than inventing a fallback elevation.
    class TerrainProvider
    {
    public:
        virtual ~TerrainProvider() = default;
        virtual TerrainSample sampleAt(double scene_x, double scene_y) const = 0;
    };

    enum class WaterDepthStatus
    {
        OutsideBoundary,
        TerrainUnavailable,
        AboveSurface,
        Submerged
    };

    struct WaterDepthResult
    {
        WaterDepthStatus status = WaterDepthStatus::TerrainUnavailable;
        double depth = 0.0;
        std::uint64_t terrain_version = 0;

        bool isSubmerged() const
        {
            return status == WaterDepthStatus::Submerged;
        }

        bool isKnown() const
        {
            return status != WaterDepthStatus::TerrainUnavailable;
        }
    };

    inline WaterDepthResult queryWaterDepth(
        bool inside_water_boundary,
        double water_surface_z,
        const TerrainProvider& terrain_provider,
        double scene_x,
        double scene_y)
    {
        if (!inside_water_boundary)
        {
            WaterDepthResult result;
            result.status = WaterDepthStatus::OutsideBoundary;
            return result;
        }

        return queryWaterDepth(
            true, water_surface_z, terrain_provider.sampleAt(scene_x, scene_y));
    }

    // The caller supplies the result of the water body's horizontal-boundary
    // test. Water depth is always derived from the shared terrain sample;
    // there is intentionally no authored max-depth field.
    inline WaterDepthResult queryWaterDepth(
        bool inside_water_boundary,
        double water_surface_z,
        const TerrainSample& terrain)
    {
        WaterDepthResult result;

        if (!inside_water_boundary)
        {
            result.status = WaterDepthStatus::OutsideBoundary;
            return result;
        }

        if (!std::isfinite(water_surface_z) || !terrain.isUsable())
        {
            result.status = WaterDepthStatus::TerrainUnavailable;
            return result;
        }

        result.terrain_version = terrain.version;
        const double derived_depth = water_surface_z - terrain.elevation;
        if (derived_depth <= 0.0)
        {
            result.status = WaterDepthStatus::AboveSurface;
            result.depth = 0.0;
            return result;
        }

        result.status = WaterDepthStatus::Submerged;
        result.depth = derived_depth;
        return result;
    }
}

#endif // LL_INREALM_TERRAIN_QUERY_H
