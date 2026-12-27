/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_visibility_policy.h"

#include <algorithm>
#include <cmath>

namespace hybridworld::inrealm::visibility {

namespace {

// 1 mm boundary tolerance, meters are the working unit.
constexpr double kBoundaryEps = 1e-3;
constexpr double kAreaEps = 1e-6;

struct P2 { double x; double y; };

bool finitePoint(const std::array<float, 2>& p)
{
    return std::isfinite(p[0]) && std::isfinite(p[1]);
}

double cross(const P2& a, const P2& b, const P2& c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

bool onSegment(const P2& a, const P2& b, const P2& p)
{
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double len = std::hypot(dx, dy);
    if (len <= 1e-12) return std::hypot(p.x - a.x, p.y - a.y) <= kBoundaryEps;
    // distance from p to the infinite line through a-b
    if (std::fabs(cross(a, b, p)) > kBoundaryEps * len) return false;
    // inside the bounding box of the segment (with tolerance)
    const double min_x = std::min(a.x, b.x) - kBoundaryEps;
    const double max_x = std::max(a.x, b.x) + kBoundaryEps;
    const double min_y = std::min(a.y, b.y) - kBoundaryEps;
    const double max_y = std::max(a.y, b.y) + kBoundaryEps;
    return p.x >= min_x && p.x <= max_x && p.y >= min_y && p.y <= max_y;
}

bool segmentsIntersect(const P2& a, const P2& b, const P2& c, const P2& d)
{
    const double ab_c = cross(a, b, c);
    const double ab_d = cross(a, b, d);
    const double cd_a = cross(c, d, a);
    const double cd_b = cross(c, d, b);
    const double ab_len = std::hypot(b.x - a.x, b.y - a.y);
    const double cd_len = std::hypot(d.x - c.x, d.y - c.y);
    const double eps_ab = kBoundaryEps * std::max(ab_len, 1.0) * 1e-3; // orientation tolerance in area units
    const double eps_cd = kBoundaryEps * std::max(cd_len, 1.0) * 1e-3;

    if (((ab_c > eps_ab && ab_d < -eps_ab) || (ab_c < -eps_ab && ab_d > eps_ab)) &&
        ((cd_a > eps_cd && cd_b < -eps_cd) || (cd_a < -eps_cd && cd_b > eps_cd)))
    {
        return true;
    }
    if (std::fabs(ab_c) <= eps_ab && onSegment(a, b, c)) return true;
    if (std::fabs(ab_d) <= eps_ab && onSegment(a, b, d)) return true;
    if (std::fabs(cd_a) <= eps_cd && onSegment(c, d, a)) return true;
    if (std::fabs(cd_b) <= eps_cd && onSegment(c, d, b)) return true;
    return false;
}

std::size_t vertexCount(const std::vector<std::array<float, 2>>& polygon)
{
    return polygon.size();
}

P2 v(const std::vector<std::array<float, 2>>& polygon, std::size_t i)
{
    return P2{static_cast<double>(polygon[i][0]), static_cast<double>(polygon[i][1])};
}

bool pointInPolygonD(const std::vector<std::array<float, 2>>& polygon, double x, double y)
{
    const std::size_t n = vertexCount(polygon);
    const P2 p{x, y};
    for (std::size_t i = 0; i < n; ++i)
    {
        const P2 a = v(polygon, i);
        const P2 b = v(polygon, (i + 1) % n);
        if (onSegment(a, b, p)) return true;
    }

    // Even-odd ray casting to +X. The boundary was already handled above,
    // so points exactly on a vertex / horizontal edge cannot flip the result.
    bool inside = false;
    for (std::size_t i = 0, j = n - 1; i < n; j = i++)
    {
        const P2 a = v(polygon, i);
        const P2 b = v(polygon, j);
        const bool straddles = (a.y > y) != (b.y > y);
        if (!straddles) continue;
        const double x_intersect = b.x + (y - b.y) * (a.x - b.x) / (a.y - b.y);
        if (x < x_intersect) inside = !inside;
    }
    return inside;
}

bool rectCornerInsidePolygon(const std::vector<std::array<float, 2>>& polygon,
                             double min_x, double min_y, double max_x, double max_y)
{
    return pointInPolygonD(polygon, min_x, min_y)
        || pointInPolygonD(polygon, max_x, min_y)
        || pointInPolygonD(polygon, max_x, max_y)
        || pointInPolygonD(polygon, min_x, max_y);
}

bool vertexInsideRect(const std::vector<std::array<float, 2>>& polygon,
                      double min_x, double min_y, double max_x, double max_y)
{
    for (const auto& p : polygon)
    {
        if (p[0] >= min_x && p[0] <= max_x && p[1] >= min_y && p[1] <= max_y) return true;
    }
    return false;
}

bool polygonIntersectsRect(const std::vector<std::array<float, 2>>& polygon,
                           float min_x, float min_y, float max_x, float max_y)
{
    if (!isValidPolygon(polygon)) return false;
    const double x0 = min_x, y0 = min_y, x1 = max_x, y1 = max_y;

    if (vertexInsideRect(polygon, x0, y0, x1, y1)) return true;
    if (rectCornerInsidePolygon(polygon, x0, y0, x1, y1)) return true;

    const std::size_t n = polygon.size();
    const P2 r0{x0, y0}, r1{x1, y0}, r2{x1, y1}, r3{x0, y1};
    for (std::size_t i = 0; i < n; ++i)
    {
        const P2 a = v(polygon, i);
        const P2 b = v(polygon, (i + 1) % n);
        if (segmentsIntersect(a, b, r0, r1) || segmentsIntersect(a, b, r1, r2)
            || segmentsIntersect(a, b, r2, r3) || segmentsIntersect(a, b, r3, r0))
        {
            return true;
        }
    }
    return false;
}

} // namespace

bool isValidPolygon(const std::vector<std::array<float, 2>>& polygon)
{
    if (polygon.size() < 3) return false;
    double twice_area = 0.0;
    for (std::size_t i = 0; i < polygon.size(); ++i)
    {
        if (!finitePoint(polygon[i])) return false;
        const P2 a = v(polygon, i);
        const P2 b = v(polygon, (i + 1) % polygon.size());
        twice_area += a.x * b.y - b.x * a.y;
    }
    return std::fabs(twice_area) * 0.5 > kAreaEps;
}

bool sanitizePolygon(std::vector<std::array<float, 2>>& polygon)
{
    polygon.erase(std::remove_if(polygon.begin(), polygon.end(),
                                 [](const std::array<float, 2>& p) { return !finitePoint(p); }),
                  polygon.end());
    if (polygon.size() >= 2)
    {
        const auto& first = polygon.front();
        const auto& last = polygon.back();
        if (std::fabs(first[0] - last[0]) <= 1e-4f && std::fabs(first[1] - last[1]) <= 1e-4f)
        {
            polygon.pop_back();
        }
    }
    return isValidPolygon(polygon);
}

bool pointInPolygon(const std::vector<std::array<float, 2>>& polygon, float x, float y)
{
    if (!isValidPolygon(polygon) || !std::isfinite(x) || !std::isfinite(y)) return false;
    return pointInPolygonD(polygon, static_cast<double>(x), static_cast<double>(y));
}

bool layerContainsPoint(const Layer& layer, float x_region, float y_region, float z_region)
{
    if (!std::isfinite(x_region) || !std::isfinite(y_region) || !std::isfinite(z_region)) return false;
    if (z_region < layer.min_z || z_region > layer.max_z) return false;
    if (layer.polygon_xy.empty()) return true;
    return pointInPolygon(layer.polygon_xy, x_region, y_region);
}

bool layerIntersectsBounds(const Layer& layer,
                           float min_x, float min_y, float min_z,
                           float max_x, float max_y, float max_z)
{
    if (!std::isfinite(min_x) || !std::isfinite(min_y) || !std::isfinite(min_z)
        || !std::isfinite(max_x) || !std::isfinite(max_y) || !std::isfinite(max_z))
    {
        return false;
    }
    if (max_x < min_x) std::swap(min_x, max_x);
    if (max_y < min_y) std::swap(min_y, max_y);
    if (max_z < min_z) std::swap(min_z, max_z);

    if (max_z < layer.min_z || min_z > layer.max_z) return false;
    if (layer.polygon_xy.empty()) return true;
    return polygonIntersectsRect(layer.polygon_xy, min_x, min_y, max_x, max_y);
}

bool anyLayerContainsPoint(const std::vector<Layer>& layers,
                           float x_region, float y_region, float z_region)
{
    for (const Layer& layer : layers)
    {
        if (layerContainsPoint(layer, x_region, y_region, z_region)) return true;
    }
    return false;
}

bool anyLayerIntersectsBounds(const std::vector<Layer>& layers,
                              float min_x, float min_y, float min_z,
                              float max_x, float max_y, float max_z)
{
    for (const Layer& layer : layers)
    {
        if (layerIntersectsBounds(layer, min_x, min_y, min_z, max_x, max_y, max_z)) return true;
    }
    return false;
}

void buildRectProbePoints(float min_x, float min_y, float max_x, float max_y,
                          std::array<std::array<float, 2>, kRectProbeGrid * kRectProbeGrid>& out_points)
{
    if (max_x < min_x) std::swap(min_x, max_x);
    if (max_y < min_y) std::swap(min_y, max_y);
    std::size_t idx = 0;
    for (int iy = 0; iy < kRectProbeGrid; ++iy)
    {
        const float ty = static_cast<float>(iy) / static_cast<float>(kRectProbeGrid - 1);
        for (int ix = 0; ix < kRectProbeGrid; ++ix)
        {
            const float tx = static_cast<float>(ix) / static_cast<float>(kRectProbeGrid - 1);
            out_points[idx++] = {min_x + (max_x - min_x) * tx, min_y + (max_y - min_y) * ty};
        }
    }
}

} // namespace hybridworld::inrealm::visibility
