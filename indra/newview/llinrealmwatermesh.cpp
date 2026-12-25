/**
 * @file llinrealmwatermesh.cpp
 * @brief CPU mesh generation for InRealm ocean, lake, pool and river surfaces.
 */
#include "llviewerprecompiledheaders.h"
#include "llinrealmwatermesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <iterator>

namespace InRealm
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

double cross2(const WaterPoint2D& a, const WaterPoint2D& b, const WaterPoint2D& c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool pointInTriangle(const WaterPoint2D& p, const WaterPoint2D& a,
                     const WaterPoint2D& b, const WaterPoint2D& c)
{
    const double d1 = cross2(a, b, p);
    const double d2 = cross2(b, c, p);
    const double d3 = cross2(c, a, p);
    constexpr double eps = 1.0e-9;
    const bool has_negative = d1 < -eps || d2 < -eps || d3 < -eps;
    const bool has_positive = d1 > eps || d2 > eps || d3 > eps;
    return !(has_negative && has_positive);
}

bool triangulatePolygon(const std::vector<WaterPoint2D>& points,
                        std::vector<std::uint32_t>& indices)
{
    if (points.size() < 3 || points.size() > 4096)
        return false;
    double signed_area = 0.0;
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        const auto& a = points[i];
        const auto& b = points[(i + 1) % points.size()];
        signed_area += a.x * b.y - b.x * a.y;
    }
    if (std::abs(signed_area) <= 1.0e-8)
        return false;

    std::vector<std::uint32_t> remaining;
    remaining.reserve(points.size());
    for (std::uint32_t i = 0; i < points.size(); ++i)
        remaining.push_back(i);
    const bool ccw = signed_area > 0.0;
    std::size_t guard = 0;
    while (remaining.size() > 3 && guard++ < points.size() * points.size())
    {
        bool clipped = false;
        for (std::size_t i = 0; i < remaining.size(); ++i)
        {
            const std::uint32_t ia = remaining[(i + remaining.size() - 1) % remaining.size()];
            const std::uint32_t ib = remaining[i];
            const std::uint32_t ic = remaining[(i + 1) % remaining.size()];
            const double turn = cross2(points[ia], points[ib], points[ic]);
            if ((ccw && turn <= 1.0e-9) || (!ccw && turn >= -1.0e-9))
                continue;
            bool contains = false;
            for (const std::uint32_t candidate : remaining)
            {
                if (candidate == ia || candidate == ib || candidate == ic)
                    continue;
                if (pointInTriangle(points[candidate], points[ia], points[ib], points[ic]))
                {
                    contains = true;
                    break;
                }
            }
            if (contains)
                continue;
            if (ccw)
                indices.insert(indices.end(), {ia, ib, ic});
            else
                indices.insert(indices.end(), {ic, ib, ia});
            remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(i));
            clipped = true;
            break;
        }
        if (!clipped)
            return false;
    }
    if (remaining.size() != 3)
        return false;
    if (ccw)
        indices.insert(indices.end(), {remaining[0], remaining[1], remaining[2]});
    else
        indices.insert(indices.end(), {remaining[2], remaining[1], remaining[0]});
    return true;
}

void addVertex(WaterSurfaceMesh& mesh, double x, double y, double z, double u, double v)
{
    mesh.vertices.push_back({x, y, z, u, v});
}
}

