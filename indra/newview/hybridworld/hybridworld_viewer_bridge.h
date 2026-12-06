#pragma once

#include "hybridworld_render_adapter.h"

class LLViewerObject;
class LLDrawInfo;

namespace hybridworld
{

class HybridWorldViewerBridge
{
public:
    static ObjectOwnershipDescriptor classifyObject(const LLViewerObject* vobj);
    static bool shouldRenderViewerObject(const LLViewerObject* vobj);
    static bool shouldRenderDrawInfo(const LLDrawInfo* info);
};

} // namespace hybridworld
