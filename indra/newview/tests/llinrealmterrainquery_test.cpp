/**
 * @file llinrealmterrainquery_test.cpp
 * @brief Unit tests for InRealm scene-local terrain and derived water depth.
 *
 * $LicenseInfo:firstyear=2001&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2010, Linden Research, Inc.
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU Lesser General Public License for more details.
 * $/LicenseInfo$
 */

#include "linden_common.h"
#include "../test/lltut.h"
#include "../llinrealmterrainquery.h"

#include <limits>

class TestTerrainProvider : public InRealm::TerrainProvider
{
public:
    InRealm::TerrainSample sampleAt(double scene_x, double scene_y) const override
    {
        ++sample_count;
        last_x = scene_x;
        last_y = scene_y;
        return InRealm::TerrainSample::loaded(scene_x - scene_y, 19);
    }

    mutable int sample_count = 0;
    mutable double last_x = 0.0;
    mutable double last_y = 0.0;
};

namespace tut
{
    struct inrealmterrainquery_data
    {
    };

    typedef test_group<inrealmterrainquery_data> inrealmterrainquery_test_group;
    typedef inrealmterrainquery_test_group::object inrealmterrainquery_object;
    tut::inrealmterrainquery_test_group inrealmterrainquery("InRealmTerrainQuery");

    template<> template<>
    void inrealmterrainquery_object::test<1>()
    {
        const InRealm::TerrainSample terrain = InRealm::TerrainSample::loaded(-42.5, 7);
        ensure("negative elevation remains available", terrain.isUsable());
        ensure_equals("negative elevation preserved", terrain.elevation, -42.5);
        ensure_equals("terrain version preserved", terrain.version, static_cast<std::uint64_t>(7));
    }

    template<> template<>
    void inrealmterrainquery_object::test<2>()
    {
        const InRealm::TerrainSample terrain = InRealm::TerrainSample::unavailable();
        const InRealm::WaterDepthResult result = InRealm::queryWaterDepth(true, 10.0, terrain);
        ensure("unloaded terrain is not treated as zero", !result.isKnown());
        ensure_equals("unloaded terrain has no fabricated depth", result.depth, 0.0);
        ensure("unloaded terrain status explicit",
            result.status == InRealm::WaterDepthStatus::TerrainUnavailable);
    }

    template<> template<>
    void inrealmterrainquery_object::test<3>()
    {
        const InRealm::TerrainSample seabed = InRealm::TerrainSample::loaded(-25.0, 11);
        const InRealm::WaterDepthResult result = InRealm::queryWaterDepth(true, 5.0, seabed);
        ensure("submerged point classified", result.isSubmerged());
        ensure_equals("depth derived from water surface minus seabed", result.depth, 30.0);
        ensure_equals("depth result carries terrain version", result.terrain_version,
            static_cast<std::uint64_t>(11));
    }

    template<> template<>
    void inrealmterrainquery_object::test<4>()
    {
        const InRealm::TerrainSample terrain = InRealm::TerrainSample::loaded(12.0, 2);
        const InRealm::WaterDepthResult result = InRealm::queryWaterDepth(true, 5.0, terrain);
        ensure("terrain above water is not submerged",
            result.status == InRealm::WaterDepthStatus::AboveSurface);
        ensure_equals("above-surface depth clamps to zero", result.depth, 0.0);
    }

    template<> template<>
    void inrealmterrainquery_object::test<5>()
    {
        const InRealm::TerrainSample terrain = InRealm::TerrainSample::loaded(-8.0, 3);
        const InRealm::WaterDepthResult result = InRealm::queryWaterDepth(false, 5.0, terrain);
        ensure("outside boundary is not submerged",
            result.status == InRealm::WaterDepthStatus::OutsideBoundary);
        ensure_equals("outside boundary has zero reported depth", result.depth, 0.0);
    }

    template<> template<>
    void inrealmterrainquery_object::test<6>()
    {
        const InRealm::TerrainSample invalid =
            InRealm::TerrainSample::loaded(std::numeric_limits<double>::quiet_NaN(), 4);
        ensure("non-finite elevation rejected", !invalid.isUsable());
    }
    template<> template<>
    void inrealmterrainquery_object::test<7>()
    {
        TestTerrainProvider provider;
        const InRealm::WaterDepthResult result =
            InRealm::queryWaterDepth(true, 20.0, provider, 3.0, 1.0);
        ensure("scene-local provider sample used", provider.sample_count == 1);
        ensure_equals("scene X forwarded", provider.last_x, 3.0);
        ensure_equals("scene Y forwarded", provider.last_y, 1.0);
        ensure("provider terrain is used to derive depth", result.isSubmerged());
        ensure_equals("derived depth uses provider elevation", result.depth, 18.0);
        ensure_equals("provider terrain version propagated", result.terrain_version,
            static_cast<std::uint64_t>(19));
    }

    template<> template<>
    void inrealmterrainquery_object::test<8>()
    {
        TestTerrainProvider provider;
        const InRealm::WaterDepthResult result =
            InRealm::queryWaterDepth(false, 20.0, provider, 3.0, 1.0);
        ensure("outside boundary does not query terrain", provider.sample_count == 0);
        ensure("outside boundary is reported",
            result.status == InRealm::WaterDepthStatus::OutsideBoundary);
    }

}
