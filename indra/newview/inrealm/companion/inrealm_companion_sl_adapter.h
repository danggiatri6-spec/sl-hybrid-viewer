/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once
#include "inrealm_companion_types.h"
#include <boost/json/value.hpp>
#include <string_view>
namespace inrealm::companion{class InRealmCompanionSlAdapter{public:static void beginMobileStream();static void endMobileStream();static void restoreMobileViewport();static void applyMobileViewport(int,int);static void handleCommand(std::string_view,const boost::json::value&);static void applyMove(const MobileMoveCommand&);static void applyCamera(const MobileCameraCommand&);static void pick(const MobileTapPickCommand&);static void performObjectAction(const MobileObjectActionCommand&);static void sendChat(const MobileChatSendCommand&);static void sendFriendsList();static void refreshConnectionStatus();static void releaseAllControls();static void processFrameTick();};}
