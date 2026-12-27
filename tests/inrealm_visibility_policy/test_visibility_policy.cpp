/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "inrealm_visibility_policy.h"

#include <cmath>
#include <cstdio>
#include <limits>

using namespace hybridworld::inrealm::visibility;

namespace {

int g_failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } \
} while (0)

std::vector<std::array<float, 2>> square(float min_x, float min_y, float size)
{
    return {{min_x, min_y}, {min_x + size, min_y}, {min_x + size, min_y + size}, {min_x, min_y + size}};
}

// Concave L-shape: 0..10 square with the (5..10, 5..10) quadrant cut out.
std::vector<std::array<float, 2>> lShape()
{
    return {{0, 0}, {10, 0}, {10, 5}, {5, 5}, {5, 10}, {0, 10}};
}

void testValidation()
{
    CHECK(isValidPolygon(square(0, 0, 10)));
    CHECK(isValidPolygon(lShape()));
    CHECK(!isValidPolygon({}));
    CHECK(!isValidPolygon({{0, 0}, {1, 1}}));
    CHECK(!isValidPolygon({{0, 0}, {1, 1}, {2, 2}})); // collinear, zero area
    CHECK(!isValidPolygon({{0, 0}, {1, 0}, {std::numeric_limits<float>::quiet_NaN(), 1}}));

    auto closed = square(0, 0, 10);
    closed.push_back({0, 0}); // duplicated closing vertex
    CHECK(sanitizePolygon(closed));
    CHECK(closed.size() == 4);

    auto with_nan = square(0, 0, 10);
    with_nan.insert(with_nan.begin() + 2, {std::numeric_limits<float>::infinity(), 0});
    CHECK(sanitizePolygon(with_nan));
    CHECK(with_nan.size() == 4);

    auto bad = std::vector<std::array<float, 2>>{{0, 0}, {1, 1}};
    CHECK(!sanitizePolygon(bad));
}

void testPointInPolygon()
{
    const auto sq = square(0, 0, 10);
    CHECK(pointInPolygon(sq, 5, 5));
    CHECK(pointInPolygon(sq, 0, 0));        // vertex
    CHECK(pointInPolygon(sq, 0, 5));        // edge
    CHECK(pointInPolygon(sq, 10, 7));       // edge
    CHECK(!pointInPolygon(sq, -0.01f, 5));  // outside by 1 cm
    CHECK(!pointInPolygon(sq, 5, 10.01f));
    CHECK(!pointInPolygon(sq, 10.01f, 10.01f));

    const auto l = lShape();
    CHECK(pointInPolygon(l, 2, 2));     // inside vertical arm
    CHECK(pointInPolygon(l, 8, 2));     // inside horizontal arm
    CHECK(pointInPolygon(l, 3, 8));     // inside vertical arm
    CHECK(!pointInPolygon(l, 8, 8));    // notch (cut out)
    CHECK(pointInPolygon(l, 5, 7));     // inner concave boundary counts as inside
    CHECK(!pointInPolygon(l, 5.05f, 7.0f));

    CHECK(!pointInPolygon({{0, 0}, {1, 1}}, 0.5f, 0.5f)); // invalid polygon never contains
}

void testLayerContainsPoint()
{
    Layer layer;
    layer.polygon_xy = square(0, 0, 10);
    layer.min_z = 10.0f;
    layer.max_z = 40.0f;

    CHECK(layerContainsPoint(layer, 5, 5, 10.0f));   // inclusive lower bound
    CHECK(layerContainsPoint(layer, 5, 5, 40.0f));   // inclusive upper bound
    CHECK(layerContainsPoint(layer, 5, 5, 25.0f));
    CHECK(!layerContainsPoint(layer, 5, 5, 9.99f));
    CHECK(!layerContainsPoint(layer, 5, 5, 40.01f));
    CHECK(!layerContainsPoint(layer, 15, 5, 25.0f)); // in z band, outside footprint
    CHECK(!layerContainsPoint(layer, std::numeric_limits<float>::quiet_NaN(), 5, 25.0f));

    // Empty polygon = no extra XY restriction.
    Layer whole;
    whole.min_z = -10.0f;
    whole.max_z = 90.0f;
    CHECK(layerContainsPoint(whole, 999, -999, 0.0f));
    CHECK(!layerContainsPoint(whole, 0, 0, 91.0f));
}

