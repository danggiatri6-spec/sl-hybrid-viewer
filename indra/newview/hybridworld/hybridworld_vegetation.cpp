#include "hybridworld_vegetation.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace hybridworld
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTau = 6.28318530717958647692f;

struct PlantRng
{
    explicit PlantRng(uint64_t value) : state(value ? value : 0x9e3779b97f4a7c15ULL) {}

    uint32_t next()
    {
        // xorshift64*: compact, deterministic, and independent of std::rand().
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return static_cast<uint32_t>((state * 2685821657736338717ULL) >> 32);
    }

    float unit() { return static_cast<float>(next()) / 4294967295.0f; }
    float signedUnit() { return unit() * 2.0f - 1.0f; }
    float range(float a, float b) { return a + (b - a) * unit(); }

    uint64_t state;
};

HWVec3 add(const HWVec3& a, const HWVec3& b) { return a + b; }
HWVec3 scale(const HWVec3& v, float s) { return v * s; }
float dot(const HWVec3& a, const HWVec3& b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
HWVec3 cross(const HWVec3& a, const HWVec3& b)
{
    return HWVec3(a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x);
}
HWVec3 normalized(const HWVec3& v)
{
    const float length = v.length();
    return length > 0.00001f ? scale(v, 1.0f / length) : HWVec3(0.0f, 0.0f, 1.0f);
}
HWVec3 lerp(const HWVec3& a, const HWVec3& b, float t)
{
    return add(scale(a, 1.0f-t), scale(b, t));
}

void includePoint(GeneratedPlant& plant, const HWVec3& p, float padding = 0.0f)
{
    plant.bounds_min.x = std::min(plant.bounds_min.x, p.x-padding);
    plant.bounds_min.y = std::min(plant.bounds_min.y, p.y-padding);
    plant.bounds_min.z = std::min(plant.bounds_min.z, p.z-padding);
    plant.bounds_max.x = std::max(plant.bounds_max.x, p.x+padding);
    plant.bounds_max.y = std::max(plant.bounds_max.y, p.y+padding);
    plant.bounds_max.z = std::max(plant.bounds_max.z, p.z+padding);
}

void addBranch(GeneratedPlant& plant, const HWVec3& a, const HWVec3& b,
               float radius_a, float radius_b, uint8_t generation)
{
    plant.branches.push_back({a, b, radius_a, radius_b, generation});
    includePoint(plant, a, radius_a);
    includePoint(plant, b, radius_b);
}

void addLeafCard(GeneratedPlant& plant, const HWVec3& center, const HWVec3& direction,
                 float length, float width, float roll, uint8_t generation)
{
    plant.foliage.push_back({center, normalized(direction), length, width, roll, generation});
    includePoint(plant, center, std::max(length, width) * 0.5f);
}

void generateBranchLevel(const PlantSpeciesDefinition& species, PlantRng& rng,
                         GeneratedPlant& plant, const HWVec3& start,
                         const HWVec3& direction_value, float length, float radius,
                         uint8_t generation, float phase)
{
    if (generation > species.recursion_depth || length < 0.08f || radius < 0.004f)
        return;

    const HWVec3 direction = normalized(direction_value);
    const HWVec3 end = add(start, scale(direction, length));
    const float end_radius = radius * species.branch_taper;
    addBranch(plant, start, end, radius, end_radius, generation);

    // Leaf clusters are distributed along terminal and sub-terminal branches,
    // rather than represented as a single sphere/canopy blob.
    const int base_leaf_count = generation >= species.recursion_depth ? 5 : 2;
    const int leaf_count = std::max(1, static_cast<int>(std::round(base_leaf_count * species.foliage_density)));
    for (int i = 0; i < leaf_count; ++i)
    {
        const float t = 0.48f + 0.48f * (static_cast<float>(i) / std::max(1, leaf_count-1));
        const HWVec3 center = lerp(start, end, t);
        const float angle = phase + static_cast<float>(i) * 2.39996323f + rng.signedUnit()*0.16f;
        HWVec3 side(std::cos(angle), std::sin(angle), 0.28f + rng.signedUnit()*0.12f);
        addLeafCard(plant, center, side, length*0.34f, length*0.12f,
                    rng.range(-0.18f, 0.18f), generation);
    }

    if (generation == species.recursion_depth) return;

    const uint8_t children = std::max<uint8_t>(2, species.branch_count);
    const HWVec3 reference = std::fabs(direction.z) > 0.92f
        ? HWVec3(1.0f, 0.0f, 0.0f) : HWVec3(0.0f, 0.0f, 1.0f);
    const HWVec3 tangent = normalized(cross(direction, reference));
    const HWVec3 bitangent = normalized(cross(direction, tangent));

    for (uint8_t i = 0; i < children; ++i)
    {
        const float angle = phase + kTau * static_cast<float>(i) / children
                            + rng.signedUnit() * species.branch_noise;
        const float spread = 0.48f + 0.22f * rng.unit();
        HWVec3 radial = add(scale(tangent, std::cos(angle)), scale(bitangent, std::sin(angle)));
        HWVec3 child_direction = normalized(add(scale(direction, 1.0f-species.branch_droop),
                                                   scale(radial, spread)));
        child_direction.z -= species.branch_droop * 0.55f;
        child_direction = normalized(child_direction);
        const float child_length = length * species.branch_scale_step * rng.range(0.88f, 1.12f);
        generateBranchLevel(species, rng, plant, end, child_direction, child_length,
                            end_radius * 0.78f, static_cast<uint8_t>(generation+1),
                            angle + species.branch_twist);
    }
}

void generatePalm(const PlantSpeciesDefinition& species, PlantRng& rng,
                  GeneratedPlant& plant)
{
    const float height = rng.range(species.height.min, species.height.max);
    const int trunk_segments = 18;
    const HWVec3 base(0.0f, 0.0f, 0.0f);
    HWVec3 previous = base;
    const float lean_x = rng.signedUnit() * species.trunk_curve;
    const float lean_y = rng.signedUnit() * species.trunk_curve;

    for (int i = 1; i <= trunk_segments; ++i)
    {
        const float t = static_cast<float>(i) / trunk_segments;
        HWVec3 current(lean_x*t*t, lean_y*t*t, height*t);
        const float r0 = species.trunk_radius * (1.0f - (1.0f-species.trunk_taper)*(t-1.0f/trunk_segments));
        const float r1 = species.trunk_radius * (1.0f - (1.0f-species.trunk_taper)*t);
        addBranch(plant, previous, current, r0, r1, 0);
        previous = current;
    }

    const HWVec3 crown(lean_x, lean_y, height);
    const uint8_t count = std::max<uint8_t>(5, species.frond_count);
    for (uint8_t i = 0; i < count; ++i)
    {
        const float azimuth = kTau * static_cast<float>(i) / count + rng.signedUnit()*0.12f;
        const float elevation = rng.range(-0.18f, 0.28f);
        const HWVec3 radial(std::cos(azimuth), std::sin(azimuth), 0.0f);
        const HWVec3 initial = normalized(add(scale(radial, std::cos(elevation)),
                                              HWVec3(0.0f, 0.0f, std::sin(elevation))));
        const float frond_length = species.frond_length * rng.range(0.88f, 1.12f);
        const int rachis_segments = 12;
        HWVec3 prior = crown;
        for (int s = 1; s <= rachis_segments; ++s)
        {
            const float t = static_cast<float>(s) / rachis_segments;
            const float down = species.frond_drop * t * t;
            const float curl = species.frond_curl * std::sin(t*kPi);
            HWVec3 p = add(crown, scale(initial, frond_length*t));
            p.z -= frond_length * down * 0.22f;
            p = add(p, scale(HWVec3(-std::sin(azimuth), std::cos(azimuth), 0.0f), curl*t));
            addBranch(plant, prior, p, 0.055f*(1.0f-t)+0.012f, 0.012f, 1);
            prior = p;

            if (s >= 2)
            {
                const HWVec3 side = normalized(cross(initial, HWVec3(0.0f,0.0f,1.0f)));
                const int pairs = std::max(4, std::min(96, static_cast<int>(std::round(species.frond_leaflet_pairs * species.foliage_density))));
                for (int j = 0; j < pairs; ++j)
                {
                    const float lt = static_cast<float>(j) / pairs;
                    const float pos = lt * frond_length;
                    if (pos < frond_length*(t-1.0f/rachis_segments) || pos > frond_length*t) continue;
                    const float leaflet_len = (0.18f + 0.42f*std::sin(lt*kPi)) * frond_length / 4.0f;
                    HWVec3 attachment = add(crown, scale(initial, pos));
                    attachment.z -= frond_length * species.frond_drop * lt * lt * 0.22f;
                    attachment = add(attachment, scale(HWVec3(-std::sin(azimuth), std::cos(azimuth), 0.0f),
                                                       species.frond_curl * std::sin(lt*kPi) * lt));
                    for (int sign : {-1, 1})
                    {
                        HWVec3 leaf_dir = add(scale(side, static_cast<float>(sign)*0.82f),
                                              scale(initial, 0.22f));
                        leaf_dir.z -= 0.22f + species.frond_drop*lt;
                        addLeafCard(plant, attachment, leaf_dir, leaflet_len,
                                    species.leaflet_width, azimuth, 2);
                    }
                }
            }
        }
        addLeafCard(plant, add(crown, scale(initial, frond_length*0.55f)),
                    initial, frond_length*0.75f, 0.22f, azimuth, 1);
    }
}
} // namespace

