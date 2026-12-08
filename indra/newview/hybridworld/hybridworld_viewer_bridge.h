#pragma once

#include "hybridworld_render_adapter.h"

class LLViewerObject;
class LLSpatialGroup;
class LLDrawInfo;

namespace hybridworld
{

class HybridWorldViewerBridge
{
public:
    // Consume screen clicks while HybridWorld is active, even when no object is hit.
    static bool pickSceneAtScreen(int x, int y);
    // Apply the InRealm camera pose after the native SL camera update.
    static bool updateCamera();
    static ObjectOwnershipDescriptor classifyObject(const LLViewerObject* vobj);
    static bool shouldRenderViewerObject(const LLViewerObject* vobj);
    static bool shouldRenderSpatialGroup(LLSpatialGroup* group);
    static bool shouldRenderDrawInfo(LLSpatialGroup* group, const LLDrawInfo* info);
};

} // namespace hybridworld
