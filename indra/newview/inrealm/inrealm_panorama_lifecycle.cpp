/**
 * @file inrealm_panorama_lifecycle.cpp
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, Linden Research, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * $/LicenseInfo$
 */

#include "llviewerprecompiledheaders.h"

#include "inrealm_panorama_lifecycle.h"
#include "inrealm_parcel_visibility.h"

#include <algorithm>
#include <cctype>

namespace inrealm
{

std::uint64_t PanoramaLifecycle::beginResolve(const ParcelIdentity& identity)
{
    ++mGeneration;
    ParcelVisibilityPolicy::clear();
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

    ParcelVisibilityPolicy::setConfiguredParcel(mParcel);
    mState = PanoramaState::Active;
    return true;
}

void PanoramaLifecycle::fail(std::uint64_t generation)
{
    if (!isCurrent(generation))
    {
        return;
    }

    ParcelVisibilityPolicy::clear();
    mDescriptor = PanoramaDescriptor{};
    mState = PanoramaState::Failed;
}

void PanoramaLifecycle::disable()
{
    ++mGeneration;
    ParcelVisibilityPolicy::clear();
    mDescriptor = PanoramaDescriptor{};
    mParcel = ParcelIdentity{};
    mState = PanoramaState::Disabled;
}

} // namespace inrealm
