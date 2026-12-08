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
    static ObjectOwnershipDescriptor classifyObject(const LLViewerObject* vobj);
    static bool shouldRenderViewerObject(const LLViewerObject* vobj);
    static bool shouldRenderSpatialGroup(LLSpatialGroup* group);
    static bool shouldRenderDrawInfo(LLSpatialGroup* group, const LLDrawInfo* info);
};

} // namespace hybridworld