bool validatePlantSpeciesDefinition(const PlantSpeciesDefinition& species, std::string& out_error)
{
    if (species.schema_version != 1) { out_error = "Unsupported plant species schema_version"; return false; }
    if (species.species_id.empty() || species.species_id.size() > 128)
    { out_error = "species_id must contain 1..128 characters"; return false; }
    if (!std::isfinite(species.height.min) || !std::isfinite(species.height.max)
        || species.height.min <= 0.1f || species.height.max < species.height.min || species.height.max > 200.0f)
    { out_error = "Invalid species height range"; return false; }
    if (!std::isfinite(species.trunk_radius) || species.trunk_radius <= 0.005f || species.trunk_radius > 10.0f)
    { out_error = "Invalid trunk_radius"; return false; }
    if (species.branch_count < 2 || species.branch_count > 8 || species.recursion_depth < 1 || species.recursion_depth > 4)
    { out_error = "branch_count must be 2..8 and recursion_depth must be 1..4"; return false; }
    if (!std::isfinite(species.trunk_taper) || species.trunk_taper <= 0.1f || species.trunk_taper > 1.0f
        || !std::isfinite(species.trunk_curve) || species.trunk_curve < 0.0f || species.trunk_curve > 0.5f)
    { out_error = "Invalid trunk taper or curve"; return false; }
    if (!std::isfinite(species.branch_length) || species.branch_length <= 0.05f
        || !std::isfinite(species.branch_droop) || species.branch_droop < 0.0f || species.branch_droop > 1.0f
        || !std::isfinite(species.branch_twist)
        || !std::isfinite(species.branch_noise) || species.branch_noise < 0.0f || species.branch_noise > 1.0f)
    { out_error = "Invalid recursive branching parameters"; return false; }
    if (species.frond_count < 5 || species.frond_count > 32 || species.frond_leaflet_pairs < 8 || species.frond_leaflet_pairs > 48)
    { out_error = "Palm frond counts are outside supported limits"; return false; }
    if (!std::isfinite(species.frond_length) || species.frond_length <= 0.1f
        || !std::isfinite(species.frond_drop) || species.frond_drop < 0.0f || species.frond_drop > 1.0f
        || !std::isfinite(species.frond_curl) || species.frond_curl < 0.0f || species.frond_curl > 1.0f
        || !std::isfinite(species.leaflet_width) || species.leaflet_width <= 0.0f)
    { out_error = "Invalid palm frond parameters"; return false; }
    if (!std::isfinite(species.wind_trunk_stiffness) || species.wind_trunk_stiffness < 0.0f || species.wind_trunk_stiffness > 1.0f
        || !std::isfinite(species.wind_branch_stiffness) || species.wind_branch_stiffness < 0.0f || species.wind_branch_stiffness > 1.0f
        || !std::isfinite(species.wind_leaf_stiffness) || species.wind_leaf_stiffness < 0.0f || species.wind_leaf_stiffness > 1.0f)
    { out_error = "Wind stiffness values must be within 0..1"; return false; }
    if (species.branch_scale_step <= 0.2f || species.branch_scale_step >= 0.95f
        || species.branch_taper <= 0.2f || species.branch_taper >= 1.0f)
    { out_error = "Branch scale and taper must be within safe ranges"; return false; }
    if (!std::isfinite(species.foliage_density) || species.foliage_density < 0.1f || species.foliage_density > 3.0f)
    { out_error = "foliage_density must be within 0.1..3.0"; return false; }
    out_error.clear();
    return true;
}

