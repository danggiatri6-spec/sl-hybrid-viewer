/**
 * @file llinrealmvisibility.h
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

/**
 * @file llinrealmvisibility.h
 * @brief Read-only parcel/height visibility policy for the InRealm Viewer.
 *
 * This policy is deliberately independent of Agent, simulator, picking,
 * collision and drawable state. Invalid configuration always fails open.
 */
#ifndef LL_LLINREALMVISIBILITY_H
#define LL_LLINREALMVISIBILITY_H

#include <cstddef>
#include <cstdint>
#include <vector>

class LLDrawable;
class LLSD;

namespace InRealm
{
    struct Vec2
    {
        double x = 0.0;
        double y = 0.0;
    };

    struct Bounds3
    {
        double min_x = 0.0;
        double min_y = 0.0;
        double min_z = 0.0;
        double max_x = 0.0;
        double max_y = 0.0;
        double max_z = 0.0;
    };

    struct VisibilityConfig
    {
        bool enabled = false;
        std::vector<Vec2> parcel_footprint;
        double reference_plane_z = 0.0;
        double min_height_below = 0.0;
        double max_height_above = 0.0;
        double tolerance = 0.01;
    };

    /**
     * Immutable-by-convention visibility evaluator. Construct a new instance
     * when Scene metadata changes, then replace the active instance atomically.
     */
    class VisibilityPolicy
    {
    public:
        explicit VisibilityPolicy(const VisibilityConfig& config);

        bool isValid() const { return mValid; }
        bool isEnabled() const { return mValid && mConfig.enabled; }

        // Objects are visible when their XY bounds intersect the parcel and
        // their Z bounds intersect the configured vertical interval.
        bool isObjectVisible(const Bounds3& bounds) const;

        // Other avatars are tested by position. The local resident is exempt.
        bool isAvatarVisible(const Vec2& position, double z, bool is_self) const;

    private:
        VisibilityConfig mConfig;
        bool mValid = false;
        double mMinZ = 0.0;
        double mMaxZ = 0.0;

        bool intersectsParcel(const Bounds3& bounds) const;
        bool containsPoint(const Vec2& point) const;
    };

    // Atomically replace or clear the active Scene policy. Invalid configs
    // are accepted as fail-open policies and never hide SL content.
    void setActiveVisibilityConfig(const VisibilityConfig& config);
    void clearActiveVisibilityConfig();
    // Monotonic presentation-policy revision used by cached render channels.
    std::uint64_t getVisibilityRevision();
    bool isObjectVisibleForActivePolicy(const Bounds3& bounds);
    bool isAvatarVisibleForActivePolicy(const Vec2& position, double z, bool is_self);

    // Viewer-side adapter shared by live world Drawable submission and avatar HUD overlays.
    bool shouldRenderDrawable(const LLDrawable* drawable);

    // Read the `visibility` object from a Scene descriptor. Invalid or
    // missing metadata clears the active policy and therefore fails open.
    bool applyVisibilityConfigFromSceneDescriptor(const LLSD& descriptor);
}

#endif // LL_LLINREALMVISIBILITY_H
