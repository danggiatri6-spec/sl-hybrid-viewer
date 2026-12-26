/**
 * @file llinrealmterrainquery.h
 * @brief Scene-local InRealm terrain samples and derived water depth
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer integration for the Second Life Viewer.
 * Copyright (C) 2026, InRealm contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 * $/LicenseInfo$
 */
#ifndef LL_INREALM_TERRAIN_QUERY_H
#define LL_INREALM_TERRAIN_QUERY_H

#include <cmath>
#include <cstdint>
#include <algorithm>
#include <map>
#include <mutex>
#include <limits>
#include <utility>
#include <vector>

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

    // Wire-neutral representation of the InRealm terrain chunk API payload.
    struct TerrainChunkData
    {
        std::int32_t chunk_x = 0;
        std::int32_t chunk_y = 0;
        std::uint32_t samples_per_side = 0;
        double chunk_world_size = 0.0;
        double sample_spacing = 0.0;
        std::vector<double> elevations;
        std::uint64_t version = 0;
    };

    // CPU-side heightfield provider for InRealm scene terrain chunks.
    // Each chunk contains a regular square grid including its shared edges.
    // Chunk coordinates are integer tile coordinates; scene XY is in metres.
    class HeightfieldTerrainProvider final : public TerrainProvider
    {
    public:
        bool loadChunk(const TerrainChunkData& chunk)
        {
            const double tolerance = std::max(1.0, mChunkWorldSize) * 1.0e-6;
            if (!std::isfinite(chunk.chunk_world_size) ||
                std::abs(chunk.chunk_world_size - mChunkWorldSize) > tolerance)
            {
                return false;
            }
            return loadChunk(
                chunk.chunk_x,
                chunk.chunk_y,
                chunk.samples_per_side,
                chunk.sample_spacing,
                chunk.elevations,
                chunk.version);
        }

        explicit HeightfieldTerrainProvider(double chunk_world_size)
            : mChunkWorldSize(chunk_world_size)
        {
        }

        bool loadChunk(
            std::int32_t chunk_x,
            std::int32_t chunk_y,
            std::uint32_t samples_per_side,
            double sample_spacing,
            const std::vector<double>& elevations,
            std::uint64_t terrain_version)
        {
            if (!std::isfinite(mChunkWorldSize) || mChunkWorldSize <= 0.0 ||
                samples_per_side < 2 || !std::isfinite(sample_spacing) ||
                sample_spacing <= 0.0)
            {
                return false;
            }

            const std::size_t expected_count =
                static_cast<std::size_t>(samples_per_side) * samples_per_side;
            if (elevations.size() != expected_count ||
                !std::all_of(elevations.begin(), elevations.end(),
                    [](double value) { return std::isfinite(value); }))
            {
                return false;
            }

            const double span = (samples_per_side - 1) * sample_spacing;
            const double tolerance = std::max(1.0, mChunkWorldSize) * 1.0e-6;
            if (std::abs(span - mChunkWorldSize) > tolerance)
            {
                return false;
            }

            Chunk chunk;
            chunk.samples_per_side = samples_per_side;
            chunk.sample_spacing = sample_spacing;
            chunk.elevations = elevations;
            chunk.version = terrain_version;
            std::lock_guard<std::mutex> lock(mMutex);
            const auto key = std::make_pair(chunk_x, chunk_y);
            const auto current = mChunks.find(key);
            // Out-of-order chunk responses must never roll terrain back.
            if (current != mChunks.end() && terrain_version <= current->second.version)
            {
                return false;
            }
            mChunks[key] = std::move(chunk);
            return true;
        }

        bool unloadChunk(std::int32_t chunk_x, std::int32_t chunk_y)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            return mChunks.erase(std::make_pair(chunk_x, chunk_y)) != 0;
        }

        TerrainSample sampleAt(double scene_x, double scene_y) const override
        {
            if (!std::isfinite(scene_x) || !std::isfinite(scene_y) ||
                !std::isfinite(mChunkWorldSize) || mChunkWorldSize <= 0.0)
            {
                return TerrainSample::unavailable();
            }

            const double tile_x = std::floor(scene_x / mChunkWorldSize);
            const double tile_y = std::floor(scene_y / mChunkWorldSize);
            if (tile_x < std::numeric_limits<std::int32_t>::min() ||
                tile_x > std::numeric_limits<std::int32_t>::max() ||
                tile_y < std::numeric_limits<std::int32_t>::min() ||
                tile_y > std::numeric_limits<std::int32_t>::max())
            {
                return TerrainSample::unavailable();
            }

            std::lock_guard<std::mutex> lock(mMutex);
            const auto found = mChunks.find(std::make_pair(
                static_cast<std::int32_t>(tile_x),
                static_cast<std::int32_t>(tile_y)));
            if (found == mChunks.end())
            {
                return TerrainSample::unavailable();
            }

            const Chunk& chunk = found->second;
            const double local_x = scene_x - tile_x * mChunkWorldSize;
            const double local_y = scene_y - tile_y * mChunkWorldSize;
            double grid_x = local_x / chunk.sample_spacing;
            double grid_y = local_y / chunk.sample_spacing;

            const double max_index = chunk.samples_per_side - 1;
            const double epsilon = 1.0e-8;
            if (grid_x < -epsilon || grid_y < -epsilon ||
                grid_x > max_index + epsilon || grid_y > max_index + epsilon)
            {
                return TerrainSample::unavailable();
            }

            grid_x = std::max(0.0, std::min(grid_x, max_index));
            grid_y = std::max(0.0, std::min(grid_y, max_index));

            const std::uint32_t x0 = std::min(
                static_cast<std::uint32_t>(std::floor(grid_x)),
                chunk.samples_per_side - 2);
            const std::uint32_t y0 = std::min(
                static_cast<std::uint32_t>(std::floor(grid_y)),
                chunk.samples_per_side - 2);
            const double tx = grid_x - x0;
            const double ty = grid_y - y0;
            const std::uint32_t x1 = x0 + 1;
            const std::uint32_t y1 = y0 + 1;

            const auto at = [&chunk](std::uint32_t x, std::uint32_t y)
            {
                return chunk.elevations[
                    static_cast<std::size_t>(y) * chunk.samples_per_side + x];
            };

            const double h00 = at(x0, y0);
            const double h10 = at(x1, y0);
            const double h01 = at(x0, y1);
            const double h11 = at(x1, y1);
            const double lower = h00 + (h10 - h00) * tx;
            const double upper = h01 + (h11 - h01) * tx;
            return TerrainSample::loaded(
                lower + (upper - lower) * ty, chunk.version);
        }

    private:
        struct Chunk
        {
            std::uint32_t samples_per_side = 0;
            double sample_spacing = 0.0;
            std::vector<double> elevations;
            std::uint64_t version = 0;
        };

        double mChunkWorldSize;
        mutable std::mutex mMutex;
        std::map<std::pair<std::int32_t, std::int32_t>, Chunk> mChunks;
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

}

#endif // LL_INREALM_TERRAIN_QUERY_H
