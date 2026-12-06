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
    static ObjectOwnershipDescriptor classifyObject(const LLViewerObject* vobj);
    static bool shouldRenderViewerObject(const LLViewerObject* vobj);
    static bool shouldRenderSpatialGroup(const LLSpatialGroup* group);
    static bool shouldRenderDrawInfo(const LLSpatialGroup* group, const LLDrawInfo* info);
};

} // namespace hybridworld
