/**
 * @file llinrealmterrainquery_test.cpp
 * @brief Unit tests for InRealm scene-local terrain and derived water depth.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer integration for the Second Life Viewer.
 * Copyright (C) 2026, InRealm contributors.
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

    template<> template<>
    void inrealmterrainquery_object::test<9>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> heights = {
            0.0, 5.0, 10.0,
            5.0, 10.0, 15.0,
            10.0, 15.0, 20.0
        };
        ensure("valid terrain chunk loads",
            terrain.loadChunk(0, 0, 3, 5.0, heights, 21));
        const InRealm::TerrainSample sample = terrain.sampleAt(2.5, 2.5);
        ensure("loaded chunk returns usable height", sample.isUsable());
        ensure_equals("heightfield uses bilinear interpolation", sample.elevation, 5.0);
        ensure_equals("loaded chunk version returned", sample.version,
            static_cast<std::uint64_t>(21));
    }

    template<> template<>
    void inrealmterrainquery_object::test<10>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> negative_heights(9, -12.0);
        ensure("negative-coordinate chunk loads",
            terrain.loadChunk(-1, -1, 3, 5.0, negative_heights, 22));
        const InRealm::TerrainSample sample = terrain.sampleAt(-5.0, -5.0);
        ensure("negative scene coordinates resolve to negative chunk",
            sample.isUsable());
        ensure_equals("negative terrain elevation retained", sample.elevation, -12.0);
    }

    template<> template<>
    void inrealmterrainquery_object::test<11>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> first_version(9, -5.0);
        const std::vector<double> second_version(9, -15.0);
        ensure("initial chunk loads",
            terrain.loadChunk(0, 0, 3, 5.0, first_version, 30));
        ensure_equals("initial height available", terrain.sampleAt(5.0, 5.0).elevation, -5.0);
        ensure("chunk replacement succeeds",
            terrain.loadChunk(0, 0, 3, 5.0, second_version, 31));
        const InRealm::TerrainSample replaced = terrain.sampleAt(5.0, 5.0);
        ensure_equals("replacement height visible", replaced.elevation, -15.0);
        ensure_equals("replacement version visible", replaced.version,
            static_cast<std::uint64_t>(31));
        ensure("chunk unload succeeds", terrain.unloadChunk(0, 0));
        ensure("unloaded chunk returns unavailable",
            !terrain.sampleAt(5.0, 5.0).isUsable());
    }

    template<> template<>
    void inrealmterrainquery_object::test<12>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> edge_heights(9, 42.0);
        ensure("adjacent chunk loads",
            terrain.loadChunk(1, 0, 3, 5.0, edge_heights, 40));
        const InRealm::TerrainSample edge = terrain.sampleAt(10.0, 5.0);
        ensure("exact chunk boundary resolves to adjacent chunk", edge.isUsable());
        ensure_equals("adjacent chunk boundary elevation", edge.elevation, 42.0);
    }

    template<> template<>
    void inrealmterrainquery_object::test<13>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> invalid_heights = {
            1.0, 1.0, 1.0,
            1.0, std::numeric_limits<double>::quiet_NaN(), 1.0,
            1.0, 1.0, 1.0
        };
        ensure("chunk containing non-finite elevation is rejected",
            !terrain.loadChunk(0, 0, 3, 5.0, invalid_heights, 41));
        ensure("rejected chunk remains unavailable",
            !terrain.sampleAt(5.0, 5.0).isUsable());
    }


    template<> template<>
    void inrealmterrainquery_object::test<14>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> first_bottom(9, -5.0);
        const std::vector<double> edited_bottom(9, -15.0);
        ensure("initial seabed chunk loads",
            terrain.loadChunk(0, 0, 3, 5.0, first_bottom, 50));
        const InRealm::WaterDepthResult initial =
            InRealm::queryWaterDepth(true, 5.0, terrain, 5.0, 5.0);
        ensure_equals("initial depth derived from seabed", initial.depth, 10.0);
        ensure("seabed edit replaces terrain chunk",
            terrain.loadChunk(0, 0, 3, 5.0, edited_bottom, 51));
        const InRealm::WaterDepthResult after_edit =
            InRealm::queryWaterDepth(true, 5.0, terrain, 5.0, 5.0);
        ensure_equals("water depth follows edited seabed", after_edit.depth, 20.0);
        ensure_equals("water depth reports new terrain version", after_edit.terrain_version,
            static_cast<std::uint64_t>(51));
    }


    template<> template<>
    void inrealmterrainquery_object::test<15>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> heights(9, 3.0);
        ensure("chunk with mismatched world span is rejected",
            !terrain.loadChunk(0, 0, 3, 4.0, heights, 60));
        ensure("mismatched chunk remains unavailable",
            !terrain.sampleAt(5.0, 5.0).isUsable());
        ensure("chunk with wrong sample count is rejected",
            !terrain.loadChunk(0, 0, 3, 5.0, std::vector<double>(8, 3.0), 61));
    }


    template<> template<>
    void inrealmterrainquery_object::test<16>()
    {
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        InRealm::TerrainChunkData chunk;
        chunk.chunk_x = -1;
        chunk.chunk_y = 2;
        chunk.samples_per_side = 2;
        chunk.chunk_world_size = 10.0;
        chunk.sample_spacing = 10.0;
        chunk.elevations = {-7.0, -7.0, -17.0, -17.0};
        chunk.version = 63;

        ensure("API-shaped terrain payload loads",
            terrain.loadChunk(chunk));
        const InRealm::TerrainSample sample = terrain.sampleAt(-5.0, 25.0);
        ensure("API payload sample available", sample.isUsable());
        ensure_equals("API payload elevation decoded", sample.elevation, -12.0);
        ensure_equals("API payload version preserved", sample.version,
            static_cast<std::uint64_t>(63));
    }


}
