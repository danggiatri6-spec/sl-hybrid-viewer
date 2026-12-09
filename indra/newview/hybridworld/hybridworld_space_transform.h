/**
 * @file
 * @brief InRealm HybridWorld source code
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm HybridWorld Source Code
 * Copyright (C) 2026 InRealm contributors.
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

#pragma once

#include "hybridworld_types.h"
#include <cmath>

namespace hybridworld
{

// Defines one immutable coordinate frame for a HybridWorld instance.
// world_to_sl_scale is the number of SL metres represented by one realm unit.
class HybridWorldSpaceTransform
{
public:
    HybridWorldSpaceTransform() = default;

    HybridWorldSpaceTransform(const HybridTransform& sl_anchor, float world_to_sl_scale = 1.0f)
        : mAnchor(sl_anchor), mScale(world_to_sl_scale)
    {
        mValid = std::isfinite(mScale) && mScale > 1e-6f &&
                 finite(mAnchor.position) && normalize(mAnchor.rotation);
    }

    bool isValid() const { return mValid; }
    const HybridTransform& getAnchor() const { return mAnchor; }
    float getScale() const { return mScale; }

    bool realmToSL(const HybridTransform& realm, HybridTransform& sl) const
    {
        if (!mValid || !finite(realm.position) || !validQuaternion(realm.rotation)) return false;
        sl.position = mAnchor.position + rotate(realm.position * mScale, mAnchor.rotation);
        sl.rotation = multiply(mAnchor.rotation, normalized(realm.rotation));
        return true;
    }

    bool slToRealm(const HybridTransform& sl, HybridTransform& realm) const
    {
        if (!mValid || !finite(sl.position) || !validQuaternion(sl.rotation)) return false;
        const HWQuat inverse_anchor = conjugate(mAnchor.rotation);
        realm.position = rotate(sl.position - mAnchor.position, inverse_anchor) * (1.0f / mScale);
        realm.rotation = multiply(inverse_anchor, normalized(sl.rotation));
        return true;
    }

    bool realmDirectionToSL(const HWVec3& direction, HWVec3& sl_direction) const
    {
        if (!mValid) return false;
        sl_direction = rotate(direction, mAnchor.rotation);
        return true;
    }

    bool slDirectionToRealm(const HWVec3& direction, HWVec3& realm_direction) const
    {
        if (!mValid) return false;
        realm_direction = rotate(direction, conjugate(mAnchor.rotation));
        return true;
    }

    // Convert a ray and its maximum range between SL presentation units and
    // InRealm scene-local units. Direction is rotated but not scaled; range is.
    bool slRayToRealm(const HybridWorldRay& sl_ray, float sl_max_distance,
                      HybridWorldRay& realm_ray, float& realm_max_distance) const
    {
        if (!mValid || !finite(sl_ray.origin) || !finite(sl_ray.direction) ||
            !std::isfinite(sl_max_distance) || sl_max_distance <= 0.0f ||
            sl_ray.direction.lengthSquared() <= 1e-12f) return false;
        HybridTransform sl_origin;
        sl_origin.position = sl_ray.origin;
        if (!slToRealm(sl_origin, sl_origin) ||
            !slDirectionToRealm(sl_ray.direction, realm_ray.direction)) return false;
        realm_ray.origin = sl_origin.position;
        realm_max_distance = sl_max_distance / mScale;
        return std::isfinite(realm_max_distance) && realm_max_distance > 0.0f;
    }

    bool realmRayToSL(const HybridWorldRay& realm_ray, float realm_max_distance,
                      HybridWorldRay& sl_ray, float& sl_max_distance) const
    {
        if (!mValid || !finite(realm_ray.origin) || !finite(realm_ray.direction) ||
            !std::isfinite(realm_max_distance) || realm_max_distance <= 0.0f ||
            realm_ray.direction.lengthSquared() <= 1e-12f) return false;
        HybridTransform realm_origin;
        realm_origin.position = realm_ray.origin;
        if (!realmToSL(realm_origin, realm_origin) ||
            !realmDirectionToSL(realm_ray.direction, sl_ray.direction)) return false;
        sl_ray.origin = realm_origin.position;
        sl_max_distance = realm_max_distance * mScale;
        return std::isfinite(sl_max_distance) && sl_max_distance > 0.0f;
    }

    // Convert raycast hit metadata along with its position, normal, and range.
    bool realmRayHitToSL(const HybridWorldRayHit& realm_hit, HybridWorldRayHit& sl_hit) const
    {
        if (!mValid || !finite(realm_hit.world_position) || !finite(realm_hit.world_normal) ||
            !std::isfinite(realm_hit.distance) || realm_hit.distance < 0.0f ||
            realm_hit.world_normal.lengthSquared() <= 1e-12f) return false;
        HybridTransform realm_point;
        realm_point.position = realm_hit.world_position;
        HybridWorldRayHit converted = realm_hit;
        if (!realmToSL(realm_point, realm_point) ||
            !realmDirectionToSL(realm_hit.world_normal, converted.world_normal)) return false;
        converted.world_position = realm_point.position;
        converted.world_normal = converted.world_normal * (1.0f / converted.world_normal.length());
        converted.distance = realm_hit.distance * mScale;
        if (!std::isfinite(converted.distance)) return false;
        sl_hit = converted;
        return true;
    }

    bool slRayHitToRealm(const HybridWorldRayHit& sl_hit, HybridWorldRayHit& realm_hit) const
    {
        if (!mValid || !finite(sl_hit.world_position) || !finite(sl_hit.world_normal) ||
            !std::isfinite(sl_hit.distance) || sl_hit.distance < 0.0f ||
            sl_hit.world_normal.lengthSquared() <= 1e-12f) return false;
        HybridTransform sl_point;
        sl_point.position = sl_hit.world_position;
        HybridWorldRayHit converted = sl_hit;
        if (!slToRealm(sl_point, sl_point) ||
            !slDirectionToRealm(sl_hit.world_normal, converted.world_normal)) return false;
        converted.world_position = sl_point.position;
        converted.world_normal = converted.world_normal * (1.0f / converted.world_normal.length());
        converted.distance = sl_hit.distance / mScale;
        if (!std::isfinite(converted.distance)) return false;
        realm_hit = converted;
        return true;
    }

private:
    static bool finite(const HWVec3& v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    static bool validQuaternion(const HWQuat& q)
    {
        const float length_sq = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
        return std::isfinite(length_sq) && length_sq > 1e-12f;
    }

    static HWQuat normalized(const HWQuat& q)
    {
        const float length_sq = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
        if (!std::isfinite(length_sq) || length_sq <= 1e-12f) return HWQuat{};
        const float inv_length = 1.0f / std::sqrt(length_sq);
        return {q.x*inv_length, q.y*inv_length, q.z*inv_length, q.w*inv_length};
    }

    static bool normalize(HWQuat& q)
    {
        const float length_sq = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
        if (!std::isfinite(length_sq) || length_sq <= 1e-12f) return false;
        const float inv_length = 1.0f / std::sqrt(length_sq);
        q = {q.x*inv_length, q.y*inv_length, q.z*inv_length, q.w*inv_length};
        return true;
    }

    static HWQuat conjugate(const HWQuat& q) { return {-q.x, -q.y, -q.z, q.w}; }

    static HWQuat multiply(const HWQuat& a, const HWQuat& b)
    {
        return {
            a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y,
            a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x,
            a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w,
            a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z
        };
    }

    static HWVec3 rotate(const HWVec3& v, const HWQuat& q)
    {
        const HWQuat p{v.x, v.y, v.z, 0.0f};
        const HWQuat r = multiply(multiply(q, p), conjugate(q));
        return {r.x, r.y, r.z};
    }

    HybridTransform mAnchor{};
    float mScale = 1.0f;
    bool mValid = false;
};

} // namespace hybridworld