void testLayerIntersectsBounds()
{
    Layer layer;
    layer.polygon_xy = square(0, 0, 10);
    layer.min_z = 0.0f;
    layer.max_z = 30.0f;

    // Object fully inside the footprint and z band.
    CHECK(layerIntersectsBounds(layer, 2, 2, 5, 4, 4, 10));
    // Touching z bound exactly counts.
    CHECK(layerIntersectsBounds(layer, 2, 2, 30, 4, 4, 35));
    CHECK(layerIntersectsBounds(layer, 2, 2, -10, 4, 4, 0));
    // Disjoint in z.
    CHECK(!layerIntersectsBounds(layer, 2, 2, 30.5f, 4, 4, 35));
    CHECK(!layerIntersectsBounds(layer, 2, 2, -10, 4, 4, -0.5f));
    // Disjoint in XY (far away).
    CHECK(!layerIntersectsBounds(layer, 50, 50, 5, 60, 60, 10));
    // Polygon completely inside a huge object bounds.
    CHECK(layerIntersectsBounds(layer, -50, -50, 5, 50, 50, 10));
    // Object completely inside the polygon footprint.
    CHECK(layerIntersectsBounds(layer, 3, 3, 5, 4, 4, 10));
    // Object crossing one polygon edge.
    CHECK(layerIntersectsBounds(layer, -5, 2, 5, 2, 4, 10));
    // Object rect whose corner touches a polygon vertex only.
    CHECK(layerIntersectsBounds(layer, -4, -4, 5, 0, 0, 10));

    // Inverted input bounds are normalised.
    CHECK(layerIntersectsBounds(layer, 4, 4, 10, 2, 2, 5));

    // Concave footprint: object in the cut-out notch does NOT intersect the L.
    Layer l_layer;
    l_layer.polygon_xy = lShape();
    l_layer.min_z = 0.0f;
    l_layer.max_z = 10.0f;
    CHECK(!layerIntersectsBounds(l_layer, 6, 6, 1, 9, 9, 2));
    CHECK(layerIntersectsBounds(l_layer, 1, 6, 1, 4, 9, 2));
    CHECK(layerIntersectsBounds(l_layer, 6, 1, 1, 9, 4, 2));
    // Object bridging the notch horizontally (6..9 x 2..8 spans 5..10 x 5..10 partially -> arm at y 2..5)
    CHECK(layerIntersectsBounds(l_layer, 4, 2, 1, 9, 8, 2));

    // Empty polygon: any XY intersects as long as Z overlaps.
    Layer whole;
    whole.min_z = 100.0f;
    whole.max_z = 120.0f;
    CHECK(layerIntersectsBounds(whole, -500, -500, 110, -400, -400, 115));
    CHECK(!layerIntersectsBounds(whole, -500, -500, 0, -400, -400, 99));
}

void testMultipleLayers()
{
    Layer ground;
    ground.polygon_xy = square(0, 0, 50);
    ground.min_z = 0.0f;
    ground.max_z = 20.0f;

    Layer sky;
    sky.polygon_xy = square(100, 100, 20);
    sky.min_z = 300.0f;
    sky.max_z = 340.0f;

    const std::vector<Layer> layers{ground, sky};

    CHECK(anyLayerContainsPoint(layers, 10, 10, 5));     // ground layer
    CHECK(anyLayerContainsPoint(layers, 110, 110, 320)); // sky layer
    CHECK(!anyLayerContainsPoint(layers, 10, 10, 25));   // above ground range
    CHECK(!anyLayerContainsPoint(layers, 10, 10, 320));  // sky z but not sky xy
    CHECK(!anyLayerContainsPoint(layers, 110, 110, 5));  // sky xy but ground z

    CHECK(anyLayerIntersectsBounds(layers, 108, 108, 310, 112, 112, 330));
    CHECK(!anyLayerIntersectsBounds(layers, 55, 55, 30, 60, 60, 40)); // gap between layers
    CHECK(anyLayerIntersectsBounds(layers, 40, 40, 10, 130, 130, 15)); // spans ground only
}

void testProbePoints()
{
    std::array<std::array<float, 2>, kRectProbeGrid * kRectProbeGrid> pts{};
    buildRectProbePoints(10, 20, 30, 40, pts);
    CHECK(pts.size() == 9);
    CHECK(pts[0][0] == 10 && pts[0][1] == 20);
    CHECK(pts[8][0] == 30 && pts[8][1] == 40);
    CHECK(pts[4][0] == 20 && pts[4][1] == 30); // centre
    for (const auto& p : pts)
    {
        CHECK(p[0] >= 10 && p[0] <= 30 && p[1] >= 20 && p[1] <= 40);
    }
}

} // namespace

int main()
{
    testValidation();
    testPointInPolygon();
    testLayerContainsPoint();
    testLayerIntersectsBounds();
    testMultipleLayers();
    testProbePoints();

    if (g_failures != 0)
    {
        std::printf("%d visibility policy check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("InRealm visibility policy tests passed.\n");
    return 0;
}