bool generatePlant(const PlantSpeciesDefinition& species, uint64_t seed,
                   GeneratedPlant& out_plant, std::string& out_error)
{
    if (!validatePlantSpeciesDefinition(species, out_error)) return false;

    GeneratedPlant generated;
    generated.species_id = species.species_id;
    generated.seed = seed;
    generated.bounds_min = HWVec3(std::numeric_limits<float>::max(),
                                  std::numeric_limits<float>::max(),
                                  std::numeric_limits<float>::max());
    generated.bounds_max = HWVec3(std::numeric_limits<float>::lowest(),
                                  std::numeric_limits<float>::lowest(),
                                  std::numeric_limits<float>::lowest());
    PlantRng rng(seed);

    if (species.generator == PlantGeneratorType::Palm)
    {
        generatePalm(species, rng, generated);
    }
    else
    {
        const float height = rng.range(species.height.min, species.height.max);
        const HWVec3 base(0.0f, 0.0f, 0.0f);
        const HWVec3 crown(0.0f, 0.0f, height);
        addBranch(generated, base, crown, species.trunk_radius,
                  species.trunk_radius*species.trunk_taper, 0);
        generateBranchLevel(species, rng, generated, crown, HWVec3(0.0f,0.0f,1.0f),
                            species.branch_length, species.trunk_radius*0.45f, 1, 0.0f);
    }

    if (generated.branches.empty())
    { out_error = "Plant generator produced no branch geometry"; return false; }

    out_plant = std::move(generated);
    out_error.clear();
    return true;
}


