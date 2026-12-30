/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

// Loopback-only (127.0.0.1) Companion transport used by the Firestorm Viewer to
// exchange validated touch-control commands and result events with the local
// Python stream Sidecar (CompanionLoopbackBridge HTTP protocol v1).
// - Never binds or connects to non-loopback addresses.
// - Requires X-InRealm-Companion-Token on every HTTP request.
// - Coroutines capture only shared_ptr<SharedState>, never raw `this`.

#include "inrealm_companion_bridge.h"
#include <cstdint>
#include <memory>
#include <string>

namespace inrealm::companion
{
class InRealmLocalLoopbackTransport final : public ICompanionTransport
{
public:
    explicit InRealmLocalLoopbackTransport(std::string token);
    ~InRealmLocalLoopbackTransport() override;

    InRealmLocalLoopbackTransport(const InRealmLocalLoopbackTransport&) = delete;
    InRealmLocalLoopbackTransport& operator=(const InRealmLocalLoopbackTransport&) = delete;

    bool start(uint16_t port) override;
    void stop() override;
    bool isConnected() const override;
    void sendJson(std::string_view json) override;
    void setCommandHandler(CommandHandler handler) override;
    static void drainMainThreadCommands();

private:
    struct SharedState;
    std::shared_ptr<SharedState> state_;
};
} // namespace inrealm::companion
