#pragma once
#include "inrealm_companion_types.h"
#include <boost/json/value.hpp>
#include <string_view>
namespace hybridworld::companion{class InRealmCompanionSlAdapter{public:static void handleCommand(std::string_view,const boost::json::value&);static void applyMove(const MobileMoveCommand&);static void applyCamera(const MobileCameraCommand&);static void pick(const MobileTapPickCommand&);static void performObjectAction(const MobileObjectActionCommand&);static void sendChat(const MobileChatSendCommand&);static void toggleInRealm(bool);static void setQuality(StreamQualityPreset);static void refreshConnectionStatus();static void releaseAllControls();static void processFrameTick();};}