bool buildPlantRenderMesh(const GeneratedPlant& plant,
                          PlantRenderMesh& out_mesh,
                          std::string& out_error)
{
    if (plant.branches.empty())
    {
        out_error = "Generated plant has no branch segments";
        return false;
    }

    PlantRenderMesh mesh;
    mesh.bounds_min = plant.bounds_min;
    mesh.bounds_max = plant.bounds_max;
    constexpr uint32_t sides = 6;
    constexpr float tau = 6.28318530717958647692f;
    const HWVec3 world_up(0.0f, 0.0f, 1.0f);

    auto push_vertex = [&mesh](const HWVec3& p, const HWVec3& n,
                               float u, float v, float wind)
    {
        mesh.vertices.push_back({p, normalized(n), u, v,
                                 std::max(0.0f, std::min(1.0f, wind))});
    };

    // Branches become tapered six-sided tubes. This is generated once and
    // packed into one indexed mesh, not one Viewer object or draw call per twig.
    for (const PlantBranchSegment& branch : plant.branches)
    {
        const HWVec3 axis_value = branch.end - branch.start;
        const float segment_length = axis_value.length();
        if (!std::isfinite(segment_length) || segment_length < 0.0001f ||
            !std::isfinite(branch.start_radius) || !std::isfinite(branch.end_radius) ||
            branch.start_radius <= 0.0f || branch.end_radius <= 0.0f)
            continue;

        const HWVec3 axis = axis_value * (1.0f / segment_length);
        const HWVec3 reference = std::fabs(axis.z) > 0.92f
            ? HWVec3(1.0f, 0.0f, 0.0f) : world_up;
        const HWVec3 tangent = normalized(HWVec3(
            axis.y*reference.z-axis.z*reference.y,
            axis.z*reference.x-axis.x*reference.z,
            axis.x*reference.y-axis.y*reference.x));
        const HWVec3 bitangent = normalized(HWVec3(
            axis.y*tangent.z-axis.z*tangent.y,
            axis.z*tangent.x-axis.x*tangent.z,
            axis.x*tangent.y-axis.y*tangent.x));

        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        const float wind = 0.12f + 0.17f * static_cast<float>(branch.generation);
        for (uint32_t end = 0; end < 2; ++end)
        {
            const HWVec3& center = end ? branch.end : branch.start;
            const float radius = end ? branch.end_radius : branch.start_radius;
            for (uint32_t side = 0; side < sides; ++side)
            {
                const float angle = tau * static_cast<float>(side) / sides;
                const HWVec3 radial = tangent * std::cos(angle) + bitangent * std::sin(angle);
                push_vertex(center + radial * radius, radial,
                            static_cast<float>(side) / sides,
                            static_cast<float>(end), wind);
            }
        }

        for (uint32_t side = 0; side < sides; ++side)
        {
            const uint32_t next = (side + 1) % sides;
            const uint32_t a = base + side;
            const uint32_t b = base + next;
            const uint32_t c = base + sides + next;
            const uint32_t d = base + sides + side;
            mesh.indices.insert(mesh.indices.end(), {a, b, c, a, c, d});
        }
    }

    // Each foliage card is a textured quad. UVs are retained for a leaf atlas;
    // both wind weight and orientation are per-vertex attributes.
    for (const PlantFoliageCard& card : plant.foliage)
    {
        if (!std::isfinite(card.length) || !std::isfinite(card.width) ||
            card.length <= 0.001f || card.width <= 0.001f)
            continue;

        const HWVec3 longitudinal = normalized(card.direction);
        HWVec3 lateral = normalized(HWVec3(
            longitudinal.y*world_up.z-longitudinal.z*world_up.y,
            longitudinal.z*world_up.x-longitudinal.x*world_up.z,
            longitudinal.x*world_up.y-longitudinal.y*world_up.x));
        if (lateral.lengthSquared() < 0.5f)
            lateral = HWVec3(1.0f, 0.0f, 0.0f);

        const float c = std::cos(card.roll);
        const float s = std::sin(card.roll);
        const HWVec3 rolled_lateral = lateral * c + HWVec3(
            longitudinal.y*lateral.z-longitudinal.z*lateral.y,
            longitudinal.z*lateral.x-longitudinal.x*lateral.z,
            longitudinal.x*lateral.y-longitudinal.y*lateral.x) * s;
        const HWVec3 half_length = longitudinal * (card.length * 0.5f);
        const HWVec3 half_width = rolled_lateral * (card.width * 0.5f);
        const HWVec3 normal = normalized(HWVec3(
            longitudinal.y*rolled_lateral.z-longitudinal.z*rolled_lateral.y,
            longitudinal.z*rolled_lateral.x-longitudinal.x*rolled_lateral.z,
            longitudinal.x*rolled_lateral.y-longitudinal.y*rolled_lateral.x));
        const HWVec3 p0 = card.center - half_length - half_width;
        const HWVec3 p1 = card.center + half_length - half_width;
        const HWVec3 p2 = card.center + half_length + half_width;
        const HWVec3 p3 = card.center - half_length + half_width;
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        const float wind = std::min(1.0f, 0.72f + 0.06f * card.generation);
        push_vertex(p0, normal, 0.0f, 1.0f, wind);
        push_vertex(p1, normal, 0.0f, 0.0f, wind);
        push_vertex(p2, normal, 1.0f, 0.0f, wind);
        push_vertex(p3, normal, 1.0f, 1.0f, wind);
        // Double-sided triangles keep cards visible in the current forward path.
        mesh.indices.insert(mesh.indices.end(), {
            base, base+1, base+2, base, base+2, base+3,
            base+2, base+1, base, base+3, base+2, base
        });
    }

    if (mesh.vertices.empty() || mesh.indices.empty())
    {
        out_error = "Plant render mesh contains no drawable geometry";
        return false;
    }

    out_mesh = std::move(mesh);
    out_error.clear();
    return true;
}

} // namespace hybridworld
