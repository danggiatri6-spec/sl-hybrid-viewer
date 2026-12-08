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
    void reset()
    {
        mMode = HybridWorldCameraMode::ThirdPerson;
        mOrbitYaw = 0.0f;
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

    float getViewYaw(const HybridTransform& avatar) const
    {
        const float qx = avatar.rotation.x;
        const float qy = avatar.rotation.y;
        const float qz = avatar.rotation.z;
        const float qw = avatar.rotation.w;
        const float base_yaw = std::atan2(2.0f * (qw*qz + qx*qy),
                                          1.0f - 2.0f * (qy*qy + qz*qz));
        return wrapAngle(base_yaw + mOrbitYaw);
    }

    HybridWorldCameraPose buildPose(const HybridTransform& avatar, float eye_height = 1.55f) const
    {
        const float qx = avatar.rotation.x;
        const float qy = avatar.rotation.y;
        const float qz = avatar.rotation.z;
        const float qw = avatar.rotation.w;
        const float base_yaw = std::atan2(2.0f * (qw*qz + qx*qy),
                                          1.0f - 2.0f * (qy*qy + qz*qz));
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
