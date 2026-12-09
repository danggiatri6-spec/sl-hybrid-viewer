#include "llviewerprecompiledheaders.h"

#include "inrealm_parcel_identity.h"

#include <iomanip>
#include <sstream>

#include "llparcel.h"
#include "llviewerregion.h"

namespace inrealm
{

bool ParcelIdentity::isValid() const
{
    return !grid_id.empty() &&
           !region_id.isNull() &&
           !region_handle.empty() &&
           !parcel_id.isNull() &&
           parcel_local_id >= 0;
}

LLSD ParcelIdentity::toLLSD() const
{
    LLSD value;
    value["grid_id"] = grid_id;
    value["region_id"] = region_id.asString();
    value["region_handle"] = region_handle;
    value["parcel_id"] = parcel_id.asString();
    value["parcel_local_id"] = parcel_local_id;
    return value;
}

bool ParcelIdentityAdapter::capture(const LLViewerRegion* region,
                                    const LLParcel* parcel,
                                    const std::string& grid_id,
                                    ParcelIdentity& out)
{
    out = ParcelIdentity{};
    if (!region || !parcel || grid_id.empty())
    {
        return false;
    }

    out.grid_id = grid_id;
    out.region_id = region->getRegionID();
    std::ostringstream handle;
    handle << std::hex << std::nouppercase << region->getHandle();
    out.region_handle = handle.str();
    out.parcel_id = parcel->getID();
    out.parcel_local_id = parcel->getLocalID();

    return out.isValid();
}

} // namespace inrealm
