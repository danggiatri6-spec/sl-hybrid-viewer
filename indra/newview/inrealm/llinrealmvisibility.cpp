/**
 * @file llinrealmvisibility.cpp
 * @brief InRealm Viewer integration.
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

#include "llinrealmvisibility.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <utility>

namespace
{
    constexpr double MIN_AREA = 1.0e-8;
    constexpr std::size_t MAX_PARCEL_VERTICES = 256;

    double cross(const InRealm::Vec2& a, const InRealm::Vec2& b, const InRealm::Vec2& c)
    {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    }

    bool onSegment(const InRealm::Vec2& a, const InRealm::Vec2& b,
                   const InRealm::Vec2& p, double epsilon)
    {
        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        const double length = std::hypot(dx, dy);
        if (!std::isfinite(length))
            return false;

        if (length == 0.0)
            return std::hypot(p.x - a.x, p.y - a.y) <= epsilon;

        // Measure distance to the finite segment, not to its infinite line.
        // Separate perpendicular/along tolerances would allow sqrt(2)*epsilon
        // near an endpoint.
        const double ux = dx / length;
        const double uy = dy / length;
        const double along = (p.x - a.x) * ux + (p.y - a.y) * uy;
        const double clamped = std::max(0.0, std::min(length, along));
        const double closest_x = a.x + ux * clamped;
        const double closest_y = a.y + uy * clamped;
        return std::hypot(p.x - closest_x, p.y - closest_y) <= epsilon;
    }

    bool segmentsIntersect(const InRealm::Vec2& a, const InRealm::Vec2& b,
                           const InRealm::Vec2& c, const InRealm::Vec2& d,
                           double epsilon)
    {
        const double ab_length = std::hypot(b.x - a.x, b.y - a.y);
        const double cd_length = std::hypot(d.x - c.x, d.y - c.y);
        if (!std::isfinite(ab_length) || !std::isfinite(cd_length))
            return false;

        const double ab_c = ab_length > 0.0 ? cross(a, b, c) / ab_length : 0.0;
        const double ab_d = ab_length > 0.0 ? cross(a, b, d) / ab_length : 0.0;
        const double cd_a = cd_length > 0.0 ? cross(c, d, a) / cd_length : 0.0;
        const double cd_b = cd_length > 0.0 ? cross(c, d, b) / cd_length : 0.0;

        if (((ab_c > epsilon && ab_d < -epsilon) || (ab_c < -epsilon && ab_d > epsilon)) &&
            ((cd_a > epsilon && cd_b < -epsilon) || (cd_a < -epsilon && cd_b > epsilon)))
            return true;

        return onSegment(a, b, c, epsilon) || onSegment(a, b, d, epsilon) ||
               onSegment(c, d, a, epsilon) || onSegment(c, d, b, epsilon);
    }

    bool validBounds(const InRealm::Bounds3& b)
    {
        return std::isfinite(b.min_x) && std::isfinite(b.min_y) &&
               std::isfinite(b.min_z) && std::isfinite(b.max_x) &&
               std::isfinite(b.max_y) && std::isfinite(b.max_z) &&
               b.min_x <= b.max_x && b.min_y <= b.max_y && b.min_z <= b.max_z;
    }
}

namespace
{
    // Apple libc++ does not yet provide std::atomic<std::shared_ptr<T>>, and
    // C++20 deprecates the free std::atomic_* overloads for std::shared_ptr.
    // Guarding the active policy pointer with a mutex is portable across
    // MSVC, GCC/libstdc++, and Apple Clang/libc++ with zero warnings.
    std::mutex sActiveVisibilityPolicyMutex;
    std::shared_ptr<const InRealm::VisibilityPolicy> sActiveVisibilityPolicy;
}

namespace InRealm
{
    void setActiveVisibilityConfig(const VisibilityConfig& config)
    {
        auto policy = std::make_shared<VisibilityPolicy>(config);
        std::lock_guard<std::mutex> lock(sActiveVisibilityPolicyMutex);
        sActiveVisibilityPolicy = std::move(policy);
    }

    void clearActiveVisibilityConfig()
    {
        std::lock_guard<std::mutex> lock(sActiveVisibilityPolicyMutex);
        sActiveVisibilityPolicy.reset();
    }

    bool isObjectVisibleForActivePolicy(const Bounds3& bounds)
    {
        std::shared_ptr<const VisibilityPolicy> policy;
        {
            std::lock_guard<std::mutex> lock(sActiveVisibilityPolicyMutex);
            policy = sActiveVisibilityPolicy;
        }
        return !policy || policy->isObjectVisible(bounds);
    }

    bool isAvatarVisibleForActivePolicy(const Vec2& position, double z, bool is_self)
    {
        std::shared_ptr<const VisibilityPolicy> policy;
        {
            std::lock_guard<std::mutex> lock(sActiveVisibilityPolicyMutex);
            policy = sActiveVisibilityPolicy;
        }
        return !policy || policy->isAvatarVisible(position, z, is_self);
    }

    VisibilityPolicy::VisibilityPolicy(const VisibilityConfig& config)
        : mConfig(config)
    {
        if (!config.enabled)
        {
            mValid = true;
            return;
        }

        if (config.parcel_footprint.size() < 3 ||
            config.parcel_footprint.size() > MAX_PARCEL_VERTICES ||
            !std::isfinite(config.reference_plane_z) ||
            !std::isfinite(config.min_height_below) ||
            !std::isfinite(config.max_height_above) ||
            !std::isfinite(config.tolerance) ||
            config.min_height_below < 0.0 ||
            config.max_height_above < 0.0 ||
            config.tolerance < 0.0)
            return;

        for (const Vec2& point : config.parcel_footprint)
        {
            if (!std::isfinite(point.x) || !std::isfinite(point.y))
                return;
        }

        double twice_area = 0.0;
        const std::size_t count = config.parcel_footprint.size();
        for (std::size_t i = 0; i < count; ++i)
        {
            const Vec2& a = config.parcel_footprint[i];
            const Vec2& b = config.parcel_footprint[(i + 1) % count];
            twice_area += a.x * b.y - b.x * a.y;
        }
        if (!std::isfinite(twice_area) || std::abs(twice_area) <= MIN_AREA)
            return;

        // Reject self-intersecting polygons. Adjacent edges may share endpoints.
        for (std::size_t i = 0; i < count; ++i)
        {
            const std::size_t i_next = (i + 1) % count;
            for (std::size_t j = i + 1; j < count; ++j)
            {
                const std::size_t j_next = (j + 1) % count;
                if (i == j || i_next == j || j_next == i)
                    continue;
                if (segmentsIntersect(config.parcel_footprint[i],
                                      config.parcel_footprint[i_next],
                                      config.parcel_footprint[j],
                                      config.parcel_footprint[j_next],
                                      config.tolerance))
                    return;
            }
        }

        mMinZ = config.reference_plane_z - config.min_height_below;
        mMaxZ = config.reference_plane_z + config.max_height_above;
        if (!std::isfinite(mMinZ) || !std::isfinite(mMaxZ) || mMinZ > mMaxZ)
            return;

        mValid = true;
    }

    bool VisibilityPolicy::containsPoint(const Vec2& point) const
    {
        const double epsilon = mConfig.tolerance;
        bool inside = false;
        const std::size_t count = mConfig.parcel_footprint.size();

        for (std::size_t i = 0, j = count - 1; i < count; j = i++)
        {
            const Vec2& a = mConfig.parcel_footprint[j];
            const Vec2& b = mConfig.parcel_footprint[i];

            if (onSegment(a, b, point, epsilon))
                return true;

            const bool crosses = ((a.y > point.y) != (b.y > point.y)) &&
                (point.x < (b.x - a.x) * (point.y - a.y) /
                               ((b.y - a.y) == 0.0 ? 1.0 : (b.y - a.y)) + a.x);
            if (crosses)
                inside = !inside;
        }
        return inside;
    }

    bool VisibilityPolicy::intersectsParcel(const Bounds3& bounds) const
    {
        const double e = mConfig.tolerance;
        // Keep the object's actual AABB. Point/segment distance checks apply
        // the configured tolerance once; expanding the AABB as well would
        // effectively double the permitted boundary distance.
        const Vec2 corners[] = {
            { bounds.min_x, bounds.min_y }, { bounds.max_x, bounds.min_y },
            { bounds.max_x, bounds.max_y }, { bounds.min_x, bounds.max_y }
        };

        for (const Vec2& corner : corners)
            if (containsPoint(corner))
                return true;

        // A parcel vertex can lie inside the tolerance-expanded AABB even
        // when none of the AABB corners lies inside the parcel.
        for (const Vec2& vertex : mConfig.parcel_footprint)
        {
            const double dx = std::max(
                0.0, std::max(bounds.min_x - vertex.x, vertex.x - bounds.max_x));
            const double dy = std::max(
                0.0, std::max(bounds.min_y - vertex.y, vertex.y - bounds.max_y));
            if (std::hypot(dx, dy) <= e)
                return true;
        }

        const Vec2 rect[4] = {
            { bounds.min_x, bounds.min_y }, { bounds.max_x, bounds.min_y },
            { bounds.max_x, bounds.max_y }, { bounds.min_x, bounds.max_y }
        };
        const std::size_t count = mConfig.parcel_footprint.size();
        for (std::size_t i = 0; i < count; ++i)
        {
            const Vec2& a = mConfig.parcel_footprint[i];
            const Vec2& b = mConfig.parcel_footprint[(i + 1) % count];
            for (std::size_t j = 0; j < 4; ++j)
                if (segmentsIntersect(a, b, rect[j], rect[(j + 1) % 4], e))
                    return true;
        }
        return false;
    }

    bool VisibilityPolicy::isObjectVisible(const Bounds3& bounds) const
    {
        if (!isEnabled() || !validBounds(bounds))
            return true;

        const double e = mConfig.tolerance;
        if (bounds.max_z < mMinZ - e || bounds.min_z > mMaxZ + e)
            return false;

        return intersectsParcel(bounds);
    }

    bool VisibilityPolicy::isAvatarVisible(const Vec2& position, double z, bool is_self) const
    {
        if (is_self || !isEnabled() ||
            !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(z))
            return true;

        const double e = mConfig.tolerance;
        if (z < mMinZ - e || z > mMaxZ + e)
            return false;

        return containsPoint(position);
    }
}
