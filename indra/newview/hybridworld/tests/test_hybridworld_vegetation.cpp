#include "../hybridworld_vegetation.h"

#include <cassert>
#include <cmath>
#include <iostream>

using namespace hybridworld;

static void testPalmGenerationIsDeterministic()
{
    PlantSpeciesDefinition species;
    species.species_id = "tropical.coconut_palm_test";
    species.generator = PlantGeneratorType::Palm;
    species.height = {8.0f, 10.0f};
    species.frond_count = 11;
    species.frond_leaflet_pairs = 16;

    GeneratedPlant a, b, c;
    std::string error;
    assert(generatePlant(species, 1234567, a, error));
    assert(generatePlant(species, 1234567, b, error));
    assert(generatePlant(species, 7654321, c, error));
    assert(!a.branches.empty());
    assert(!a.foliage.empty());
    assert(a.branches.size() == b.branches.size());
    assert(a.foliage.size() == b.foliage.size());
    assert(a.branches.front().end.z == b.branches.front().end.z);
    assert(a.branches.front().end.z != c.branches.front().end.z);
    assert(a.bounds_max.z > a.bounds_min.z);

    PlantRenderMesh mesh;
    assert(buildPlantRenderMesh(a, mesh, error));
    assert(!mesh.vertices.empty());
    assert(!mesh.indices.empty());
    assert(mesh.indices.size() % 3 == 0);
    for (const auto& vertex : mesh.vertices)
    {
        assert(std::isfinite(vertex.position.x));
        assert(std::isfinite(vertex.position.y));
        assert(std::isfinite(vertex.position.z));
        assert(vertex.wind_weight >= 0.0f && vertex.wind_weight <= 1.0f);
    }
}

static void testRecursiveBranchingGenerator()
{
    PlantSpeciesDefinition species;
    species.species_id = "tropical.rain_tree_test";
    species.generator = PlantGeneratorType::RecursiveBranching;
    species.height = {9.0f, 9.0f};
    species.branch_count = 4;
    species.recursion_depth = 3;
    species.branch_length = 2.8f;

    GeneratedPlant plant;
    std::string error;
    assert(generatePlant(species, 42, plant, error));
    assert(plant.branches.size() > 1);
    assert(!plant.foliage.empty());
    assert(std::isfinite(plant.bounds_max.x));
    assert(std::isfinite(plant.bounds_max.y));
    assert(std::isfinite(plant.bounds_max.z));

    PlantRenderMesh mesh;
    assert(buildPlantRenderMesh(plant, mesh, error));
    assert(mesh.vertices.size() > plant.branches.size());
    assert(mesh.indices.size() >= plant.branches.size() * 6);
}

static void testRejectsUnsafeComplexityAndDimensions()
{
    PlantSpeciesDefinition species;
    species.species_id = "bad.species";
    species.branch_count = 9;
    std::string error;
    assert(!validatePlantSpeciesDefinition(species, error));

    species.branch_count = 5;
    species.height = {12.0f, 10.0f};
    assert(!validatePlantSpeciesDefinition(species, error));
}

int main()
{
    testPalmGenerationIsDeterministic();
    testRecursiveBranchingGenerator();
    testRejectsUnsafeComplexityAndDimensions();
    std::cout << "InRealm vegetation tests passed\n";
    return 0;
}