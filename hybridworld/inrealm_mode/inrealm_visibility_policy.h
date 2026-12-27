/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

// Unified InRealm visibility policy: one geometry model shared by all render
// entry points (objects, avatars, bounds culling and per-layer audio).
//
// No LL / OpenGL dependencies so the policy is directly unit-testable.
//
// Coordinates:
//   * X / Y are region-local meters (0..256 inside the active region).
//   * Z is meters; the SL region-local Z equals the agent-space Z.
//
// A layer is visible when the point / bounds is inside its XY footprint
// (polygon, optional) AND inside its own vertical range [min_z, max_z].
// An empty polygon means "no extra XY restriction" (the layer relies on the
// active SL parcel footprint).

#include <array>
#include <vector>

namespace hybridworld::inrealm::visibility {

struct Layer
{
    // Region-local XY polygon, vertices in order (may be concave).
    // Empty => layer does not restrict XY beyond the active parcel.
    std::vector<std::array<float, 2>> polygon_xy;
    float min_z{0.0f};
    float max_z{0.0f};
};

// True when the polygon has >= 3 finite vertices and non-zero area.
bool isValidPolygon(const std::vector<std::array<float, 2>>& polygon);

// Drops a duplicated closing vertex and non-finite vertices; returns false
// when the result is not a valid polygon.
bool sanitizePolygon(std::vector<std::array<float, 2>>& polygon);

// Inclusive point-in-polygon test (boundary counts as inside). Concave
// polygons are supported. Returns false for invalid polygons.
bool pointInPolygon(const std::vector<std::array<float, 2>>& polygon, float x, float y);

// True when the layer covers the point: z in [min_z, max_z] and either the
// polygon is empty or the point lies inside / on the polygon.
bool layerContainsPoint(const Layer& layer, float x_region, float y_region, float z_region);

// True when the layer's Z range overlaps [min_z, max_z] and its polygon (if
// any) intersects the axis-aligned XY rectangle [min_x,max_x] x [min_y,max_y].
bool layerIntersectsBounds(const Layer& layer,
                           float min_x, float min_y, float min_z,
                           float max_x, float max_y, float max_z);

bool anyLayerContainsPoint(const std::vector<Layer>& layers,
                           float x_region, float y_region, float z_region);

bool anyLayerIntersectsBounds(const std::vector<Layer>& layers,
                              float min_x, float min_y, float min_z,
                              float max_x, float max_y, float max_z);

// Number of probe points (3x3 grid of corners, edge midpoints and centre)
// used by callers that test an axis-aligned rectangle against an external
// footprint oracle (e.g. the SL parcel overlay bitmap).
constexpr int kRectProbeGrid = 3;
void buildRectProbePoints(float min_x, float min_y, float max_x, float max_y,
                          std::array<std::array<float, 2>, kRectProbeGrid * kRectProbeGrid>& out_points);

} // namespace hybridworld::inrealm::visibility
