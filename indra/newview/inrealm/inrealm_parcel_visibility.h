#pragma once

#include "inrealm_parcel_identity.h"

class LLViewerObject;

namespace inrealm
{

// Local-only visibility policy. It never changes Simulator state or object transforms.
class ParcelVisibilityPolicy
{
public:
    static void setConfiguredParcel(const ParcelIdentity& identity);
    static void clear();

    static bool isEnabled();
    static bool isOrdinaryWorldObject(const LLViewerObject* object);
    static bool shouldApplyTo(const LLViewerObject* object);
    static bool shouldRender(const LLViewerObject* object);
    static bool isConfiguredParcelCurrent();
};

} // namespace inrealm
