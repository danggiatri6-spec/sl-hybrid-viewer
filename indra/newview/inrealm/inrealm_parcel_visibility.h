#pragma once

#include "inrealm_parcel_identity.h"

class LLViewerObject;
class LLViewerRegion;
class LLVector3;

namespace inrealm
{

// Local-only visibility policy. It never changes Simulator state or object transforms.
class ParcelVisibilityPolicy
{
public:
    static void setConfiguredParcel(const ParcelIdentity& identity);
    static void clear();

    static bool isEnabled();
    static void refresh();
    static bool isOrdinaryWorldObject(const LLViewerObject* object);
    static bool shouldApplyTo(const LLViewerObject* object);
    static bool shouldRender(const LLViewerObject* object);
    static bool isConfiguredParcelCurrent();
    static bool isTerrainFilteringActive();
    static bool isPositionInsideConfiguredParcel(const LLViewerRegion* region, const LLVector3& region_position);
};

} // namespace inrealm
