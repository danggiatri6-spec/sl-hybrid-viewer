#pragma once

#include <string>

#include "llsd.h"
#include "lluuid.h"

class LLParcel;
class LLViewerRegion;

namespace inrealm
{

// Read-only identity for the parcel currently reported by the SL Viewer.
// This type deliberately contains no Avatar pose, movement, or simulator state.
struct ParcelIdentity
{
    std::string grid_id;
    LLUUID region_id;
    std::string region_handle;
    LLUUID parcel_id;
    S32 parcel_local_id = -1;

    bool isValid() const;
    LLSD toLLSD() const;
};

class ParcelIdentityAdapter
{
public:
    // Captures identity from existing SL Viewer objects. It never mutates them.
    static bool captureCurrent(ParcelIdentity& out);\n\n    static bool capture(const LLViewerRegion* region,
                        const LLParcel* parcel,
                        const std::string& grid_id,
                        ParcelIdentity& out);
};

} // namespace inrealm
