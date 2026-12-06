#pragma once

#include "hybridworld_input_router.h"
#include "hybridworld_sync_protocol.h"
#include "hybridworld_types.h"
#include <cstdint>
#include <string>
#include <vector>

namespace hybridworld
{

// Pluggable world scene backend (e.g., experimental glTF, custom binary, streaming terrain, etc.)
class IWorldSceneProvider
{
public:
    virtual ~IWorldSceneProvider() = default;

    virtual bool loadScene(const std::string& resource_uri, bool convert_y_up_to_z_up, std::string& out_error) = 0;
    virtual void unloadScene() = 0;
    virtual bool isLoaded() const = 0;
    virtual const std::string& getScenePath() const = 0;

#ifndef HYBRIDWORLD_STANDALONE
    virtual void renderOpaque(bool unlit = false) = 0;
    virtual void renderAlpha(bool unlit = false) = 0;
#endif
};

// Pluggable locomotion / physics backend (e.g., simple kinematic controller, Jolt, server-driven, etc.)
class ILocomotionProvider
{
public:
    virtual ~ILocomotionProvider() = default;

    virtual void reset(const HWVec3& spawn_pos, float yaw_rad = 0.0f) = 0;
    virtual void step(float dt_sec, const MovementInputState& input) = 0;
    virtual HybridTransform getTransform() const = 0;
    virtual MotionState getMotionState() const = 0;
    virtual bool isGrounded() const = 0;
};

// Pluggable multiplayer sync backend (e.g., WebSocket, QUIC, custom protocol, disabled/offline, etc.)
class ISyncProvider
{
public:
    virtual ~ISyncProvider() = default;

    virtual bool connectAsync(const std::string& endpoint, uint16_t port) = 0;
    virtual void disconnect() = 0;
    virtual bool isConnected() const = 0;
    virtual void sendState(const SyncStatePacket& pkt) = 0;
    virtual std::vector<SyncStatePacket> pollIncoming() = 0;
};

} // namespace hybridworld
