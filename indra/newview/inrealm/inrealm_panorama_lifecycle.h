/**
 * @file inrealm_panorama_lifecycle.h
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

#pragma once

#include <cstdint>
#include <string>

#include "inrealm_parcel_identity.h"

namespace inrealm
{

enum class PanoramaState
{
    Disabled,
    Resolving,
    Downloading,
    Active,
    Failed
};

struct PanoramaDescriptor
{
    std::string scene_id;
    std::uint32_t revision_number = 0;
    std::string asset_path;
    std::string sha256;
    std::string media_type;
    std::string asset_url;
    double rotation_degrees = 0.0;
    double exposure = 1.0;
};

class PanoramaLifecycle
{
public:
    // Starts a new parcel resolve and invalidates all callbacks from older requests.
    std::uint64_t beginResolve(const ParcelIdentity& identity);

    // Accepts a descriptor only for the currently resolving generation.
    bool acceptDescriptor(std::uint64_t generation, const PanoramaDescriptor& descriptor);

    // Digest verification and texture creation are separate steps; only a verified
    // download may advance to the render-thread activation step.
    bool markDownloaded(std::uint64_t generation, bool digest_verified);
    bool markActive(std::uint64_t generation);

    // Any failure returns the caller to ordinary SL environment rendering.
    void fail(std::uint64_t generation);
    void disable();

    PanoramaState state() const { return mState; }
    std::uint64_t generation() const { return mGeneration; }
    const ParcelIdentity& parcel() const { return mParcel; }
    const PanoramaDescriptor& descriptor() const { return mDescriptor; }

private:
    static bool validDescriptor(const PanoramaDescriptor& descriptor);
    bool isCurrent(std::uint64_t generation) const { return generation == mGeneration; }

    PanoramaState mState = PanoramaState::Disabled;
    std::uint64_t mGeneration = 0;
    ParcelIdentity mParcel;
    PanoramaDescriptor mDescriptor;
};

} // namespace inrealm
