#include "llviewerprecompiledheaders.h"

#include "inrealm_panorama_lifecycle.h"

#include <algorithm>
#include <cctype>

namespace inrealm
{

std::uint64_t PanoramaLifecycle::beginResolve(const ParcelIdentity& identity)
{
    ++mGeneration;
    mDescriptor = PanoramaDescriptor{};
    mParcel = identity;
    mState = identity.isValid() ? PanoramaState::Resolving : PanoramaState::Failed;
    return mGeneration;
}

bool PanoramaLifecycle::validDescriptor(const PanoramaDescriptor& descriptor)
{
    if (descriptor.scene_id.empty() ||
        descriptor.revision_number == 0 ||
        descriptor.asset_path.empty() ||
        descriptor.media_type.empty() ||
        descriptor.asset_url.empty() ||
        descriptor.asset_url.front() != '/' ||
        descriptor.asset_url.rfind("/api/v1/delivery/assets/", 0) != 0 ||
        descriptor.sha256.size() != 64 ||
        descriptor.exposure <= 0.0 ||
        descriptor.exposure > 64.0)
    {
        return false;
    }

    return std::all_of(descriptor.sha256.begin(), descriptor.sha256.end(),
                       [](unsigned char c) { return std::isxdigit(c) != 0; });
}

bool PanoramaLifecycle::acceptDescriptor(std::uint64_t generation,
                                         const PanoramaDescriptor& descriptor)
{
    if (!isCurrent(generation) || mState != PanoramaState::Resolving ||
        !validDescriptor(descriptor))
    {
        return false;
    }

    mDescriptor = descriptor;
    mState = PanoramaState::Downloading;
    return true;
}

bool PanoramaLifecycle::markDownloaded(std::uint64_t generation, bool digest_verified)
{
    if (!isCurrent(generation) || mState != PanoramaState::Downloading)
    {
        return false;
    }

    if (!digest_verified)
    {
        mDescriptor = PanoramaDescriptor{};
        mState = PanoramaState::Failed;
        return false;
    }

    return true;
}

bool PanoramaLifecycle::markActive(std::uint64_t generation)
{
    if (!isCurrent(generation) || mState != PanoramaState::Downloading)
    {
        return false;
    }

    mState = PanoramaState::Active;
    return true;
}

void PanoramaLifecycle::fail(std::uint64_t generation)
{
    if (!isCurrent(generation))
    {
        return;
    }

    mDescriptor = PanoramaDescriptor{};
    mState = PanoramaState::Failed;
}

void PanoramaLifecycle::disable()
{
    ++mGeneration;
    mDescriptor = PanoramaDescriptor{};
    mParcel = ParcelIdentity{};
    mState = PanoramaState::Disabled;
}

} // namespace inrealm
