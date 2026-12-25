/**
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, SL Hybrid Viewer contributors.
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
 *
 * $/LicenseInfo$
 */

#include "hybridworld_object.h"

#include <cmath>

namespace hybridworld
{

bool isValidHybridWorldObjectId(const std::string& id)
{
    // Accept canonical UUID text only; identity is allocated by InRealm, not by the Viewer.
    if (id.size() != 36) return false;
    for (size_t i = 0; i < id.size(); ++i)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (id[i] != '-') return false;
        }
        else
        {
            const char c = id[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
                return false;
        }
    }
    return true;
}

bool isValidHybridWorldObjectTransform(const HybridWorldObjectTransform& t)
{
    const HWVec3& p = t.position;
    const HWVec3& s = t.scale;
    const HWQuat& q = t.rotation;
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
        !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w))
        return false;
    const float norm = q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w;
    return norm > 0.000001f && norm < 1000000.0f &&
           std::abs(p.x) <= 100000.0f && std::abs(p.y) <= 100000.0f &&
           std::abs(p.z) <= 100000.0f &&
           std::isfinite(s.x) && std::isfinite(s.y) && std::isfinite(s.z) &&
           s.x > 0.0001f && s.y > 0.0001f && s.z > 0.0001f &&
           s.x <= 10000.0f && s.y <= 10000.0f && s.z <= 10000.0f;
}

bool isValidHybridWorldMaterial(const HybridWorldMaterial& material)
{
    for (float component : material.base_color)
    {
        if (!std::isfinite(component) || component < 0.0f || component > 1.0f)
            return false;
    }
    if (!std::isfinite(material.metallic_factor) || material.metallic_factor < 0.0f || material.metallic_factor > 1.0f ||
        !std::isfinite(material.roughness_factor) || material.roughness_factor < 0.0f || material.roughness_factor > 1.0f ||
        !std::isfinite(material.alpha_cutoff) || material.alpha_cutoff < 0.0f || material.alpha_cutoff > 1.0f)
        return false;
    if (material.alpha_mode != HybridWorldAlphaMode::Opaque &&
        material.alpha_mode != HybridWorldAlphaMode::Mask &&
        material.alpha_mode != HybridWorldAlphaMode::Blend)
        return false;
    return material.base_color_texture_uri.empty() ||
           isApprovedHybridWorldAssetUri(material.base_color_texture_uri);
}

bool isApprovedHybridWorldAssetUri(const std::string& uri)
{
    if (uri.empty() || uri.size() > 2048) return false;
    // Initial allowlist: HTTPS remote assets or explicitly managed inrealm:// references.
    if (uri.compare(0, 8, "https://") != 0 && uri.compare(0, 10, "inrealm://") != 0)
        return false;
    for (unsigned char c : uri)
    {
        if (c <= 0x20 || c == 0x7f) return false;
    }
    return true;
}

bool isValidHybridWorldObject(const HybridWorldObject& object)
{
    if (!isValidHybridWorldObjectId(object.id) ||
        !isValidHybridWorldObjectTransform(object.transform) ||
        object.revision == 0 ||
        !isValidHybridWorldMaterial(object.material))
        return false;

    switch (object.kind)
    {
        case HybridWorldObjectKind::Primitive:
            return object.asset_uri.empty() &&
                (object.primitive_shape == HybridWorldPrimitiveShape::Box ||
                 object.primitive_shape == HybridWorldPrimitiveShape::Sphere ||
                 object.primitive_shape == HybridWorldPrimitiveShape::Cylinder ||
                 object.primitive_shape == HybridWorldPrimitiveShape::Cone ||
                 object.primitive_shape == HybridWorldPrimitiveShape::Torus);
        case HybridWorldObjectKind::GltfInstance:
            return isApprovedHybridWorldAssetUri(object.asset_uri);
        default:
            return false;
    }
}

} // namespace hybridworld
