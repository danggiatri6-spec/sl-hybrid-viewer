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
#include <algorithm>
#include <cmath>

namespace hybridworld
{

enum class HybridWorldCameraMode
{
    FirstPerson,
    ThirdPerson
};

struct HybridWorldCameraPose
{
    HWVec3 position;
    HWVec3 focus;
    float yaw = 0.0f;
    float pitch = 0.0f;
    float distance = 0.0f;
};

// Renderer-independent camera rig. All inputs and outputs use InRealm
// scene-local coordinates; the Viewer bridge is responsible for mapping the
// resulting pose into its presentation frame.
class HybridWorldCameraRig
{
public:
    void reset(float initial_yaw = 0.0f)
    {
        mMode = HybridWorldCameraMode::ThirdPerson;
        mOrbitYaw = std::isfinite(initial_yaw) ? wrapAngle(initial_yaw) : 0.0f;
        mPitch = 0.28f;
        mDistance = 4.0f;
        mCollisionDistance = mDistance;
    }

    HybridWorldCameraRig() { reset(); }

    void setMode(HybridWorldCameraMode mode) { mMode = mode; }
    HybridWorldCameraMode getMode() const { return mMode; }

    void orbit(float yaw_delta, float pitch_delta)
    {
        if (!std::isfinite(yaw_delta) || !std::isfinite(pitch_delta)) return;
        mOrbitYaw = wrapAngle(mOrbitYaw + yaw_delta);
        mPitch = std::clamp(mPitch + pitch_delta, -1.15f, 1.15f);
    }

    void zoom(float distance_delta)
    {
        if (!std::isfinite(distance_delta)) return;
        mDistance = std::clamp(mDistance + distance_delta, 1.25f, 12.0f);
        mCollisionDistance = std::min(mCollisionDistance, mDistance);
    }

    // The collision solver supplies the unobstructed distance along the
    // camera boom. Invalid or negative distances collapse safely to zero.
    void setCollisionDistance(float distance)
    {
        mCollisionDistance = std::isfinite(distance)
            ? std::clamp(distance, 0.0f, mDistance)
            : 0.0f;
    }

    float getDesiredDistance() const { return mDistance; }
    float getEffectiveDistance() const { return mMode == HybridWorldCameraMode::FirstPerson ? 0.0f : mCollisionDistance; }

    float getViewYaw(const HybridTransform& /*avatar*/) const
    {
        // Camera yaw is world-relative and deliberately independent of the
        // avatar body yaw, so body turning cannot make the view chase itself.
        return mOrbitYaw;
    }

    HybridWorldCameraPose buildPose(const HybridTransform& avatar, float eye_height = 1.55f) const
    {
        const float yaw = getViewYaw(avatar);
        const HWVec3 focus{avatar.position.x, avatar.position.y, avatar.position.z + eye_height};

        HybridWorldCameraPose pose;
        pose.focus = focus;
        pose.yaw = yaw;
        pose.pitch = mPitch;
        pose.distance = getEffectiveDistance();
        if (mMode == HybridWorldCameraMode::FirstPerson)
        {
            // Keep a non-zero view direction: updateCameraLocation expects a
            // camera origin and a distinct focus point, even in first person.
            pose.position = focus;
            pose.focus = {
                focus.x + std::cos(yaw) * std::cos(mPitch),
                focus.y + std::sin(yaw) * std::cos(mPitch),
                focus.z + std::sin(mPitch)
            };
            pose.distance = 0.0f;
            return pose;
        }

        const float horizontal = pose.distance * std::cos(mPitch);
        pose.position = {
            focus.x - std::cos(yaw) * horizontal,
            focus.y - std::sin(yaw) * horizontal,
            focus.z + pose.distance * std::sin(mPitch)
        };
        return pose;
    }

private:
    static float wrapAngle(float angle)
    {
        constexpr float two_pi = 6.2831853071795864769f;
        while (angle > 3.14159265358979323846f) angle -= two_pi;
        while (angle < -3.14159265358979323846f) angle += two_pi;
        return angle;
    }

    HybridWorldCameraMode mMode = HybridWorldCameraMode::ThirdPerson;
    float mOrbitYaw = 0.0f;
    float mPitch = 0.28f;
    float mDistance = 4.0f;
    float mCollisionDistance = 4.0f;
};

} // namespace hybridworld
