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
#include <algorithm>
#include <map>
#include <mutex>
#include <limits>
#include <utility>
#include <string>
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
            mChunks[std::make_pair(chunk_x, chunk_y)] = std::move(chunk);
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


    enum class WaterBodyType { Ocean, Lake, Pool, Stream, Waterfall };
    enum class WaterBoundaryKind { Global, Ellipse, Polygon, RiverSpline, WaterfallCurtain };


    struct WaterPoint3D
    {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
    };

    // Match the Viewer GLTF conversion exactly: (x, y, z) Y-up becomes
    // (x, -z, y) in the canonical InRealm Z-up scene frame.
    inline WaterPoint3D convertGltfYUpToInRealmZUp(const WaterPoint3D& point)
    {
        return {point.x, -point.z, point.y};
    }

    struct WaterPoint2D
    {
        double x = 0.0;
        double y = 0.0;
    };

    // Canonical InRealm frame: X/Y horizontal, Z elevation.
    struct WaterSplinePoint
    {
        double x = 0.0;
        double y = 0.0;
        double surface_elevation_z = 0.0;
        double width_meters = 0.0;
        double flow_speed_mps = 0.0;
    };

    struct WaterBodyDefinition
    {
        std::string id;
        WaterBodyType type = WaterBodyType::Ocean;
        WaterBoundaryKind boundary_kind = WaterBoundaryKind::Global;
        std::int32_t priority = 0;
        std::uint64_t version = 0;
        double surface_elevation_z = 0.0;
        double center_x = 0.0;
        double center_y = 0.0;
        double radius_x = 0.0;
        double radius_y = 0.0;
        std::vector<WaterPoint2D> polygon;
        std::vector<WaterSplinePoint> spline;
        WaterPoint3D waterfall_top;
        WaterPoint3D waterfall_bottom;
        double waterfall_width_meters = 0.0;
        double waterfall_flow_speed_mps = 0.0;
        double waterfall_drop_height_meters = 0.0;
        bool waterfall_mist_enabled = false;
    };

    struct WaterBodySample
    {
        std::string id;
        WaterBodyType type = WaterBodyType::Ocean;
        std::uint64_t version = 0;
        double surface_elevation_z = 0.0;
        double flow_x = 0.0;
        double flow_y = 0.0;
        double flow_speed_mps = 0.0;
    };

    // Overlaps resolve deterministically: highest priority, then smallest
    // footprint, then lexicographically lowest ID. Terrain remains the sole
    // authority for seabed elevation and derived water depth.
    class WaterBodyRegistry
    {
    public:
        bool upsert(const WaterBodyDefinition& body)
        {
            if (body.id.empty() || body.id.size() > 96 ||
                !std::isfinite(body.surface_elevation_z))
                return false;

            switch (body.boundary_kind)
            {
                case WaterBoundaryKind::Global:
                    break;
                case WaterBoundaryKind::Ellipse:
                    if (!std::isfinite(body.center_x) || !std::isfinite(body.center_y) ||
                        !std::isfinite(body.radius_x) || !std::isfinite(body.radius_y) ||
                        body.radius_x <= 0.0 || body.radius_y <= 0.0)
                        return false;
                    break;
                case WaterBoundaryKind::Polygon:
                    if (body.polygon.size() < 3 || body.polygon.size() > 4096)
                        return false;
                    for (const auto& point : body.polygon)
                        if (!std::isfinite(point.x) || !std::isfinite(point.y))
                            return false;
                    if (polygonArea(body.polygon) <= 1.0e-8)
                        return false;
                    break;
                case WaterBoundaryKind::WaterfallCurtain:
                    if (!std::isfinite(body.waterfall_top.x) || !std::isfinite(body.waterfall_top.y) ||
                        !std::isfinite(body.waterfall_top.z) || !std::isfinite(body.waterfall_bottom.x) ||
                        !std::isfinite(body.waterfall_bottom.y) || !std::isfinite(body.waterfall_bottom.z) ||
                        !std::isfinite(body.waterfall_width_meters) || body.waterfall_width_meters <= 0.0 ||
                        !std::isfinite(body.waterfall_flow_speed_mps) || body.waterfall_flow_speed_mps < 0.0 ||
                        !std::isfinite(body.waterfall_drop_height_meters) || body.waterfall_drop_height_meters <= 0.0 ||
                        body.waterfall_top.z <= body.waterfall_bottom.z ||
                        std::hypot(body.waterfall_bottom.x - body.waterfall_top.x,
                                   body.waterfall_bottom.y - body.waterfall_top.y) >
                            std::max(0.25, body.waterfall_width_meters * 2.0))
                        return false;
                    break;
                case WaterBoundaryKind::RiverSpline:
                    if (body.spline.size() < 2 || body.spline.size() > 8192)
                        return false;
                    for (const auto& point : body.spline)
                        if (!std::isfinite(point.x) || !std::isfinite(point.y) ||
                            !std::isfinite(point.surface_elevation_z) ||
                            !std::isfinite(point.width_meters) || point.width_meters <= 0.0 ||
                            !std::isfinite(point.flow_speed_mps) || point.flow_speed_mps < 0.0)
                            return false;
                    bool has_nonzero_segment = false;
                    for (std::size_t i = 0; i + 1 < body.spline.size(); ++i)
                    {
                        const auto& a = body.spline[i];
                        const auto& b = body.spline[i + 1];
                        if (std::hypot(b.x - a.x, b.y - a.y) > 1.0e-6)
                        {
                            has_nonzero_segment = true;
                            break;
                        }
                    }
                    if (!has_nonzero_segment)
                        return false;
                    break;
            }

            std::lock_guard<std::mutex> lock(mMutex);
            mBodies[body.id] = body;
            ++mGeneration;
            return true;
        }

        bool remove(const std::string& id)
        {
            std::lock_guard<std::mutex> lock(mMutex);
            const bool removed = mBodies.erase(id) != 0;
            if (removed) ++mGeneration;
            return removed;
        }

        void clear()
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mBodies.clear();
            ++mGeneration;
        }

        std::size_t size() const
        {
            std::lock_guard<std::mutex> lock(mMutex);
            return mBodies.size();
        }

        std::uint64_t generation() const
        {
            std::lock_guard<std::mutex> lock(mMutex);
            return mGeneration;
        }

        std::vector<WaterBodyDefinition> snapshot() const
        {
            std::lock_guard<std::mutex> lock(mMutex);
            std::vector<WaterBodyDefinition> bodies;
            bodies.reserve(mBodies.size());
            for (const auto& entry : mBodies)
                bodies.push_back(entry.second);
            return bodies;
        }

        bool resolveAt(double x, double y, WaterBodySample& out_sample) const
        {
            if (!std::isfinite(x) || !std::isfinite(y))
                return false;

            std::lock_guard<std::mutex> lock(mMutex);
            bool found = false;
            double best_area = std::numeric_limits<double>::infinity();
            std::string best_id;
            std::int32_t best_priority = std::numeric_limits<std::int32_t>::min();

            for (const auto& entry : mBodies)
            {
                const WaterBodyDefinition& body = entry.second;
                WaterBodySample candidate;
                if (!sampleBody(body, x, y, candidate))
                    continue;

                const double area = footprintArea(body);
                const bool better = !found || body.priority > best_priority ||
                    (body.priority == best_priority &&
                     (area < best_area - 1.0e-9 ||
                      (std::abs(area - best_area) <= 1.0e-9 && body.id < best_id)));
                if (better)
                {
                    found = true;
                    best_area = area;
                    best_priority = body.priority;
                    best_id = body.id;
                    out_sample = candidate;
                }
            }
            return found;
        }

    private:
        static double polygonArea(const std::vector<WaterPoint2D>& points)
        {
            double twice_area = 0.0;
            for (std::size_t i = 0; i < points.size(); ++i)
            {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                twice_area += a.x * b.y - b.x * a.y;
            }
            return std::abs(twice_area) * 0.5;
        }

        static double footprintArea(const WaterBodyDefinition& body)
        {
            constexpr double pi = 3.14159265358979323846;
            switch (body.boundary_kind)
            {
                case WaterBoundaryKind::Global:
                    return std::numeric_limits<double>::infinity();
                case WaterBoundaryKind::Ellipse:
                    return pi * body.radius_x * body.radius_y;
                case WaterBoundaryKind::Polygon:
                    return polygonArea(body.polygon);
                case WaterBoundaryKind::WaterfallCurtain:
                    return body.waterfall_width_meters *
                        std::max(0.01, body.waterfall_drop_height_meters);
                case WaterBoundaryKind::RiverSpline:
                {
                    double area = 0.0;
                    for (std::size_t i = 0; i + 1 < body.spline.size(); ++i)
                    {
                        const auto& a = body.spline[i];
                        const auto& b = body.spline[i + 1];
                        area += std::hypot(b.x - a.x, b.y - a.y) *
                                (a.width_meters + b.width_meters) * 0.5;
                    }
                    return area;
                }
            }
            return std::numeric_limits<double>::infinity();
        }

        static bool pointInPolygon(double x, double y, const std::vector<WaterPoint2D>& points)
        {
            bool inside = false;
            for (std::size_t i = 0, j = points.size() - 1; i < points.size(); j = i++)
            {
                const auto& a = points[i];
                const auto& b = points[j];
                if ((a.y > y) != (b.y > y))
                {
                    const double crossing_x =
                        (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x;
                    if (x < crossing_x)
                        inside = !inside;
                }
            }
            return inside;
        }

        static bool sampleBody(const WaterBodyDefinition& body, double x, double y,
                               WaterBodySample& out_sample)
        {
            WaterBodySample sample;
            sample.id = body.id;
            sample.type = body.type;
            sample.version = body.version;
            sample.surface_elevation_z = body.surface_elevation_z;

            switch (body.boundary_kind)
            {
                case WaterBoundaryKind::Global:
                    break;
                case WaterBoundaryKind::Ellipse:
                {
                    const double nx = (x - body.center_x) / body.radius_x;
                    const double ny = (y - body.center_y) / body.radius_y;
                    if (nx * nx + ny * ny > 1.0)
                        return false;
                    break;
                }
                case WaterBoundaryKind::Polygon:
                    if (!pointInPolygon(x, y, body.polygon))
                        return false;
                    break;
                case WaterBoundaryKind::WaterfallCurtain:
                    return false; // A vertical curtain is not a horizontal swim surface.
                case WaterBoundaryKind::RiverSpline:
                {
                    double best_width_normalized_distance = std::numeric_limits<double>::infinity();
                    for (std::size_t i = 0; i + 1 < body.spline.size(); ++i)
                    {
                        const auto& a = body.spline[i];
                        const auto& b = body.spline[i + 1];
                        const double dx = b.x - a.x;
                        const double dy = b.y - a.y;
                        const double length_squared = dx * dx + dy * dy;
                        if (length_squared <= 1.0e-12)
                            continue;
                        const double u = std::max(0.0, std::min(1.0,
                            ((x - a.x) * dx + (y - a.y) * dy) / length_squared));
                        const double ox = x - (a.x + dx * u);
                        const double oy = y - (a.y + dy * u);
                        const double distance = std::hypot(ox, oy);
                        const double width = a.width_meters +
                            (b.width_meters - a.width_meters) * u;
                        const double normalized_distance = distance / (width * 0.5);
                        if (normalized_distance < best_width_normalized_distance)
                        {
                            best_width_normalized_distance = normalized_distance;
                            const double length = std::sqrt(length_squared);
                            sample.surface_elevation_z = a.surface_elevation_z +
                                (b.surface_elevation_z - a.surface_elevation_z) * u;
                            sample.flow_speed_mps = a.flow_speed_mps +
                                (b.flow_speed_mps - a.flow_speed_mps) * u;
                            sample.flow_x = dx / length;
                            sample.flow_y = dy / length;
                        }
                    }
                    if (best_width_normalized_distance > 1.0)
                        return false;
                    break;
                }
            }

            out_sample = sample;
            return true;
        }

        mutable std::mutex mMutex;
        std::map<std::string, WaterBodyDefinition> mBodies;
        std::uint64_t mGeneration = 0;
    };

    enum class WaterDepthStatus
    {
        NoWaterBody,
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
        std::string water_body_id;
        std::uint64_t water_body_version = 0;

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
    // Parse the canonical `runtime` object embedded in Imago water/water.json.
    bool parseWaterRuntimeJson(
        const std::string& json,
        WaterBodyRegistry& registry,
        std::string& error);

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


    inline WaterDepthResult queryWaterDepth(
        const WaterBodyRegistry& water_bodies,
        const TerrainProvider& terrain_provider,
        double scene_x,
        double scene_y)
    {
        WaterBodySample body;
        if (!water_bodies.resolveAt(scene_x, scene_y, body))
        {
            WaterDepthResult result;
            result.status = WaterDepthStatus::NoWaterBody;
            return result;
        }

        WaterDepthResult result = queryWaterDepth(
            true, body.surface_elevation_z, terrain_provider, scene_x, scene_y);
        result.water_body_id = body.id;
        result.water_body_version = body.version;
        return result;
    }


}

#endif // LL_INREALM_TERRAIN_QUERY_H
