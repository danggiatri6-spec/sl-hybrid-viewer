/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once
#include "inrealm_companion_types.h"
#include "inrealm_companion_control_policy.h"
#include <boost/json/value.hpp>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
namespace inrealm::companion {
using CommandHandler=std::function<void(std::string_view,const boost::json::value&)>;
class ICompanionTransport { public: virtual ~ICompanionTransport()=default; virtual bool start(uint16_t)=0; virtual void stop()=0; virtual bool isConnected() const=0; virtual void sendJson(std::string_view)=0; virtual void setCommandHandler(CommandHandler)=0; };
class NullCompanionTransport final:public ICompanionTransport { public: bool start(uint16_t) override{return false;} void stop() override{} bool isConnected() const override{return false;} void sendJson(std::string_view) override{} void setCommandHandler(CommandHandler) override{} };
class InRealmCompanionBridge {
public:
 static InRealmCompanionBridge& getInstance(); ViewerControlMode controlMode()const{return mode_;} bool isMobileStreamActive()const{return mode_==ViewerControlMode::MobileWebStream;} bool isConnected()const{return transport_->isConnected();}
 void setControlMode(ViewerControlMode m); void setTransport(std::unique_ptr<ICompanionTransport>); void setCommandHandler(CommandHandler); bool startTransport(uint16_t); void stopTransport(); bool handleIncomingJson(std::string_view);
 void onMove(const MobileMoveCommand&); void onCamera(const MobileCameraCommand&); void onTapPick(const MobileTapPickCommand&); void onObjectAction(const MobileObjectActionCommand&); void onSendChat(const MobileChatSendCommand&); void onToggleInRealm(bool); void onSetQuality(StreamQualityPreset);
 void pushWorldState(const CompanionWorldState&); void pushAvatarState(bool sitting, bool mouselook); void pushChatEvent(const CompanionChatEvent&); void pushRadarSnapshot(const std::vector<CompanionRadarEntry>&); void pushPickResult(const CompanionPickResult&); void pushFriendsList(const boost::json::array&);
 static std::string serializeMessage(std::string_view,const boost::json::value&); static bool parseMessage(std::string_view,std::string&,boost::json::value&);
private: InRealmCompanionBridge(); void dispatch(std::string_view,const boost::json::value&); void send(std::string_view,const boost::json::value&);
 ViewerControlMode mode_{ViewerControlMode::DesktopLocal}; NullCompanionTransport null_; std::unique_ptr<ICompanionTransport> owned_; ICompanionTransport* transport_{&null_}; CommandHandler handler_;
 policy::ControlRateLimiter rate_limiter_;
};
}