bool buildWaterSurfaceMesh(const WaterBodyDefinition& body,
                           WaterSurfaceMesh& out_mesh,
                           const WaterMeshBuildOptions& options,
                           std::string& error)
{
    out_mesh.clear();
    error.clear();
    if (body.id.empty() || !std::isfinite(body.surface_elevation_z))
    {
        error = "water mesh body identity or elevation is invalid";
        return false;
    }
    out_mesh.body_id = body.id;
    out_mesh.body_type = body.type;
    out_mesh.body_version = body.version;

    switch (body.boundary_kind)
    {
        case WaterBoundaryKind::Global:
        {
            if (!std::isfinite(options.ocean_center_x) ||
                !std::isfinite(options.ocean_center_y) ||
                !std::isfinite(options.ocean_half_extent) ||
                options.ocean_half_extent <= 0.0)
            {
                error = "ocean mesh patch bounds are invalid";
                return false;
            }
            const double x0 = options.ocean_center_x - options.ocean_half_extent;
            const double x1 = options.ocean_center_x + options.ocean_half_extent;
            const double y0 = options.ocean_center_y - options.ocean_half_extent;
            const double y1 = options.ocean_center_y + options.ocean_half_extent;
            addVertex(out_mesh, x0, y0, body.surface_elevation_z, 0.0, 0.0);
            addVertex(out_mesh, x1, y0, body.surface_elevation_z, 1.0, 0.0);
            addVertex(out_mesh, x1, y1, body.surface_elevation_z, 1.0, 1.0);
            addVertex(out_mesh, x0, y1, body.surface_elevation_z, 0.0, 1.0);
            out_mesh.indices = {0, 1, 2, 0, 2, 3};
            return true;
        }
        case WaterBoundaryKind::Ellipse:
        {
            const std::uint32_t segments = std::max<std::uint32_t>(16,
                std::min<std::uint32_t>(512, options.ellipse_segments));
            if (!std::isfinite(body.center_x) || !std::isfinite(body.center_y) ||
                !std::isfinite(body.radius_x) || !std::isfinite(body.radius_y) ||
                body.radius_x <= 0.0 || body.radius_y <= 0.0)
            {
                error = "ellipse water boundary is invalid";
                return false;
            }
            addVertex(out_mesh, body.center_x, body.center_y, body.surface_elevation_z, 0.5, 0.5);
            for (std::uint32_t i = 0; i < segments; ++i)
            {
                const double angle = 2.0 * kPi * i / segments;
                const double x = body.center_x + std::cos(angle) * body.radius_x;
                const double y = body.center_y + std::sin(angle) * body.radius_y;
                addVertex(out_mesh, x, y, body.surface_elevation_z,
                    0.5 + 0.5 * std::cos(angle), 0.5 + 0.5 * std::sin(angle));
            }
            for (std::uint32_t i = 0; i < segments; ++i)
            {
                const std::uint32_t a = 1 + i;
                const std::uint32_t b = 1 + ((i + 1) % segments);
                out_mesh.indices.insert(out_mesh.indices.end(), {0, a, b});
            }
            return true;
        }
        case WaterBoundaryKind::Polygon:
        {
            if (body.polygon.size() < 3 || body.polygon.size() > 4096)
            {
                error = "polygon water boundary point count is invalid";
                return false;
            }
            double min_x = std::numeric_limits<double>::infinity();
            double min_y = min_x;
            double max_x = -min_x;
            double max_y = -min_x;
            for (const auto& point : body.polygon)
            {
                if (!std::isfinite(point.x) || !std::isfinite(point.y))
                {
                    error = "polygon water boundary contains non-finite coordinates";
                    return false;
                }
                min_x = std::min(min_x, point.x); max_x = std::max(max_x, point.x);
                min_y = std::min(min_y, point.y); max_y = std::max(max_y, point.y);
            }
            const double width = std::max(1.0e-9, max_x - min_x);
            const double height = std::max(1.0e-9, max_y - min_y);
            for (const auto& point : body.polygon)
                addVertex(out_mesh, point.x, point.y, body.surface_elevation_z,
                    (point.x - min_x) / width, (point.y - min_y) / height);
            if (!triangulatePolygon(body.polygon, out_mesh.indices))
            {
                error = "polygon water boundary cannot be triangulated";
                out_mesh.clear();
                return false;
            }
            return true;
        }
        case WaterBoundaryKind::WaterfallCurtain:
        {
            const auto& top = body.waterfall_top;
            const auto& bottom = body.waterfall_bottom;
            const double dx = bottom.x - top.x;
            const double dy = bottom.y - top.y;
            const double length = std::hypot(dx, dy);
            if (!std::isfinite(top.x) || !std::isfinite(top.y) || !std::isfinite(top.z) ||
                !std::isfinite(bottom.x) || !std::isfinite(bottom.y) || !std::isfinite(bottom.z) ||
                !std::isfinite(body.waterfall_width_meters) || body.waterfall_width_meters <= 0.0 ||
                !std::isfinite(body.waterfall_drop_height_meters) || body.waterfall_drop_height_meters <= 0.0 ||
                top.z <= bottom.z)
            {
                error = "waterfall curtain geometry is invalid";
                return false;
            }
            const double normal_x = length > 1.0e-6 ? -dy / length : 1.0;
            const double normal_y = length > 1.0e-6 ? dx / length : 0.0;
            const double half_width = body.waterfall_width_meters * 0.5;
            addVertex(out_mesh, top.x + normal_x * half_width, top.y + normal_y * half_width, top.z, 0.0, 0.0);
            addVertex(out_mesh, top.x - normal_x * half_width, top.y - normal_y * half_width, top.z, 1.0, 0.0);
            addVertex(out_mesh, bottom.x + normal_x * half_width, bottom.y + normal_y * half_width, bottom.z, 0.0, 1.0);
            addVertex(out_mesh, bottom.x - normal_x * half_width, bottom.y - normal_y * half_width, bottom.z, 1.0, 1.0);
            out_mesh.indices = {0, 2, 1, 1, 2, 3};
            return true;
        }
        case WaterBoundaryKind::RiverSpline:
        {
            if (body.spline.size() < 2 || body.spline.size() > 8192)
            {
                error = "river spline point count is invalid";
                return false;
            }
            struct RiverSample { double x, y, z, width; };
            const auto catmull = [](double p0, double p1, double p2, double p3, double t)
            {
                const double t2 = t * t;
                const double t3 = t2 * t;
                return 0.5 * (2.0 * p1 + (-p0 + p2) * t +
                    (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                    (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3);
            };
            constexpr std::size_t subdivisions = 8;
            std::vector<RiverSample> samples;
            samples.reserve((body.spline.size() - 1) * subdivisions + 1);
            for (std::size_t segment = 0; segment + 1 < body.spline.size(); ++segment)
            {
                const auto& p1 = body.spline[segment];
                const auto& p2 = body.spline[segment + 1];
                const auto& p0 = body.spline[segment > 0 ? segment - 1 : segment];
                const auto& p3 = body.spline[std::min(segment + 2, body.spline.size() - 1)];
                const double values[] = {
                    p0.x, p0.y, p0.surface_elevation_z, p0.width_meters,
                    p1.x, p1.y, p1.surface_elevation_z, p1.width_meters,
                    p2.x, p2.y, p2.surface_elevation_z, p2.width_meters,
                    p3.x, p3.y, p3.surface_elevation_z, p3.width_meters
                };
                if (!std::all_of(std::begin(values), std::end(values),
                                 [](double value) { return std::isfinite(value); }) ||
                    p1.width_meters <= 0.0 || p2.width_meters <= 0.0)
                {
                    error = "river spline contains invalid control points";
                    return false;
                }
                for (std::size_t step = 0; step < subdivisions; ++step)
                {
                    const double t = static_cast<double>(step) / subdivisions;
                    samples.push_back({
                        catmull(p0.x, p1.x, p2.x, p3.x, t),
                        catmull(p0.y, p1.y, p2.y, p3.y, t),
                        catmull(p0.surface_elevation_z, p1.surface_elevation_z,
                                p2.surface_elevation_z, p3.surface_elevation_z, t),
                        std::max(0.05, catmull(p0.width_meters, p1.width_meters,
                                               p2.width_meters, p3.width_meters, t))
                    });
                }
            }
            const auto& last = body.spline.back();
            if (!std::isfinite(last.x) || !std::isfinite(last.y) ||
                !std::isfinite(last.surface_elevation_z) ||
                !std::isfinite(last.width_meters) || last.width_meters <= 0.0)
            {
                error = "river spline final control point is invalid";
                return false;
            }
            samples.push_back({last.x, last.y, last.surface_elevation_z, last.width_meters});
            if (samples.size() < 2 || samples.size() > 65529)
            {
                error = "river mesh sample count is invalid";
                return false;
            }

            std::vector<WaterPoint2D> normals(samples.size());
            std::vector<double> distances(samples.size(), 0.0);
            for (std::size_t i = 0; i < samples.size(); ++i)
            {
                const std::size_t previous = i > 0 ? i - 1 : i;
                const std::size_t next = std::min(i + 1, samples.size() - 1);
                const double dx = samples[next].x - samples[previous].x;
                const double dy = samples[next].y - samples[previous].y;
                const double length = std::hypot(dx, dy);
                if (!std::isfinite(length) || length <= 1.0e-7)
                {
                    error = "river spline contains a degenerate sampled segment";
                    return false;
                }
                normals[i] = {dy / length, -dx / length};
                if (i > 0)
                {
                    const double segment_length = std::hypot(
                        samples[i].x - samples[i - 1].x,
                        samples[i].y - samples[i - 1].y);
                    distances[i] = distances[i - 1] + segment_length;
                }
            }

            for (std::size_t i = 0; i < samples.size(); ++i)
            {
                const double half_width = samples[i].width * 0.5;
                double miter_scale = 1.0;
                if (i > 0 && i + 1 < samples.size())
                {
                    const double dot = normals[i].x * normals[i - 1].x +
                                       normals[i].y * normals[i - 1].y;
                    miter_scale = std::min(2.0,
                        1.0 / std::max(0.5, std::sqrt(std::max(0.0, (1.0 + dot) * 0.5))));
                }
                const double offset = half_width * miter_scale;
                addVertex(out_mesh, samples[i].x + normals[i].x * offset,
                    samples[i].y + normals[i].y * offset, samples[i].z, distances[i] / 8.0, 0.0);
                addVertex(out_mesh, samples[i].x - normals[i].x * offset,
                    samples[i].y - normals[i].y * offset, samples[i].z, distances[i] / 8.0, 1.0);
                if (i > 0)
                {
                    const std::uint32_t base = static_cast<std::uint32_t>(i * 2);
                    out_mesh.indices.insert(out_mesh.indices.end(),
                        {base - 2, base - 1, base, base - 1, base + 1, base});
                }
            }
            return true;
        }
        }
    }
    error = "unsupported water boundary kind";
    out_mesh.clear();
    return false;
}

bool buildWaterSurfaceMeshes(const WaterBodyRegistry& registry,
                             std::vector<WaterSurfaceMesh>& out_meshes,
                             const WaterMeshBuildOptions& options,
                             std::string& error)
{
    std::vector<WaterSurfaceMesh> built;
    const auto bodies = registry.snapshot();
    built.reserve(bodies.size());
    for (const auto& body : bodies)
    {
        WaterSurfaceMesh mesh;
        if (!buildWaterSurfaceMesh(body, mesh, options, error))
            return false;
        built.push_back(std::move(mesh));
    }
    out_meshes = std::move(built);
    error.clear();
    return true;
}
}
