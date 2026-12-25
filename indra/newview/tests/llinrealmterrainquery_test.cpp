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
#include "../llinrealmwatermesh.h"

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



    template<> template<>
    void inrealmterrainquery_object::test<17>()
    {
        InRealm::WaterBodyRegistry registry;
        InRealm::WaterBodyDefinition lake;
        lake.id = "lake-a";
        lake.type = InRealm::WaterBodyType::Lake;
        lake.boundary_kind = InRealm::WaterBoundaryKind::Ellipse;
        lake.center_x = 10.0;
        lake.center_y = -4.0;
        lake.radius_x = 8.0;
        lake.radius_y = 3.0;
        lake.surface_elevation_z = 6.5;
        lake.version = 12;
        ensure("valid lake ellipse registers", registry.upsert(lake));
        InRealm::WaterBodySample sample;
        ensure("point inside lake resolves", registry.resolveAt(12.0, -4.0, sample));
        ensure_equals("lake ID preserved", sample.id, std::string("lake-a"));
        ensure_equals("lake surface elevation preserved", sample.surface_elevation_z, 6.5);
        ensure_equals("lake version preserved", sample.version, static_cast<std::uint64_t>(12));
        ensure("point outside lake ellipse does not resolve",
            !registry.resolveAt(19.0, -4.0, sample));
    }

    template<> template<>
    void inrealmterrainquery_object::test<18>()
    {
        InRealm::WaterBodyRegistry registry;
        InRealm::WaterBodyDefinition stream;
        stream.id = "stream-main";
        stream.type = InRealm::WaterBodyType::Stream;
        stream.boundary_kind = InRealm::WaterBoundaryKind::RiverSpline;
        stream.spline = {
            {0.0, 0.0, 4.0, 6.0, 1.0},
            {10.0, 0.0, 2.0, 4.0, 3.0}
        };
        ensure("valid stream spline registers", registry.upsert(stream));
        InRealm::WaterBodySample sample;
        ensure("point within stream width resolves", registry.resolveAt(5.0, 1.0, sample));
        ensure_equals("stream surface interpolates along spline", sample.surface_elevation_z, 3.0);
        ensure_equals("stream flow speed interpolates along spline", sample.flow_speed_mps, 2.0);
        ensure_equals("stream direction follows spline", sample.flow_x, 1.0);
        ensure_equals("stream direction has no lateral component", sample.flow_y, 0.0);
        ensure("point outside stream width does not resolve",
            !registry.resolveAt(5.0, 4.0, sample));
    }

    template<> template<>
    void inrealmterrainquery_object::test<19>()
    {
        InRealm::WaterBodyRegistry registry;
        InRealm::WaterBodyDefinition ocean;
        ocean.id = "ocean";
        ocean.type = InRealm::WaterBodyType::Ocean;
        ocean.boundary_kind = InRealm::WaterBoundaryKind::Global;
        ocean.priority = 0;
        ensure("global ocean registers", registry.upsert(ocean));
        InRealm::WaterBodyDefinition lake;
        lake.id = "lake-priority";
        lake.type = InRealm::WaterBodyType::Lake;
        lake.boundary_kind = InRealm::WaterBoundaryKind::Ellipse;
        lake.radius_x = 5.0;
        lake.radius_y = 5.0;
        lake.priority = 10;
        lake.surface_elevation_z = 8.0;
        ensure("higher priority lake registers", registry.upsert(lake));
        InRealm::WaterBodySample sample;
        ensure("overlapping body resolves", registry.resolveAt(0.0, 0.0, sample));
        ensure_equals("higher priority local body wins", sample.id, std::string("lake-priority"));
    }

    template<> template<>
    void inrealmterrainquery_object::test<20>()
    {
        InRealm::WaterBodyRegistry registry;
        InRealm::WaterBodyDefinition large;
        large.id = "large";
        large.boundary_kind = InRealm::WaterBoundaryKind::Ellipse;
        large.radius_x = 10.0;
        large.radius_y = 10.0;
        large.priority = 5;
        ensure("large body registers", registry.upsert(large));
        InRealm::WaterBodyDefinition small = large;
        small.id = "small";
        small.radius_x = 2.0;
        small.radius_y = 2.0;
        ensure("small body registers", registry.upsert(small));
        InRealm::WaterBodySample sample;
        ensure("overlap point resolves", registry.resolveAt(0.0, 0.0, sample));
        ensure_equals("smaller footprint wins equal priority", sample.id, std::string("small"));
    }

    template<> template<>
    void inrealmterrainquery_object::test<21>()
    {
        InRealm::WaterBodyRegistry registry;
        InRealm::WaterBodyDefinition invalid;
        invalid.id = "bad-stream";
        invalid.boundary_kind = InRealm::WaterBoundaryKind::RiverSpline;
        invalid.spline = {
            {0.0, 0.0, 0.0, 0.0, 1.0},
            {5.0, 0.0, 0.0, 2.0, 1.0}
        };
        ensure("zero-width river segment rejected", !registry.upsert(invalid));
        InRealm::WaterBodySample sample;
        ensure("invalid water body is not visible", !registry.resolveAt(1.0, 0.0, sample));
    }

    template<> template<>
    void inrealmterrainquery_object::test<22>()
    {
        InRealm::WaterBodyRegistry water_bodies;
        InRealm::WaterBodyDefinition lake;
        lake.id = "deep-lake";
        lake.type = InRealm::WaterBodyType::Lake;
        lake.boundary_kind = InRealm::WaterBoundaryKind::Ellipse;
        lake.radius_x = 20.0;
        lake.radius_y = 20.0;
        lake.surface_elevation_z = 5.0;
        lake.version = 4;
        ensure("lake registers for derived depth query", water_bodies.upsert(lake));
        InRealm::HeightfieldTerrainProvider terrain(10.0);
        const std::vector<double> seabed(9, -15.0);
        ensure("seabed chunk loads", terrain.loadChunk(0, 0, 3, 5.0, seabed, 51));
        const InRealm::WaterDepthResult result =
            InRealm::queryWaterDepth(water_bodies, terrain, 5.0, 5.0);
        ensure("water body query reports submerged terrain", result.isSubmerged());
        ensure_equals("depth derives from registered surface and seabed", result.depth, 20.0);
        ensure_equals("water body identity propagated", result.water_body_id, std::string("deep-lake"));
        ensure_equals("water body version propagated", result.water_body_version,
            static_cast<std::uint64_t>(4));
        ensure_equals("terrain version propagated", result.terrain_version,
            static_cast<std::uint64_t>(51));
    }


    template<> template<>
    void inrealmterrainquery_object::test<23>()
    {
        const InRealm::WaterPoint3D gltf_point{12.0, 7.5, -4.0};
        const InRealm::WaterPoint3D realm_point =
            InRealm::convertGltfYUpToInRealmZUp(gltf_point);
        ensure_equals("water X coordinate preserved", realm_point.x, 12.0);
        ensure_equals("GLTF depth maps to InRealm horizontal Y", realm_point.y, 4.0);
        ensure_equals("GLTF Y elevation maps to InRealm Z", realm_point.z, 7.5);
    }


    template<> template<>
    void inrealmterrainquery_object::test<24>()
    {
        const std::string json = R"JSON({
          "runtime": {
            "schemaVersion": 1,
            "coordinateSystem": "inrealm_z_up",
            "bodies": [
              {
                "id": "ocean-global", "type": "ocean", "priority": 0,
                "version": 1, "surfaceElevationZ": 20,
                "boundary": { "kind": "global" }
              },
              {
                "id": "lake-01", "type": "lake", "priority": 10,
                "version": 3, "surfaceElevationZ": 26,
                "boundary": {
                  "kind": "ellipse", "centerX": 12, "centerY": 8,
                  "radiusX": 24, "radiusY": 18
                }
              },
              {
                "id": "stream-01", "type": "stream", "priority": 20,
                "version": 1, "surfaceElevationZ": 24,
                "boundary": {
                  "kind": "river-spline",
                  "points": [
                    { "x": 0, "y": 0, "surfaceElevationZ": 24, "widthMeters": 6, "flowSpeedMps": 2.5 },
                    { "x": 10, "y": 5, "surfaceElevationZ": 22, "widthMeters": 6, "flowSpeedMps": 2.5 }
                  ]
                }
              }
            ]
          }
        })JSON";
        InRealm::WaterBodyRegistry registry;
        std::string error;
        ensure("canonical Imago water runtime parses",
            InRealm::parseWaterRuntimeJson(json, registry, error));
        ensure("parser clears error on success", error.empty());
        ensure_equals("all water bodies loaded", registry.size(), static_cast<std::size_t>(3));

        InRealm::WaterBodySample sample;
        ensure("lake position uses canonical Viewer coordinates",
            registry.resolveAt(12.0, 8.0, sample));
        ensure_equals("lake ID loaded", sample.id, std::string("lake-01"));
        ensure_equals("lake surface Z loaded", sample.surface_elevation_z, 26.0);

        ensure("stream centerline resolves", registry.resolveAt(5.0, 2.5, sample));
        ensure_equals("stream surface interpolated", sample.surface_elevation_z, 23.0);
        ensure_equals("stream flow speed loaded", sample.flow_speed_mps, 2.5);
    }

    template<> template<>
    void inrealmterrainquery_object::test<25>()
    {
        InRealm::WaterBodyRegistry registry;
        InRealm::WaterBodyDefinition existing;
        existing.id = "keep-existing";
        existing.boundary_kind = InRealm::WaterBoundaryKind::Global;
        ensure("existing registry seeded", registry.upsert(existing));

        const std::string invalid_json = R"JSON({
          "runtime": {
            "schemaVersion": 1,
            "coordinateSystem": "gltf_y_up",
            "bodies": []
          }
        })JSON";
        std::string error;
        ensure("unsupported coordinate frame is rejected",
            !InRealm::parseWaterRuntimeJson(invalid_json, registry, error));
        ensure("parser returns a useful error", !error.empty());
        ensure_equals("failed parse does not clear active water", registry.size(),
            static_cast<std::size_t>(1));
        InRealm::WaterBodySample sample;
        ensure("previous water remains available after failed parse",
            registry.resolveAt(0.0, 0.0, sample));
        ensure_equals("previous water identity preserved", sample.id, std::string("keep-existing"));
    }


    template<> template<>
    void inrealmterrainquery_object::test<26>()
    {
        const std::string duplicate_ids = R"JSON({
          "runtime": {
            "schemaVersion": 1,
            "coordinateSystem": "inrealm_z_up",
            "bodies": [
              {
                "id": "same-id", "type": "lake", "priority": 1,
                "version": 1, "surfaceElevationZ": 2,
                "boundary": {
                  "kind": "ellipse", "centerX": 0, "centerY": 0,
                  "radiusX": 4, "radiusY": 4
                }
              },
              {
                "id": "same-id", "type": "pool", "priority": 2,
                "version": 1, "surfaceElevationZ": 3,
                "boundary": {
                  "kind": "ellipse", "centerX": 0, "centerY": 0,
                  "radiusX": 2, "radiusY": 2
                }
              }
            ]
          }
        })JSON";
        InRealm::WaterBodyRegistry registry;
        std::string error;
        ensure("duplicate water body IDs are rejected",
            !InRealm::parseWaterRuntimeJson(duplicate_ids, registry, error));
        ensure("duplicate ID error is explicit", error.find("duplicate water body ID") != std::string::npos);
        ensure_equals("invalid duplicate set does not partially populate registry",
            registry.size(), static_cast<std::size_t>(0));
    }


    template<> template<>
    void inrealmterrainquery_object::test<27>()
    {
        InRealm::WaterBodyDefinition lake;
        lake.id = "lake-ellipse";
        lake.type = InRealm::WaterBodyType::Lake;
        lake.boundary_kind = InRealm::WaterBoundaryKind::Ellipse;
        lake.center_x = 10.0;
        lake.center_y = 20.0;
        lake.radius_x = 8.0;
        lake.radius_y = 4.0;
        lake.surface_elevation_z = 6.5;
        InRealm::WaterSurfaceMesh mesh;
        InRealm::WaterMeshBuildOptions options;
        std::string error;
        ensure("ellipse mesh builds", InRealm::buildWaterSurfaceMesh(lake, mesh, options, error));
        ensure_equals("ellipse center plus ring vertices", mesh.vertices.size(), static_cast<std::size_t>(97));
        ensure_equals("ellipse fan triangle indices", mesh.indices.size(), static_cast<std::size_t>(96 * 3));
        ensure_equals("ellipse water elevation", mesh.vertices.front().z, 6.5);
        ensure_equals("ellipse mesh identity", mesh.body_id, std::string("lake-ellipse"));
    }

    template<> template<>
    void inrealmterrainquery_object::test<28>()
    {
        InRealm::WaterBodyDefinition lake;
        lake.id = "irregular-lake";
        lake.type = InRealm::WaterBodyType::Lake;
        lake.boundary_kind = InRealm::WaterBoundaryKind::Polygon;
        lake.surface_elevation_z = 3.0;
        lake.polygon = {{0, 0}, {6, 0}, {6, 2}, {3, 1}, {0, 2}};
        InRealm::WaterSurfaceMesh mesh;
        InRealm::WaterMeshBuildOptions options;
        std::string error;
        ensure("concave polygon mesh builds", InRealm::buildWaterSurfaceMesh(lake, mesh, options, error));
        ensure_equals("polygon preserves authored boundary vertices", mesh.vertices.size(), static_cast<std::size_t>(5));
        ensure_equals("concave polygon triangulates to n-2 triangles", mesh.indices.size(), static_cast<std::size_t>(9));
        ensure("polygon indices stay in range",
            std::all_of(mesh.indices.begin(), mesh.indices.end(),
                [&mesh](std::uint32_t index) { return index < mesh.vertices.size(); }));
    }

    template<> template<>
    void inrealmterrainquery_object::test<29>()
    {
        InRealm::WaterBodyDefinition river;
        river.id = "river-ribbon";
        river.type = InRealm::WaterBodyType::Stream;
        river.boundary_kind = InRealm::WaterBoundaryKind::RiverSpline;
        river.spline = {
            {0.0, 0.0, 5.0, 4.0, 1.0},
            {10.0, 0.0, 4.5, 6.0, 2.0},
            {15.0, 8.0, 4.0, 5.0, 2.5}
        };
        InRealm::WaterSurfaceMesh mesh;
        InRealm::WaterMeshBuildOptions options;
        std::string error;
        ensure("river ribbon mesh builds", InRealm::buildWaterSurfaceMesh(river, mesh, options, error));
        ensure_equals("eight smooth subdivisions per control segment", mesh.vertices.size(), static_cast<std::size_t>(34));
        ensure_equals("two triangles per smooth river segment", mesh.indices.size(), static_cast<std::size_t>(96));
        ensure("river mesh preserves per-station elevation",
            mesh.vertices.front().z == 5.0 && mesh.vertices.back().z == 4.0);
    }

    template<> template<>
    void inrealmterrainquery_object::test<30>()
    {
        InRealm::WaterBodyDefinition invalid;
        invalid.id = "invalid-polygon";
        invalid.type = InRealm::WaterBodyType::Lake;
        invalid.boundary_kind = InRealm::WaterBoundaryKind::Polygon;
        invalid.polygon = {{0, 0}, {1, 1}, {2, 2}};
        InRealm::WaterSurfaceMesh mesh;
        InRealm::WaterMeshBuildOptions options;
        std::string error;
        ensure("degenerate polygon is rejected",
            !InRealm::buildWaterSurfaceMesh(invalid, mesh, options, error));
        ensure("mesh remains empty after failed build", mesh.empty());
        ensure("failure provides a diagnostic", !error.empty());
    }


    template<> template<>
    void inrealmterrainquery_object::test<31>()
    {
        const std::string waterfall_json = R"JSON({
          "runtime": {
            "schemaVersion": 1,
            "coordinateSystem": "inrealm_z_up",
            "bodies": [],
            "waterfalls": [{
              "id": "fall-01",
              "sourceStreamId": "stream-01",
              "top": { "x": 10, "y": 4, "z": 30 },
              "bottom": { "x": 10.2, "y": 4.1, "z": 24 },
              "widthMeters": 5,
              "dropHeightMeters": 6,
              "flowSpeedMps": 2.2,
              "mistEnabled": true
            }]
          }
        })JSON";
        InRealm::WaterBodyRegistry registry;
        std::string error;
        ensure("waterfall runtime parses", InRealm::parseWaterRuntimeJson(waterfall_json, registry, error));
        ensure_equals("waterfall enters registry", registry.size(), static_cast<std::size_t>(1));
        const auto bodies = registry.snapshot();
        ensure_equals("waterfall body type", static_cast<int>(bodies[0].type),
            static_cast<int>(InRealm::WaterBodyType::Waterfall));
        ensure_equals("waterfall top elevation", bodies[0].waterfall_top.z, 30.0);
        ensure_equals("waterfall drop height", bodies[0].waterfall_drop_height_meters, 6.0);
        InRealm::WaterBodySample sample;
        ensure("vertical waterfall is not a horizontal swim surface",
            !registry.resolveAt(10.0, 4.0, sample));
    }

    template<> template<>
    void inrealmterrainquery_object::test<32>()
    {
        InRealm::WaterBodyDefinition waterfall;
        waterfall.id = "fall-curtain";
        waterfall.type = InRealm::WaterBodyType::Waterfall;
        waterfall.boundary_kind = InRealm::WaterBoundaryKind::WaterfallCurtain;
        waterfall.waterfall_top = {10.0, 4.0, 30.0};
        waterfall.waterfall_bottom = {10.2, 4.1, 24.0};
        waterfall.waterfall_width_meters = 5.0;
        waterfall.waterfall_drop_height_meters = 6.0;
        waterfall.waterfall_flow_speed_mps = 2.2;
        InRealm::WaterSurfaceMesh mesh;
        InRealm::WaterMeshBuildOptions options;
        std::string error;
        ensure("waterfall curtain mesh builds",
            InRealm::buildWaterSurfaceMesh(waterfall, mesh, options, error));
        ensure_equals("waterfall is a four-corner curtain", mesh.vertices.size(), static_cast<std::size_t>(4));
        ensure_equals("waterfall is two triangles", mesh.indices.size(), static_cast<std::size_t>(6));
        ensure_equals("waterfall top elevation preserved", mesh.vertices[0].z, 30.0);
        ensure_equals("waterfall bottom elevation preserved", mesh.vertices[2].z, 24.0);
    }

}
