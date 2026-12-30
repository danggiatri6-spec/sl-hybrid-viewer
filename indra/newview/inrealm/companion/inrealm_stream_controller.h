/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */
#pragma once

#include <string>

namespace inrealm::companion
{
class InRealmStreamController
{
public:
    static InRealmStreamController& instance();
    bool handleChatCommand(const std::string& text);
    void stop();
    std::string statusSummary() const;

private:
    InRealmStreamController() = default;
    bool start(const std::string& options, std::string& detail);
};
}
