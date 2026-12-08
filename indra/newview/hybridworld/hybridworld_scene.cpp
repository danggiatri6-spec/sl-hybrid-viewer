#include "hybridworld_scene.h"
#include "hybridworld_object.h"
#ifndef HYBRIDWORLD_STANDALONE
#include "hybridworld_character_controller.h"
#endif
#ifndef HYBRIDWORLD_STANDALONE
#include "hybridworld_controller.h"
#endif

#include <cstdint>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <limits>
#include <filesystem>
#include <vector>
#include <regex>
#ifndef HYBRIDWORLD_STANDALONE
#include "../llviewerprecompiledheaders.h"
#include <boost/json.hpp>
#include "../llagent.h"
#include "../gltfscenemanager.h"
#include "../gltf/asset.h"
#include "../pipeline.h"
#include "../llfetchedgltfmaterial.h"
#include "llglslshader.h"
#include "../llviewershadermgr.h"
#include "llrender.h"
#include "llvertexbuffer.h"
#include "llstrider.h"
#endif

namespace hybridworld
{
#ifndef HYBRIDWORLD_STANDALONE
struct HybridWorldGpuMesh
{
    LLPointer<LLVertexBuffer> vertex_buffer;
    HybridWorldPrimitiveShape shape = HybridWorldPrimitiveShape::Box;
};

struct HybridWorldTerrainGpuMesh
{
    LLPointer<LLVertexBuffer> vertex_buffer;
    std::uint64_t version = 0;
};
#endif

bool HybridWorldScene::createPrimitive(const std::string& id, HybridWorldPrimitiveShape shape,
                                         const HybridWorldObjectTransform& transform, std::string& out_error)
{
    if (!mLoaded) { out_error = "HybridWorld scene is not loaded"; return false; }
#ifndef HYBRIDWORLD_STANDALONE
    auto& controller = HybridWorldController::instance();
    const bool runtime_authoritative = controller.isRuntimeApiConfigured();
#else
    const bool runtime_authoritative = false;
#endif
    if ((!runtime_authoritative && !isValidHybridWorldObjectId(id)) ||
        (runtime_authoritative && !id.empty() && !isValidHybridWorldObjectId(id)))
    {
        out_error = "Object ID must be a canonical UUID unless the Runtime allocates it";
        return false;
    }
    if (!isValidHybridWorldObjectTransform(transform)) { out_error = "Invalid object transform"; return false; }
    if (!id.empty() && mObjects.find(id) != mObjects.end()) { out_error = "Object ID already exists"; return false; }

    HybridWorldObject object;
    object.id = id;
    object.kind = HybridWorldObjectKind::Primitive;
    object.primitive_shape = shape;
    object.transform = transform;
#ifndef HYBRIDWORLD_STANDALONE
    if (controller.isRuntimeApiConfigured())
    {
        if (!controller.isRuntimeEntityEditingReady())
        {
            out_error = "InRealm Runtime session is not ready; object creation is disabled";
            return false;
        }
        if (controller.requestCreateEntity(object) == 0)
        {
            out_error = "Could not queue the InRealm entity create request";
            return false;
        }
        return true;
    }
#endif
    mObjects.emplace(id, object);
#ifndef HYBRIDWORLD_STANDALONE
    mGpuMeshes.erase(id);
#endif
    return true;
}

bool HybridWorldScene::createGltfInstance(const std::string& id, const std::string& asset_uri,
                                          const HybridWorldObjectTransform& transform, std::string& out_error)
{
    if (!mLoaded) { out_error = "HybridWorld scene is not loaded"; return false; }
#ifndef HYBRIDWORLD_STANDALONE
    auto& controller = HybridWorldController::instance();
    const bool runtime_authoritative = controller.isRuntimeApiConfigured();
#else
    const bool runtime_authoritative = false;
#endif
    if ((!runtime_authoritative && !isValidHybridWorldObjectId(id)) ||
        (runtime_authoritative && !id.empty() && !isValidHybridWorldObjectId(id)))
    {
        out_error = "Object ID must be a canonical UUID unless the Runtime allocates it";
        return false;
    }
    if (!isApprovedHybridWorldAssetUri(asset_uri)) { out_error = "Asset URI is not approved"; return false; }
    if (!isValidHybridWorldObjectTransform(transform)) { out_error = "Invalid object transform"; return false; }
    if (!id.empty() && mObjects.find(id) != mObjects.end()) { out_error = "Object ID already exists"; return false; }

    HybridWorldObject object;
    object.id = id;
    object.kind = HybridWorldObjectKind::GltfInstance;
    object.asset_uri = asset_uri;
    object.transform = transform;
#ifndef HYBRIDWORLD_STANDALONE
    if (controller.isRuntimeApiConfigured())
    {
        if (!controller.isRuntimeEntityEditingReady())
        {
            out_error = "InRealm Runtime session is not ready; object creation is disabled";
            return false;
        }
        if (controller.requestCreateEntity(object) == 0)
        {
            out_error = "Could not queue the InRealm entity create request";
            return false;
        }
        return true;
    }
#endif
    mObjects.emplace(id, object);
    return true;
}

bool HybridWorldScene::replaceEntitySnapshot(const std::vector<HybridWorldObject>& entities)
{
    if (!mLoaded)
        return false;

    std::map<std::string, HybridWorldObject> replacement;
    for (const auto& object : entities)
    {
        if (!isValidHybridWorldObjectId(object.id) ||
            !isValidHybridWorldObjectTransform(object.transform) ||
            object.revision == 0 ||
            !replacement.emplace(object.id, object).second)
        {
            return false;
        }
    }

    if (!mSelectedObjectId.empty() && replacement.find(mSelectedObjectId) == replacement.end())
        clearSelection();

    mObjects.swap(replacement);
#ifndef HYBRIDWORLD_STANDALONE
    // GPU meshes are keyed by entity ID and can encode the previous snapshot's
    // geometry/material. Rebuild lazily from the new authoritative registry.
    mGpuMeshes.clear();
#endif
    return true;
}

bool HybridWorldScene::upsertEntity(const HybridWorldObject& object)
{
    if (!mLoaded || !isValidHybridWorldObjectId(object.id) ||
        !isValidHybridWorldObjectTransform(object.transform) ||
        object.revision == 0)
    {
        return false;
    }

    const auto existing = mObjects.find(object.id);
    if (existing != mObjects.end() && existing->second.revision > object.revision)
    {
        return true; // Ignore an older list snapshot or delayed realtime event.
    }

    mObjects[object.id] = object;
#ifndef HYBRIDWORLD_STANDALONE
    mGpuMeshes.erase(object.id);
#endif
    return true;
}

bool HybridWorldScene::applyEntityDeletion(const std::string& id, std::uint64_t revision)
{
    const auto existing = mObjects.find(id);
    if (existing == mObjects.end())
    {
        return true;
    }
    if (existing->second.revision > revision)
    {
        return true; // A newer edit already won the race.
    }
    if (mSelectedObjectId == id) clearSelection();
    mObjects.erase(existing);
#ifndef HYBRIDWORLD_STANDALONE
    mGpuMeshes.erase(id);
#endif
    return true;
}

bool HybridWorldScene::removeObject(const std::string& id)
{
    auto it = mObjects.find(id);
    if (it == mObjects.end()) return false;
#ifndef HYBRIDWORLD_STANDALONE
    auto& controller = HybridWorldController::instance();
    if (controller.isRuntimeApiConfigured())
    {
        if (!controller.isRuntimeEntityEditingReady() ||
            controller.requestDeleteEntity(id, it->second.revision) == 0)
            return false;
        return true; // Keep the object until the authoritative delete is acknowledged.
    }
#endif
    if (mSelectedObjectId == id) clearSelection();
    mObjects.erase(it);
#ifndef HYBRIDWORLD_STANDALONE
    mGpuMeshes.erase(id);
#endif
    return true;
}

bool HybridWorldScene::setObjectTransform(const std::string& id, const HybridWorldObjectTransform& transform)
{
    if (!isValidHybridWorldObjectTransform(transform)) return false;
    auto it = mObjects.find(id);
    if (it == mObjects.end()) return false;
#ifndef HYBRIDWORLD_STANDALONE
    auto& controller = HybridWorldController::instance();
    if (controller.isRuntimeApiConfigured())
    {
        if (!controller.isRuntimeEntityEditingReady() ||
            controller.requestUpdateEntityTransform(id, it->second.revision, transform) == 0)
            return false;
    }
#endif
    it->second.transform = transform;
    ++it->second.revision;
    return true;
}

bool HybridWorldScene::setObjectMaterial(const std::string& id, const HybridWorldMaterial& material)
{
    if (!isValidHybridWorldMaterial(material)) return false;
    auto it = mObjects.find(id);
    if (it == mObjects.end()) return false;
#ifndef HYBRIDWORLD_STANDALONE
    auto& controller = HybridWorldController::instance();
    if (controller.isRuntimeApiConfigured())
    {
        if (!controller.isRuntimeEntityEditingReady() ||
            controller.requestUpdateEntityMaterial(it->second, it->second.revision, material) == 0)
            return false;
    }
#endif
    it->second.material = material;
    ++it->second.revision;
    return true;
}

const HybridWorldObject* HybridWorldScene::findObject(const std::string& id) const
{
    auto it = mObjects.find(id);
    return it == mObjects.end() ? nullptr : &it->second;
}


namespace
{
std::uint64_t remoteAvatarHash(const std::string& value)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char ch : value)
    {
        hash ^= ch;
        hash *= 1099511628211ull;
    }
    return hash;
}

std::string remoteAvatarObjectId(const std::string& value)
{
    const std::uint64_t a = remoteAvatarHash(value + "/a");
    const std::uint64_t b = remoteAvatarHash(value + "/b");
    std::ostringstream out;
    out << std::hex << std::setfill('0')
        << std::setw(8) << static_cast<std::uint32_t>(a >> 32) << '-'
        << std::setw(4) << static_cast<std::uint16_t>((a >> 16) & 0xffffu) << '-'
        << '4' << std::setw(3) << static_cast<std::uint16_t>(a & 0x0fffu) << '-'
        << 'a' << std::setw(3) << static_cast<std::uint16_t>((b >> 48) & 0x0fffu) << '-'
        << std::setw(12) << (b & 0x0000ffffffffffffull);
    return out.str();
}

HWVec3 rotateByQuaternion(const HWQuat& input, const HWVec3& v)
{
    const float n = std::sqrt(input.x*input.x + input.y*input.y + input.z*input.z + input.w*input.w);
    if (n < 0.000001f) return v;
    const float x = input.x/n, y = input.y/n, z = input.z/n, w = input.w/n;
    const HWVec3 qv(x, y, z);
    const HWVec3 t(
        2.0f * (qv.y*v.z - qv.z*v.y),
        2.0f * (qv.z*v.x - qv.x*v.z),
        2.0f * (qv.x*v.y - qv.y*v.x));
    return v + t*w + HWVec3(
        qv.y*t.z - qv.z*t.y,
        qv.z*t.x - qv.x*t.z,
        qv.x*t.y - qv.y*t.x);
}

void appendPrimitiveTriangle(std::vector<HWVec3>& vertices, const HWVec3& a, const HWVec3& b, const HWVec3& c)
{
    vertices.push_back(a); vertices.push_back(b); vertices.push_back(c);
}

std::vector<HWVec3> buildPrimitiveTrianglesUncached(HybridWorldPrimitiveShape shape)
{
    std::vector<HWVec3> vertices;
    constexpr float pi = 3.14159265358979323846f;
    constexpr int segments = 32;
    constexpr int rings = 16;
    vertices.reserve(segments * rings * 6 + segments * 12);

    if (shape == HybridWorldPrimitiveShape::Box)
    {
        static const S32 indices[36] = {
            0,2,1, 0,3,2, 4,5,6, 4,6,7, 0,1,5, 0,5,4,
            3,7,6, 3,6,2, 0,4,7, 0,7,3, 1,2,6, 1,6,5
        };
        static const HWVec3 corners[8] = {
            HWVec3(-.5f,-.5f,-.5f), HWVec3(.5f,-.5f,-.5f),
            HWVec3(.5f,.5f,-.5f), HWVec3(-.5f,.5f,-.5f),
            HWVec3(-.5f,-.5f,.5f), HWVec3(.5f,-.5f,.5f),
            HWVec3(.5f,.5f,.5f), HWVec3(-.5f,.5f,.5f)
        };
        for (int i=0;i<36;i+=3)
            appendPrimitiveTriangle(vertices,corners[indices[i]],corners[indices[i+1]],corners[indices[i+2]]);
    }
    else if (shape == HybridWorldPrimitiveShape::Sphere)
    {
        for (int ring=0;ring<rings;++ring)
        {
            const float v0=-.5f*pi+pi*ring/rings, v1=-.5f*pi+pi*(ring+1)/rings;
            for (int seg=0;seg<segments;++seg)
            {
                const float u0=2*pi*seg/segments, u1=2*pi*(seg+1)/segments;
                const auto p=[](float u,float v) {
                    return HWVec3(.5f*std::cos(v)*std::cos(u),.5f*std::cos(v)*std::sin(u),.5f*std::sin(v));
                };
                const HWVec3 a=p(u0,v0),b=p(u1,v0),c=p(u1,v1),d=p(u0,v1);
                appendPrimitiveTriangle(vertices,a,b,c); appendPrimitiveTriangle(vertices,a,c,d);
            }
        }
    }
    else if (shape == HybridWorldPrimitiveShape::Cylinder || shape == HybridWorldPrimitiveShape::Cone)
    {
        const bool cone=shape==HybridWorldPrimitiveShape::Cone;
        for (int seg=0;seg<segments;++seg)
        {
            const float a0=2*pi*seg/segments,a1=2*pi*(seg+1)/segments;
            const HWVec3 b0(.5f*std::cos(a0),.5f*std::sin(a0),-.5f);
            const HWVec3 b1(.5f*std::cos(a1),.5f*std::sin(a1),-.5f);
            const HWVec3 t0(cone?0.f:.5f*std::cos(a0),cone?0.f:.5f*std::sin(a0),.5f);
            const HWVec3 t1(cone?0.f:.5f*std::cos(a1),cone?0.f:.5f*std::sin(a1),.5f);
            appendPrimitiveTriangle(vertices,b0,b1,t1);
            if (!cone) appendPrimitiveTriangle(vertices,b0,t1,t0);
            appendPrimitiveTriangle(vertices,HWVec3(0,0,-.5f),b1,b0);
            if (!cone) appendPrimitiveTriangle(vertices,HWVec3(0,0,.5f),t0,t1);
        }
    }
    else if (shape == HybridWorldPrimitiveShape::Torus)
    {
        constexpr float major=.34f, minor=.16f;
        for (int ring=0;ring<segments;++ring)
        {
            const float u0=2*pi*ring/segments,u1=2*pi*(ring+1)/segments;
            for (int side=0;side<rings;++side)
            {
                const float v0=2*pi*side/rings,v1=2*pi*(side+1)/rings;
                const auto p=[=](float u,float v) {
                    const float radius=major+minor*std::cos(v);
                    return HWVec3(radius*std::cos(u),radius*std::sin(u),minor*std::sin(v));
                };
                const HWVec3 a=p(u0,v0),b=p(u1,v0),c=p(u1,v1),d=p(u0,v1);
                appendPrimitiveTriangle(vertices,a,b,c); appendPrimitiveTriangle(vertices,a,c,d);
            }
        }
    }
    return vertices;
}

const std::vector<HWVec3>& primitiveTriangles(HybridWorldPrimitiveShape shape)
{
    static const std::vector<HWVec3> box = buildPrimitiveTrianglesUncached(HybridWorldPrimitiveShape::Box);
    static const std::vector<HWVec3> sphere = buildPrimitiveTrianglesUncached(HybridWorldPrimitiveShape::Sphere);
    static const std::vector<HWVec3> cylinder = buildPrimitiveTrianglesUncached(HybridWorldPrimitiveShape::Cylinder);
    static const std::vector<HWVec3> cone = buildPrimitiveTrianglesUncached(HybridWorldPrimitiveShape::Cone);
    static const std::vector<HWVec3> torus = buildPrimitiveTrianglesUncached(HybridWorldPrimitiveShape::Torus);
    switch (shape)
    {
        case HybridWorldPrimitiveShape::Sphere: return sphere;
        case HybridWorldPrimitiveShape::Cylinder: return cylinder;
        case HybridWorldPrimitiveShape::Cone: return cone;
        case HybridWorldPrimitiveShape::Torus: return torus;
        case HybridWorldPrimitiveShape::Box:
        default: return box;
    }
}

bool intersectTriangle(const HWVec3& origin, const HWVec3& direction,
                       const HWVec3& a, const HWVec3& b, const HWVec3& c,
                       float& distance, HWVec3& normal)
{
    const HWVec3 edge1=b-a, edge2=c-a;
    const HWVec3 p(direction.y*edge2.z-direction.z*edge2.y,
                   direction.z*edge2.x-direction.x*edge2.z,
                   direction.x*edge2.y-direction.y*edge2.x);
    const float determinant=edge1.x*p.x+edge1.y*p.y+edge1.z*p.z;
    if (std::abs(determinant)<1e-7f) return false;
    const float inv=1.f/determinant;
    const HWVec3 tvec=origin-a;
    const float u=(tvec.x*p.x+tvec.y*p.y+tvec.z*p.z)*inv;
    if (u<0.f || u>1.f) return false;
    const HWVec3 q(tvec.y*edge1.z-tvec.z*edge1.y,
                   tvec.z*edge1.x-tvec.x*edge1.z,
                   tvec.x*edge1.y-tvec.y*edge1.x);
    const float v=(direction.x*q.x+direction.y*q.y+direction.z*q.z)*inv;
    if (v<0.f || u+v>1.f) return false;
    const float t=(edge2.x*q.x+edge2.y*q.y+edge2.z*q.z)*inv;
    if (t<0.f || !std::isfinite(t)) return false;
    distance=t;
    normal=HWVec3(edge1.y*edge2.z-edge1.z*edge2.y,
                  edge1.z*edge2.x-edge1.x*edge2.z,
                  edge1.x*edge2.y-edge1.y*edge2.x);
    const float n=normal.length();
    if (n>1e-7f) normal=normal*(1.f/n);
    return true;
}


} // namespace

bool HybridWorldScene::raycast(const HybridWorldRay& ray, HybridWorldRayHit& out_hit, float max_distance) const
{
    const float direction_length = ray.direction.length();
    if (!std::isfinite(direction_length) || direction_length < 0.000001f ||
        !std::isfinite(max_distance) || max_distance <= 0.0f)
        return false;

    const HWVec3 world_direction = ray.direction * (1.0f / direction_length);
    bool found = false;
    float nearest = max_distance;
    HybridWorldRayHit nearest_hit;

    for (const auto& entry : mObjects)
    {
        const HybridWorldObject& object = entry.second;
        const HybridWorldObjectTransform& transform = object.transform;
        if (!isValidHybridWorldObjectTransform(transform)) continue;

        const HWQuat inverse_rotation{
            -transform.rotation.x, -transform.rotation.y,
            -transform.rotation.z, transform.rotation.w};
        const HWVec3 relative_origin = ray.origin - transform.position;
        HWVec3 local_origin = rotateByQuaternion(inverse_rotation, relative_origin);
        HWVec3 local_direction = rotateByQuaternion(inverse_rotation, world_direction);
        local_origin = HWVec3(local_origin.x / transform.scale.x,
                              local_origin.y / transform.scale.y,
                              local_origin.z / transform.scale.z);
        local_direction = HWVec3(local_direction.x / transform.scale.x,
                                 local_direction.y / transform.scale.y,
                                 local_direction.z / transform.scale.z);

        const std::vector<HWVec3>& triangles = primitiveTriangles(object.primitive_shape);
        float local_t = std::numeric_limits<float>::infinity();
        HWVec3 local_normal;
        for (size_t i = 0; i + 2 < triangles.size(); i += 3)
        {
            float candidate_t = 0.0f;
            HWVec3 candidate_normal;
            if (intersectTriangle(local_origin, local_direction,
                                  triangles[i], triangles[i + 1], triangles[i + 2],
                                  candidate_t, candidate_normal) && candidate_t < local_t)
            {
                local_t = candidate_t;
                local_normal = candidate_normal;
            }
        }
        if (!std::isfinite(local_t)) continue;

        const HWVec3 local_hit = local_origin + local_direction * local_t;
        const HWVec3 world_hit = transform.position + rotateByQuaternion(
            transform.rotation,
            HWVec3(local_hit.x * transform.scale.x,
                   local_hit.y * transform.scale.y,
                   local_hit.z * transform.scale.z));
        const float world_distance = (world_hit - ray.origin).length();
        if (world_distance > nearest) continue;

        HWVec3 world_normal = rotateByQuaternion(
            transform.rotation,
            HWVec3(local_normal.x / transform.scale.x,
                   local_normal.y / transform.scale.y,
                   local_normal.z / transform.scale.z));
        const float normal_length = world_normal.length();
        if (normal_length > 0.000001f) world_normal = world_normal * (1.0f / normal_length);

        nearest = world_distance;
        nearest_hit.object_id = object.id;
        nearest_hit.distance = world_distance;
        nearest_hit.world_position = world_hit;
        nearest_hit.world_normal = world_normal;
        found = true;
    }

#ifndef HYBRIDWORLD_STANDALONE
    // Reuse the Viewer GLTF asset's own octree-backed triangle intersection.
    // The asset API expects the ray in glTF asset coordinates (Y-up when enabled),
    // while HybridWorld rays are always scene-local Z-up coordinates.
    if (mAsset)
    {
        HWVec3 asset_origin = ray.origin;
        HWVec3 asset_direction = world_direction;
        if (mConvertYUpToZUp)
        {
            asset_origin = HWVec3(ray.origin.x, ray.origin.z, -ray.origin.y);
            asset_direction = HWVec3(world_direction.x, world_direction.z, -world_direction.y);
        }

        const HWVec3 asset_end = asset_origin + asset_direction * max_distance;
        LLVector3 start_vec(asset_origin.x, asset_origin.y, asset_origin.z);
        LLVector3 end_vec(asset_end.x, asset_end.y, asset_end.z);
        LLVector4a start;
        LLVector4a end;
        start.load3(start_vec.mV);
        end.load3(end_vec.mV);
        LLVector4a intersection;
        LLVector4a asset_normal;
        S32 primitive_index = -1;
        const S32 node_index = mAsset->lineSegmentIntersect(
            start, end, &intersection, nullptr, &asset_normal, nullptr, &primitive_index);
        if (node_index >= 0)
        {
            const F32* hit = intersection.getF32ptr();
            const F32* normal = asset_normal.getF32ptr();
            HWVec3 realm_hit(hit[0], hit[1], hit[2]);
            HWVec3 realm_normal(normal[0], normal[1], normal[2]);
            if (mConvertYUpToZUp)
            {
                realm_hit = HWVec3(hit[0], -hit[2], hit[1]);
                realm_normal = HWVec3(normal[0], -normal[2], normal[1]);
            }
            const float normal_length = realm_normal.length();
            if (normal_length > 0.000001f)
                realm_normal = realm_normal * (1.0f / normal_length);
            const float distance = (realm_hit - ray.origin).length();
            if (distance <= nearest)
            {
                nearest = distance;
                nearest_hit = HybridWorldRayHit{};
                nearest_hit.distance = distance;
                nearest_hit.world_position = realm_hit;
                nearest_hit.world_normal = realm_normal;
                nearest_hit.is_gltf_asset = true;
                nearest_hit.gltf_node_index = node_index;
                nearest_hit.gltf_primitive_index = primitive_index;
                found = true;
            }
        }
    }
#endif

    if (found) out_hit = nearest_hit;
    return found;
}


bool HybridWorldScene::pickObject(const HybridWorldRay& ray, float max_distance)
{
    HybridWorldRayHit hit;
    if (!raycast(ray, hit, max_distance))
    {
        clearSelection();
        return false;
    }
    if (hit.is_gltf_asset)
    {
        mSelectedObjectId.clear();
        mSelectedGltfNodeIndex = hit.gltf_node_index;
        mSelectedGltfPrimitiveIndex = hit.gltf_primitive_index;
        return true;
    }
    return selectObject(hit.object_id);
}

bool HybridWorldScene::selectObject(const std::string& id)
{
    if (mObjects.find(id) == mObjects.end()) return false;
    mSelectedObjectId = id;
    mSelectedGltfNodeIndex = -1;
    mSelectedGltfPrimitiveIndex = -1;
    return true;
}

void HybridWorldScene::clearSelection()
{
    mSelectedObjectId.clear();
    mSelectedGltfNodeIndex = -1;
    mSelectedGltfPrimitiveIndex = -1;
}

const HybridWorldObject* HybridWorldScene::getSelectedObject() const
{
    return findObject(mSelectedObjectId);
}


namespace
{
bool validatePackageGlbHasNoExternalUris(const std::string& path, std::string& out_error)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
    {
        out_error = "Unable to open GLB package asset";
        return false;
    }

    uint8_t header[20]{};
    if (!input.read(reinterpret_cast<char*>(header), sizeof(header)))
    {
        out_error = "GLB package asset is missing its JSON chunk header";
        return false;
    }

    const auto read_u32 = [](const uint8_t* p) {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
               (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    };
    if (header[0] != 'g' || header[1] != 'l' || header[2] != 'T' || header[3] != 'F' ||
        read_u32(header + 4) != 2 || read_u32(header + 16) != 0x4E4F534A)
    {
        out_error = "Scene package requires a GLB v2 file with a leading JSON chunk";
        return false;
    }

    std::error_code ec;
    const uint64_t file_size = std::filesystem::file_size(path, ec);
    const uint32_t declared_size = read_u32(header + 8);
    const uint32_t json_size = read_u32(header + 12);
    if (ec || declared_size != file_size || json_size == 0 ||
        json_size > 64 * 1024 * 1024 || uint64_t(json_size) > file_size - 20)
    {
        out_error = "Invalid GLB length or oversized JSON chunk";
        return false;
    }

    std::string json(json_size, '\0');
    if (!input.read(&json[0], json_size))
    {
        out_error = "Unable to read GLB JSON chunk";
        return false;
    }

#ifndef HYBRIDWORLD_STANDALONE
    // Regex scanning can mistake text inside string values and cannot safely
    // interpret escaped strings. Parse the complete GLB JSON document.
    boost::system::error_code parse_error;
    const boost::json::value document = boost::json::parse(json, parse_error);
    if (parse_error || !document.is_object())
    {
        out_error = "GLB JSON chunk is not a valid JSON object";
        return false;
    }

    const auto reject_external_uris = [&out_error](
        const boost::json::object& root, const char* collection_name) -> bool
    {
        const auto collection_it = root.find(collection_name);
        if (collection_it == root.end()) return true;
        if (!collection_it->value().is_array())
        {
            out_error = std::string("GLB ") + collection_name + " must be an array";
            return false;
        }
        for (const boost::json::value& element : collection_it->value().as_array())
        {
            if (!element.is_object())
            {
                out_error = std::string("GLB ") + collection_name + " entries must be objects";
                return false;
            }
            const auto uri_it = element.as_object().find("uri");
            if (uri_it == element.as_object().end()) continue;
            if (!uri_it->value().is_string())
            {
                out_error = std::string("GLB ") + collection_name + " URI must be a string";
                return false;
            }
            const std::string uri(uri_it->value().as_string());
            if (uri.rfind("data:", 0) != 0)
            {
                out_error = "Scene package GLB must embed all buffers and images; external URIs are forbidden";
                return false;
            }
        }
        return true;
    };

    const boost::json::object& root = document.as_object();
    return reject_external_uris(root, "buffers") &&
           reject_external_uris(root, "images");
#else
    // Keep the dependency-free standalone harness buildable. Production Viewer
    // builds use Boost.JSON above; this conservative fallback is for local tests.
    const std::regex uri_key(R"REGEX("uri"\s*:)REGEX");
    const std::regex uri_value(R"REGEX("uri"\s*:\s*"([^"\\]*)")REGEX");
    const auto key_count = std::distance(std::sregex_iterator(json.begin(), json.end(), uri_key), std::sregex_iterator());
    const auto value_count = std::distance(std::sregex_iterator(json.begin(), json.end(), uri_value), std::sregex_iterator());
    if (key_count != value_count)
    {
        out_error = "GLB contains an escaped or unsupported URI value";
        return false;
    }
    for (std::sregex_iterator it(json.begin(), json.end(), uri_value), end; it != end; ++it)
    {
        if ((*it)[1].str().rfind("data:", 0) != 0)
        {
            out_error = "Scene package GLB must embed all buffers and images; external URIs are forbidden";
            return false;
        }
    }
    return true;
#endif
}
} // namespace

HybridWorldScene::~HybridWorldScene()
{
    unloadScene();
}

bool HybridWorldScene::loadScenePackage(const std::string& manifest_path, std::string& out_error)
{
    namespace fs = std::filesystem;
    unloadScene();

    std::ifstream manifest_stream(manifest_path, std::ios::binary | std::ios::ate);
    if (!manifest_stream.is_open())
    {
        out_error = "Failed to open scene package manifest: " + manifest_path;
        return false;
    }
    const std::streamsize manifest_size = manifest_stream.tellg();
    if (manifest_size <= 0 || manifest_size > 64 * 1024)
    {
        out_error = "Scene package manifest size is invalid";
        return false;
    }
    manifest_stream.seekg(0, std::ios::beg);
    std::string manifest_json(static_cast<size_t>(manifest_size), '\0');
    if (!manifest_stream.read(&manifest_json[0], manifest_size))
    {
        out_error = "Failed to read scene package manifest";
        return false;
    }

    HybridWorldScenePackageManifest manifest;
    if (!parseScenePackageManifest(manifest_json, manifest, out_error))
        return false;

    fs::path package_root_path = fs::path(manifest_path).parent_path();
    if (package_root_path.empty()) package_root_path = fs::current_path();
    const std::string package_root = package_root_path.string();
    std::string scene_path;
    if (!resolveScenePackagePath(package_root, manifest.scene_file, scene_path, out_error))
        return false;

    std::error_code size_error;
    const auto scene_size = fs::file_size(scene_path, size_error);
    if (size_error || scene_size < 12 || scene_size > 512ULL * 1024ULL * 1024ULL)
    {
        out_error = "Scene asset is missing, too small, or exceeds the 512 MiB limit";
        return false;
    }

    if (!verifyScenePackageFileSha256(scene_path, manifest.scene_sha256, out_error))
        return false;
    if (!validatePackageGlbHasNoExternalUris(scene_path, out_error))
        return false;

    std::vector<AABBCollider> colliders;
    if (!manifest.collision_file.empty())
    {
        std::string collision_path;
        if (!resolveScenePackagePath(package_root, manifest.collision_file, collision_path, out_error))
            return false;
        if (!verifyScenePackageFileSha256(collision_path, manifest.collision_sha256, out_error))
            return false;
        std::ifstream collision_stream(collision_path, std::ios::binary | std::ios::ate);
        if (!collision_stream.is_open())
        {
            out_error = "Failed to open scene collision data";
            return false;
        }
        const std::streamsize collision_size = collision_stream.tellg();
        if (collision_size < 0 || collision_size > 4 * 1024 * 1024)
        {
            out_error = "Scene collision data exceeds the 4 MiB limit";
            return false;
        }
        collision_stream.seekg(0, std::ios::beg);
        std::string collision_csv(static_cast<size_t>(collision_size), '\0');
        if (collision_size > 0 && !collision_stream.read(&collision_csv[0], collision_size))
        {
            out_error = "Failed to read scene collision data";
            return false;
        }
        if (!parseSceneCollisionCsv(collision_csv, colliders, out_error))
            return false;
    }


    HeightField height_field;
    if (!manifest.heightmap_file.empty())
    {
        std::string heightmap_path;
        if (!resolveScenePackagePath(package_root, manifest.heightmap_file, heightmap_path, out_error))
            return false;
        if (!verifyScenePackageFileSha256(heightmap_path, manifest.heightmap_sha256, out_error))
            return false;
        std::ifstream heightmap_stream(heightmap_path, std::ios::binary | std::ios::ate);
        if (!heightmap_stream.is_open()) { out_error = "Failed to open scene heightmap"; return false; }
        const std::streamsize heightmap_size = heightmap_stream.tellg();
        if (heightmap_size <= 0 || heightmap_size > 16 * 1024 * 1024)
        { out_error = "Scene heightmap exceeds the 16 MiB limit or is empty"; return false; }
        heightmap_stream.seekg(0, std::ios::beg);
        std::string heightmap_csv(static_cast<size_t>(heightmap_size), '\0');
        if (!heightmap_stream.read(&heightmap_csv[0], heightmap_size))
        { out_error = "Failed to read scene heightmap"; return false; }
        if (!parseSceneHeightmapCsv(heightmap_csv, height_field, out_error)) return false;
    }

    const bool y_up = manifest.coordinate_system == "gltf_y_up";
    if (!loadScene(scene_path, y_up, out_error))
        return false;

    mPackageColliders = std::move(colliders);
    mHasPackageGroundZ = true;
    mPackageGroundZ = manifest.ground_z;
    mPackageSpawn = manifest.spawn;
    mPackageSpawnYaw = manifest.spawn_yaw;
    mHasPackageHeightField = !height_field.samples.empty();
    mPackageHeightField = std::move(height_field);
    return true;
}

bool HybridWorldScene::loadScene(const std::string& file_path, bool convert_y_up_to_z_up, std::string& out_error)
{
    if (std::filesystem::path(file_path).extension() == ".json")
        return loadScenePackage(file_path, out_error);

    unloadScene();

    if (file_path.empty())
    {
        out_error = "Scene path is empty";
        return false;
    }

    std::ifstream ifs(file_path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open())
    {
        out_error = "Failed to open glTF/GLB file: " + file_path;
        return false;
    }

    std::streamsize size = ifs.tellg();
    if (size < 12)
    {
        out_error = "File too small to be valid glTF/GLB: " + file_path;
        return false;
    }
    ifs.seekg(0, std::ios::beg);

    char header[4] = {0};
    ifs.read(header, 4);
    const bool is_glb = (header[0] == 'g' && header[1] == 'l' && header[2] == 'T' && header[3] == 'F');
    const bool is_json_gltf = (header[0] == '{' || header[0] == ' ' || header[0] == '\n' || header[0] == '\r' || header[0] == '\t');
    if (!is_glb && !is_json_gltf)
    {
        out_error = "Unsupported file header (expected .glb or .gltf): " + file_path;
        return false;
    }

#ifndef HYBRIDWORLD_STANDALONE
    auto asset = std::make_shared<LL::GLTF::Asset>();
    if (!asset->load(file_path, true))
    {
        out_error = "LL::GLTF::Asset::load failed for: " + file_path;
        return false;
    }
    gDebugProgram.bind();
    asset->updateTransforms();
    for (auto& mesh : asset->mMeshes)
    {
        for (auto& primitive : mesh.mPrimitives)
        {
            if (primitive.mVertexBuffer.isNull() &&
                primitive.getVertexCount() > 0 &&
                primitive.getIndexCount() > 0 &&
                primitive.mAttributeMask != 0)
            {
                LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(primitive.mAttributeMask);
                if (vb->allocateBuffer(primitive.getVertexCount(), primitive.getIndexCount()))
                {
                    vb->setBuffer();
                    primitive.mVertexOffset = 0;
                    primitive.mIndexOffset = 0;
                    primitive.upload(vb);
                    vb->unmapBuffer();
                    vb->unbind();
                }
            }
        }
    }
    mAsset = std::move(asset);
#endif

    mScenePath = file_path;
    mConvertYUpToZUp = convert_y_up_to_z_up;
    mLoaded = true;
    return true;
}

void HybridWorldScene::unloadScene()
{
    clearRemoteAvatarProxies();
    clearSelection();
    mObjects.clear();
#ifndef HYBRIDWORLD_STANDALONE
    mGpuMeshes.clear();
    mRuntimeTerrainGpuMeshes.clear();
    mAsset.reset();
#endif
    mScenePath.clear();
    mPackageColliders.clear();
    mHasPackageGroundZ = false;
    mPackageGroundZ = 0.0f;
    mPackageSpawn = {0.0f, 0.0f, 0.0f};
    mPackageSpawnYaw = 0.0f;
    mHasPackageHeightField = false;
    mPackageHeightField = HeightField{};
    mLoaded = false;
}

#ifndef HYBRIDWORLD_STANDALONE
namespace
{
void applySceneSpaceTransform(const HybridWorldSpaceTransform* space_transform)
{
    if (!space_transform)
    {
        const LLVector3 origin = gAgent.getPositionAgent();
        gGL.translatef(origin.mV[VX], origin.mV[VY], origin.mV[VZ]);
        return;
    }
    const HybridTransform& anchor = space_transform->getAnchor();
    gGL.translatef(anchor.position.x, anchor.position.y, anchor.position.z);
    const LLQuaternion rotation(anchor.rotation.x, anchor.rotation.y, anchor.rotation.z, anchor.rotation.w);
    F32 angle = 0.f;
    LLVector3 axis;
    rotation.getAngleAxis(&angle, axis);
    if (angle > 1e-6f)
        gGL.rotatef(angle * 180.f / F_PI, axis.mV[VX], axis.mV[VY], axis.mV[VZ]);
    const F32 scale = space_transform->getScale();
    gGL.scalef(scale, scale, scale);
}

void renderAssetPrimitives(LL::GLTF::Asset& asset, bool convert_y_up_to_z_up,
                           bool want_alpha, bool unlit,
                           const HybridWorldSpaceTransform* space_transform,
                           S32 selected_node_index, S32 selected_primitive_index)
{
    U8 base_variant = want_alpha ? LLGLSLShader::GLTFVariant::ALPHA_BLEND : 0;
    if (unlit)
    {
        base_variant |= LLGLSLShader::GLTFVariant::UNLIT;
    }

    const bool use_gltf_shader = (gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.size() > base_variant);
    if (!use_gltf_shader && want_alpha)
    {
        return;
    }
    if (use_gltf_shader == false)
    {
        // Forward fallback (gDebugProgram) draws with depth test/write enabled
    }

    LLGLDepthTest depth_test(GL_TRUE, want_alpha ? GL_FALSE : GL_TRUE);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);
    applySceneSpaceTransform(space_transform);
    if (convert_y_up_to_z_up)
    {
        // +90 deg around X converts glTF Y-up to SL Z-up
        gGL.rotatef(90.f, 1.f, 0.f, 0.f);
    }

    bool shader_bound = false;
    U8 bound_variant = 0xFF;

    for (size_t node_idx = 0; node_idx < asset.mNodes.size(); ++node_idx)
    {
        const auto& node = asset.mNodes[node_idx];
        if (node.mMesh == LL::GLTF::INVALID_INDEX || node.mMesh >= static_cast<S32>(asset.mMeshes.size()))
        {
            continue;
        }
        auto& mesh = asset.mMeshes[node.mMesh];
        for (auto& primitive : mesh.mPrimitives)
        {
            if (primitive.mVertexBuffer.isNull() || primitive.getVertexCount() == 0 || primitive.getIndexCount() == 0)
            {
                continue;
            }
            const bool is_alpha = (primitive.mShaderVariant & LLGLSLShader::GLTFVariant::ALPHA_BLEND) != 0;
            if (is_alpha != want_alpha)
            {
                continue;
            }
            // Skip rigged primitives in static scene pass (no skin UBO bound)
            if (primitive.mShaderVariant & LLGLSLShader::GLTFVariant::RIGGED)
            {
                continue;
            }

            if (use_gltf_shader)
            {
                U8 variant = static_cast<U8>(base_variant | (primitive.mShaderVariant & LLGLSLShader::GLTFVariant::MULTI_UV));
                if (gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.size() <= variant)
                {
                    variant = base_variant;
                }

                if (!shader_bound || bound_variant != variant)
                {
                    if (!want_alpha)
                    {
                        gGLTFPBRMetallicRoughnessProgram.bind(variant);
                    }
                    else
                    {
                        gPipeline.bindDeferredShader(gGLTFPBRMetallicRoughnessProgram.mGLTFVariants[variant]);
                    }
                    glBindBufferBase(GL_UNIFORM_BUFFER, LLGLSLShader::UB_GLTF_NODES, asset.mNodesUBO);
                    glBindBufferBase(GL_UNIFORM_BUFFER, LLGLSLShader::UB_GLTF_MATERIALS, asset.mMaterialsUBO);
                    gGL.syncMatrices();
                    shader_bound = true;
                    bound_variant = variant;
                }
            }
            else if (!shader_bound)
            {
                gDebugProgram.bind();
                gGL.syncMatrices();
                shader_bound = true;
            }

            const S32 mat_id = primitive.mMaterial;
            const bool double_sided = (mat_id >= 0 && mat_id < static_cast<S32>(asset.mMaterials.size()))
                ? asset.mMaterials[mat_id].mDoubleSided
                : false;
            LLGLDisable cull_face(double_sided ? GL_CULL_FACE : 0);

            if (use_gltf_shader)
            {
                LLFetchedGLTFMaterial::sDefault.bind();
                if (LLGLSLShader::sCurBoundShaderPtr)
                {
                    LLGLSLShader::sCurBoundShaderPtr->uniform1i(LLShaderMgr::GLTF_MATERIAL_ID, mat_id);
                    LLGLSLShader::sCurBoundShaderPtr->uniform1i(LLShaderMgr::GLTF_NODE_ID, static_cast<S32>(node_idx));
                }
            }
            else
            {
                // Forward fallback (GLTF PBR shaders unavailable): immediate-mode flat-colour draw
                // straight from the CPU copy of the primitive. No vertex-attribute mask required.
                if (primitive.mMode == LL::GLTF::Primitive::Mode::TRIANGLES)
                {
                    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
                    gGL.diffuseColor4f(0.15f, 0.35f, 0.55f, 1.0f);
                    gGL.begin(LLRender::TRIANGLES);
                    gGL.color4f(0.15f, 0.35f, 0.55f, 1.0f);
                    for (U32 idx : primitive.mIndexArray)
                    {
                        if (idx < primitive.mPositions.size())
                        {
                            gGL.vertex3fv(primitive.mPositions[idx].getF32ptr());
                        }
                    }
                    gGL.end();
                    gGL.flush();
                }
                continue;
            }

            primitive.mVertexBuffer->setBuffer();
            primitive.mVertexBuffer->drawRangeFast(
                primitive.mGLMode,
                primitive.mVertexOffset,
                primitive.mVertexOffset + primitive.getVertexCount() - 1,
                primitive.getIndexCount(),
                primitive.mIndexOffset);
        }
    }

    // Visual feedback for GLTF mesh selection. The node/primitive indices are
    // scoped to this loaded Asset; they are not persistent editable object IDs.
    if (!want_alpha && selected_node_index >= 0 && selected_primitive_index >= 0 &&
        selected_node_index < static_cast<S32>(asset.mNodes.size()))
    {
        const auto& selected_node = asset.mNodes[selected_node_index];
        if (selected_node.mMesh >= 0 &&
            selected_node.mMesh < static_cast<S32>(asset.mMeshes.size()))
        {
            const auto& primitives = asset.mMeshes[selected_node.mMesh].mPrimitives;
            if (selected_primitive_index < static_cast<S32>(primitives.size()))
            {
                const auto& primitive = primitives[selected_primitive_index];
                if (primitive.mMode == LL::GLTF::Primitive::Mode::TRIANGLES)
                {
                    gDebugProgram.bind();
                    gGL.syncMatrices();
                    gGL.diffuseColor4f(1.0f, 0.78f, 0.12f, 1.0f);
                    gGL.begin(LLRender::LINES);
                    const auto emit_vertex = [&](U32 index)
                    {
                        if (index >= primitive.mPositions.size()) return;
                        const F32* p = primitive.mPositions[index].getF32ptr();
                        const glm::vec4 asset_position =
                            selected_node.mAssetMatrix * glm::vec4(p[0], p[1], p[2], 1.0f);
                        gGL.vertex3f(asset_position.x, asset_position.y, asset_position.z);
                    };
                    for (size_t i = 0; i + 2 < primitive.mIndexArray.size(); i += 3)
                    {
                        const U32 a = primitive.mIndexArray[i];
                        const U32 b = primitive.mIndexArray[i + 1];
                        const U32 c = primitive.mIndexArray[i + 2];
                        emit_vertex(a); emit_vertex(b);
                        emit_vertex(b); emit_vertex(c);
                        emit_vertex(c); emit_vertex(a);
                    }
                    gGL.end();
                    gGL.flush();
                }
            }
        }
    }

    gGL.popMatrix();
    gGL.syncMatrices();
}

// First visible pass for scene-owned authoring objects. Registered primitives are
// expanded to CPU triangle lists here and drawn with the forward/debug path. GPU mesh
// buffers, vertex normals and UVs are a separate follow-up.
bool buildGpuPrimitiveMesh(const HybridWorldObject& object, HybridWorldGpuMesh& out_mesh)
{
    const std::vector<HWVec3>& triangles = primitiveTriangles(object.primitive_shape);
    if (triangles.empty() || triangles.size() > 65535) return false;

    LLPointer<LLVertexBuffer> buffer = new LLVertexBuffer(
        LLVertexBuffer::MAP_VERTEX | LLVertexBuffer::MAP_NORMAL | LLVertexBuffer::MAP_TEXCOORD0);
    if (!buffer->allocateBuffer(static_cast<U32>(triangles.size()), 0)) return false;

    LLStrider<LLVector3> positions;
    LLStrider<LLVector3> normals;
    LLStrider<LLVector2> texcoords;
    if (!buffer->getVertexStrider(positions) ||
        !buffer->getNormalStrider(normals) ||
        !buffer->getTexCoord0Strider(texcoords))
    {
        buffer->unmapBuffer();
        return false;
    }

    constexpr float pi = 3.14159265358979323846f;
    constexpr float inv_two_pi = 1.0f / (2.0f * pi);
    constexpr float major_radius = 0.34f;
    for (size_t i = 0; i + 2 < triangles.size(); i += 3)
    {
        const HWVec3& a = triangles[i];
        const HWVec3& b = triangles[i + 1];
        const HWVec3& c = triangles[i + 2];
        const HWVec3 e1(b.x-a.x,b.y-a.y,b.z-a.z);
        const HWVec3 e2(c.x-a.x,c.y-a.y,c.z-a.z);
        HWVec3 face_normal(e1.y*e2.z-e1.z*e2.y,
                           e1.z*e2.x-e1.x*e2.z,
                           e1.x*e2.y-e1.y*e2.x);
        const float face_length = face_normal.length();
        if (face_length > 1e-7f) face_normal = face_normal * (1.f / face_length);

        const bool cylinder_cap = object.primitive_shape == HybridWorldPrimitiveShape::Cylinder &&
            std::abs(a.z-b.z)<1e-5f && std::abs(b.z-c.z)<1e-5f &&
            (std::abs(a.z-0.5f)<1e-5f || std::abs(a.z+0.5f)<1e-5f);
        const bool cone_cap = object.primitive_shape == HybridWorldPrimitiveShape::Cone &&
            std::abs(a.z+0.5f)<1e-5f && std::abs(b.z+0.5f)<1e-5f &&
            std::abs(c.z+0.5f)<1e-5f;
        const bool cylinder_side = object.primitive_shape == HybridWorldPrimitiveShape::Cylinder && !cylinder_cap;
        const bool cone_side = object.primitive_shape == HybridWorldPrimitiveShape::Cone && !cone_cap;

        float u[3] = {0.f,0.f,0.f};
        float v[3] = {0.f,0.f,0.f};
        for (size_t j=0;j<3;++j)
        {
            const HWVec3& p=triangles[i+j];
            HWVec3 normal=face_normal;
            switch (object.primitive_shape)
            {
                case HybridWorldPrimitiveShape::Sphere:
                {
                    normal=p;
                    const float n=normal.length();
                    if(n>1e-7f) normal=normal*(1.f/n);
                    u[j]=std::atan2(p.y,p.x)*inv_two_pi+0.5f;
                    v[j]=std::asin(std::max(-1.f,std::min(1.f,2.f*p.z)))/pi+0.5f;
                    break;
                }
                case HybridWorldPrimitiveShape::Torus:
                {
                    const float radial=std::sqrt(p.x*p.x+p.y*p.y);
                    const float safe_radial=std::max(radial,1e-7f);
                    normal=HWVec3(p.x-major_radius*p.x/safe_radial,
                                  p.y-major_radius*p.y/safe_radial,p.z);
                    const float n=normal.length();
                    if(n>1e-7f) normal=normal*(1.f/n);
                    u[j]=std::atan2(p.y,p.x)*inv_two_pi+0.5f;
                    v[j]=std::atan2(p.z,radial-major_radius)*inv_two_pi+0.5f;
                    break;
                }
                case HybridWorldPrimitiveShape::Cylinder:
                    if(cylinder_cap)
                    {
                        normal=HWVec3(0.f,0.f,a.z>0.f?1.f:-1.f);
                        u[j]=p.x+0.5f; v[j]=p.y+0.5f;
                    }
                    else
                    {
                        normal=HWVec3(p.x,p.y,0.f);
                        const float n=normal.length();
                        if(n>1e-7f) normal=normal*(1.f/n);
                        u[j]=std::atan2(p.y,p.x)*inv_two_pi+0.5f;
                        v[j]=p.z+0.5f;
                    }
                    break;
                case HybridWorldPrimitiveShape::Cone:
                    if(cone_cap)
                    {
                        normal=HWVec3(0.f,0.f,-1.f);
                        u[j]=p.x+0.5f; v[j]=p.y+0.5f;
                    }
                    else
                    {
                        normal=HWVec3(p.x,p.y,0.5f);
                        const float n=normal.length();
                        if(n>1e-7f) normal=normal*(1.f/n);
                        u[j]=std::atan2(p.y,p.x)*inv_two_pi+0.5f;
                        v[j]=p.z+0.5f;
                    }
                    break;
                case HybridWorldPrimitiveShape::Box:
                default:
                    if(std::abs(face_normal.x)>=std::abs(face_normal.y) &&
                       std::abs(face_normal.x)>=std::abs(face_normal.z))
                    { u[j]=p.y+0.5f; v[j]=p.z+0.5f; }
                    else if(std::abs(face_normal.y)>=std::abs(face_normal.z))
                    { u[j]=p.x+0.5f; v[j]=p.z+0.5f; }
                    else
                    { u[j]=p.x+0.5f; v[j]=p.y+0.5f; }
                    break;
            }
            *positions++ = LLVector3(p.x,p.y,p.z);
            *normals++ = LLVector3(normal.x,normal.y,normal.z);
        }

        // Keep triangles crossing the angular seam locally continuous.
        const float min_u=std::min(u[0],std::min(u[1],u[2]));
        const float max_u=std::max(u[0],std::max(u[1],u[2]));
        if(max_u-min_u>0.5f)
            for(float& value:u) if(value<0.5f) value+=1.f;

        for(size_t j=0;j<3;++j)
            *texcoords++=LLVector2(u[j],v[j]);
    }

    buffer->unmapBuffer();
    out_mesh.vertex_buffer = buffer;
    out_mesh.shape = object.primitive_shape;
    return true;
}

bool buildGpuTerrainChunkMesh(const HybridWorldTerrainRuntime& terrain,
                             const HybridWorldTerrainChunk& chunk,
                             HybridWorldTerrainGpuMesh& out_mesh)
{
    const U32 n = chunk.samples_per_side;
    if (n < 2 || n > 129 || chunk.elevations.size() != static_cast<std::size_t>(n) * n)
        return false;
    const U64 count = static_cast<U64>(n - 1) * (n - 1) * 6;
    if (count == 0 || count > std::numeric_limits<U32>::max()) return false;

    LLPointer<LLVertexBuffer> buffer = new LLVertexBuffer(
        LLVertexBuffer::MAP_VERTEX | LLVertexBuffer::MAP_NORMAL | LLVertexBuffer::MAP_TEXCOORD0);
    if (!buffer->allocateBuffer(static_cast<U32>(count), 0)) return false;
    LLStrider<LLVector3> positions, normals;
    LLStrider<LLVector2> texcoords;
    if (!buffer->getVertexStrider(positions) || !buffer->getNormalStrider(normals) ||
        !buffer->getTexCoord0Strider(texcoords))
    {
        buffer->unmapBuffer();
        return false;
    }

    const auto height = [&chunk, n](U32 x, U32 y) {
        return chunk.elevations[static_cast<std::size_t>(y) * n + x];
    };
    const auto emit = [&](U32 x, U32 y) {
        const double px = static_cast<double>(chunk.chunk_x) * chunk.chunk_world_size + x * chunk.sample_spacing;
        const double py = static_cast<double>(chunk.chunk_y) * chunk.chunk_world_size + y * chunk.sample_spacing;
        const float center_height = height(x, y);
        const float spacing = static_cast<float>(chunk.sample_spacing);
        GroundSample left_sample, right_sample, down_sample, up_sample;
        const bool has_left = terrain.sample(static_cast<float>(px - spacing), static_cast<float>(py), left_sample);
        const bool has_right = terrain.sample(static_cast<float>(px + spacing), static_cast<float>(py), right_sample);
        const bool has_down = terrain.sample(static_cast<float>(px), static_cast<float>(py - spacing), down_sample);
        const bool has_up = terrain.sample(static_cast<float>(px), static_cast<float>(py + spacing), up_sample);
        float dx = 0.f, dy = 0.f;
        if (has_left && has_right)
            dx = (right_sample.height - left_sample.height) / (2.f * spacing);
        else if (has_right)
            dx = (right_sample.height - center_height) / spacing;
        else if (has_left)
            dx = (center_height - left_sample.height) / spacing;
        else
        {
            const U32 xl = x ? x - 1 : x, xr = std::min(x + 1, n - 1);
            dx = (height(xr, y) - height(xl, y)) /
                (static_cast<float>(xr - xl) * spacing);
        }
        if (has_down && has_up)
            dy = (up_sample.height - down_sample.height) / (2.f * spacing);
        else if (has_up)
            dy = (up_sample.height - center_height) / spacing;
        else if (has_down)
            dy = (center_height - down_sample.height) / spacing;
        else
        {
            const U32 yd = y ? y - 1 : y, yu = std::min(y + 1, n - 1);
            dy = (height(x, yu) - height(x, yd)) /
                (static_cast<float>(yu - yd) * spacing);
        }
        HWVec3 normal(-dx, -dy, 1.f);
        const float length = normal.length();
        if (length > 1e-7f) normal = normal * (1.f / length);
        *positions++ = LLVector3(static_cast<F32>(px), static_cast<F32>(py), height(x, y));
        *normals++ = LLVector3(normal.x, normal.y, normal.z);
        *texcoords++ = LLVector2(static_cast<F32>(x) / (n - 1), static_cast<F32>(y) / (n - 1));
    };

    for (U32 y = 0; y + 1 < n; ++y)
        for (U32 x = 0; x + 1 < n; ++x)
        {
            emit(x, y); emit(x + 1, y); emit(x + 1, y + 1);
            emit(x, y); emit(x + 1, y + 1); emit(x, y + 1);
        }
    buffer->unmapBuffer();
    out_mesh.vertex_buffer = buffer;
    out_mesh.version = chunk.version;
    return true;
}

void renderRuntimeTerrain(const HybridWorldTerrainRuntime& terrain,
    std::map<std::pair<int32_t, int32_t>, std::shared_ptr<HybridWorldTerrainGpuMesh>>& meshes,
    const HybridWorldSpaceTransform* space_transform)
{
    const auto& chunks = terrain.chunks();
    for (auto it = meshes.begin(); it != meshes.end(); )
        if (chunks.find(it->first) == chunks.end()) it = meshes.erase(it); else ++it;
    if (chunks.empty()) { meshes.clear(); return; }

    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE);
    LLGLDisable cull_face(GL_CULL_FACE);
    gDebugProgram.bind();
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);
    applySceneSpaceTransform(space_transform);
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    gGL.diffuseColor4f(0.34f, 0.43f, 0.28f, 1.f);
    for (const auto& entry : chunks)
    {
        auto& cached = meshes[entry.first];
        if (!cached || cached->version != entry.second.version || cached->vertex_buffer.isNull())
        {
            auto replacement = std::make_shared<HybridWorldTerrainGpuMesh>();
            if (!buildGpuTerrainChunkMesh(terrain, entry.second, *replacement))
            {
                meshes.erase(entry.first);
                continue;
            }
            cached = replacement;
        }
        cached->vertex_buffer->setBuffer();
        cached->vertex_buffer->drawArrays(LLRender::TRIANGLES, 0, cached->vertex_buffer->getNumVerts());
        LLVertexBuffer::unbind();
    }
    gGL.popMatrix();
}

void renderRegisteredObjects(const std::map<std::string, HybridWorldObject>& objects,
                             std::map<std::string, std::shared_ptr<HybridWorldGpuMesh>>& gpu_meshes,
                             const std::string& selected_id,
                             const HybridWorldSpaceTransform* space_transform)
{
    if (objects.empty()) { gpu_meshes.clear(); return; }

    for (auto it = gpu_meshes.begin(); it != gpu_meshes.end(); )
    {
        if (objects.find(it->first) == objects.end()) it = gpu_meshes.erase(it);
        else ++it;
    }

    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE);
    LLGLDisable cull_face(GL_CULL_FACE);
    gDebugProgram.bind();
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);
    applySceneSpaceTransform(space_transform);
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

    for (const auto& entry : objects)
    {
        const HybridWorldObject& object = entry.second;
        if (object.kind != HybridWorldObjectKind::Primitive) continue;

        auto& cached = gpu_meshes[entry.first];
        if (!cached || cached->shape != object.primitive_shape ||
            cached->vertex_buffer.isNull())
        {
            cached = std::make_shared<HybridWorldGpuMesh>();
            if (!buildGpuPrimitiveMesh(object, *cached))
            {
                gpu_meshes.erase(entry.first);
                continue;
            }
        }

        const bool selected = object.id == selected_id;
        const HybridWorldMaterial& material = object.material;
        gGL.diffuseColor4f(selected ? 0.95f : material.base_color[0],
                           selected ? 0.72f : material.base_color[1],
                           selected ? 0.12f : material.base_color[2],
                           selected ? 1.0f : material.base_color[3]);

        gGL.pushMatrix();
        gGL.translatef(object.transform.position.x,object.transform.position.y,object.transform.position.z);
        const LLQuaternion rotation(object.transform.rotation.x,object.transform.rotation.y,
                                    object.transform.rotation.z,object.transform.rotation.w);
        F32 angle = 0.f;
        LLVector3 axis;
        rotation.getAngleAxis(&angle,axis);
        if (angle > 1e-6f)
            gGL.rotatef(angle * 180.f / F_PI,axis.mV[VX],axis.mV[VY],axis.mV[VZ]);
        gGL.scalef(object.transform.scale.x,object.transform.scale.y,object.transform.scale.z);

        cached->vertex_buffer->setBuffer();
        cached->vertex_buffer->drawArrays(LLRender::TRIANGLES,0,cached->vertex_buffer->getNumVerts());
        LLVertexBuffer::unbind();
        gGL.popMatrix();

        if (selected)
        {
            HWVec3 bounds[8];
            static const HWVec3 corners[8] = {
                HWVec3(-0.5f,-0.5f,-0.5f), HWVec3(0.5f,-0.5f,-0.5f),
                HWVec3(0.5f,0.5f,-0.5f), HWVec3(-0.5f,0.5f,-0.5f),
                HWVec3(-0.5f,-0.5f,0.5f), HWVec3(0.5f,-0.5f,0.5f),
                HWVec3(0.5f,0.5f,0.5f), HWVec3(-0.5f,0.5f,0.5f)
            };
            static const S32 edges[24] = {
                0,1,1,2,2,3,3,0,4,5,5,6,6,7,7,4,0,4,1,5,2,6,3,7
            };
            for (int i=0;i<8;++i)
            {
                const HWVec3 scaled(corners[i].x*object.transform.scale.x,
                                    corners[i].y*object.transform.scale.y,
                                    corners[i].z*object.transform.scale.z);
                bounds[i]=object.transform.position+rotateByQuaternion(object.transform.rotation,scaled);
            }
            gGL.diffuseColor4f(1.0f,0.85f,0.15f,1.0f);
            gGL.begin(LLRender::LINES);
            for (int i=0;i<24;++i)
            {
                const HWVec3& v=bounds[edges[i]];
                gGL.vertex3f(v.x,v.y,v.z);
            }
            gGL.end();
        }
    }

    gGL.popMatrix();
    gGL.syncMatrices();
}

} // namespace

bool HybridWorldScene::updateRemoteAvatarProxy(const std::string& session_id,
                                                    const HybridTransform& pose,
                                                    MotionState motion_state,
                                                    bool grounded)
{
    const HWQuat& input_rotation = pose.rotation;
    const float rotation_norm_sq =
        input_rotation.x * input_rotation.x + input_rotation.y * input_rotation.y +
        input_rotation.z * input_rotation.z + input_rotation.w * input_rotation.w;
    if (!mLoaded || !isValidHybridWorldObjectId(session_id) ||
        !std::isfinite(pose.position.x) || !std::isfinite(pose.position.y) ||
        !std::isfinite(pose.position.z) ||
        std::abs(pose.position.x) > 1000000.0f ||
        std::abs(pose.position.y) > 1000000.0f ||
        std::abs(pose.position.z) > 1000000.0f ||
        !std::isfinite(rotation_norm_sq) || rotation_norm_sq < 1e-8f ||
        !std::isfinite(input_rotation.x) || !std::isfinite(input_rotation.y) ||
        !std::isfinite(input_rotation.z) || !std::isfinite(input_rotation.w))
        return false;

    const float inverse_rotation_norm = 1.0f / std::sqrt(rotation_norm_sq);
    const HWQuat rotation{
        input_rotation.x * inverse_rotation_norm,
        input_rotation.y * inverse_rotation_norm,
        input_rotation.z * inverse_rotation_norm,
        input_rotation.w * inverse_rotation_norm};

    auto ids_it = mRemoteAvatarProxies.find(session_id);
    if (ids_it == mRemoteAvatarProxies.end())
    {
        std::string seed = session_id;
        RemoteAvatarProxyIds ids;
        for (unsigned int attempt = 0; attempt < 32; ++attempt)
        {
            const std::string suffix = attempt == 0 ? std::string() : ("/" + std::to_string(attempt));
            ids.body_id = remoteAvatarObjectId(seed + suffix + "/body");
            ids.head_id = remoteAvatarObjectId(seed + suffix + "/head");
            if (ids.body_id != ids.head_id &&
                mRemoteAvatarObjects.find(ids.body_id) == mRemoteAvatarObjects.end() &&
                mRemoteAvatarObjects.find(ids.head_id) == mRemoteAvatarObjects.end())
                break;
            ids.body_id.clear();
            ids.head_id.clear();
        }
        if (ids.body_id.empty() || ids.head_id.empty())
            return false;

        HybridWorldObject body;
        body.id = ids.body_id;
        body.kind = HybridWorldObjectKind::Primitive;
        body.primitive_shape = HybridWorldPrimitiveShape::Cylinder;
        body.material.base_color[0] = 0.28f;
        body.material.base_color[1] = 0.48f;
        body.material.base_color[2] = 0.78f;
        body.material.base_color[3] = 1.0f;

        HybridWorldObject head;
        head.id = ids.head_id;
        head.kind = HybridWorldObjectKind::Primitive;
        head.primitive_shape = HybridWorldPrimitiveShape::Sphere;
        head.material.base_color[0] = 0.78f;
        head.material.base_color[1] = 0.66f;
        head.material.base_color[2] = 0.54f;
        head.material.base_color[3] = 1.0f;

        mRemoteAvatarObjects.emplace(body.id, body);
        mRemoteAvatarObjects.emplace(head.id, head);
        ids_it = mRemoteAvatarProxies.emplace(session_id, std::move(ids)).first;
    }

    const HWVec3 body_offset = rotateByQuaternion(rotation, HWVec3(0.0f, 0.0f, 0.82f));
    const HWVec3 head_offset = rotateByQuaternion(rotation, HWVec3(0.0f, 0.0f, 1.58f));
    auto body_it = mRemoteAvatarObjects.find(ids_it->second.body_id);
    auto head_it = mRemoteAvatarObjects.find(ids_it->second.head_id);
    if (body_it == mRemoteAvatarObjects.end() || head_it == mRemoteAvatarObjects.end())
        return false;

    body_it->second.transform.position = pose.position + body_offset;
    body_it->second.transform.rotation = rotation;
    body_it->second.transform.scale = {0.48f, 0.34f, 0.88f};
    head_it->second.transform.position = pose.position + head_offset;
    head_it->second.transform.rotation = rotation;
    head_it->second.transform.scale = {0.29f, 0.29f, 0.29f};

    if (motion_state == MotionState::Fly || !grounded)
    {
        body_it->second.material.base_color[0] = 0.18f;
        body_it->second.material.base_color[1] = 0.62f;
        body_it->second.material.base_color[2] = 0.88f;
    }
    else if (motion_state == MotionState::Run)
    {
        body_it->second.material.base_color[0] = 0.78f;
        body_it->second.material.base_color[1] = 0.38f;
        body_it->second.material.base_color[2] = 0.16f;
    }
    else
    {
        body_it->second.material.base_color[0] = 0.28f;
        body_it->second.material.base_color[1] = 0.48f;
        body_it->second.material.base_color[2] = 0.78f;
    }
    ++body_it->second.revision;
    ++head_it->second.revision;
    return true;
}

bool HybridWorldScene::removeRemoteAvatarProxy(const std::string& session_id)
{
    auto it = mRemoteAvatarProxies.find(session_id);
    if (it == mRemoteAvatarProxies.end())
        return false;
#ifndef HYBRIDWORLD_STANDALONE
    mRemoteAvatarGpuMeshes.erase(it->second.body_id);
    mRemoteAvatarGpuMeshes.erase(it->second.head_id);
#endif
    mRemoteAvatarObjects.erase(it->second.body_id);
    mRemoteAvatarObjects.erase(it->second.head_id);
    mRemoteAvatarProxies.erase(it);
    return true;
}

void HybridWorldScene::clearRemoteAvatarProxies()
{
    mRemoteAvatarProxies.clear();
    mRemoteAvatarObjects.clear();
#ifndef HYBRIDWORLD_STANDALONE
    mRemoteAvatarGpuMeshes.clear();
#endif
}

void HybridWorldScene::renderOpaque(bool unlit)
{
    if (!mLoaded) return;
    auto& controller = HybridWorldController::instance();
    const HybridWorldSpaceTransform* space_transform =
        controller.hasSpaceTransform() ? &controller.spaceTransform() : nullptr;
    // Runtime terrain is already in InRealm Z-up scene-local coordinates.
    // Keep it separate from glTF's optional Y-up conversion and cache per chunk.
    if (auto* character = dynamic_cast<HybridWorldCharacterController*>(&controller.locomotion()))
        renderRuntimeTerrain(character->runtimeTerrain(), mRuntimeTerrainGpuMeshes, space_transform);
    else
        mRuntimeTerrainGpuMeshes.clear();

    // Always enter the scene renderer when an asset is loaded. The renderer
    // selects the PBR path when available and its CPU/immediate-mode fallback
    // otherwise; gating here would make the fallback unreachable.
    if (mAsset)
        renderAssetPrimitives(*mAsset, mConvertYUpToZUp, false, unlit, space_transform,
                              mSelectedGltfNodeIndex, mSelectedGltfPrimitiveIndex);
    renderRegisteredObjects(mObjects, mGpuMeshes, mSelectedObjectId, space_transform);
    renderRegisteredObjects(mRemoteAvatarObjects, mRemoteAvatarGpuMeshes, std::string(), space_transform);
}

void HybridWorldScene::renderAlpha(bool unlit)
{
    if (!mLoaded || !mAsset) return;
    // Transparent GLTF geometry requires the alpha-blend PBR variant. Do not
    // redraw the entire asset as opaque in this pass when that variant is absent:
    // opaque fallback rendering is already handled by renderOpaque().
    const U8 alpha_variant = static_cast<U8>(LLGLSLShader::GLTFVariant::ALPHA_BLEND |
        (unlit ? LLGLSLShader::GLTFVariant::UNLIT : 0));
    if (gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.size() <= alpha_variant) return;
    const auto& controller = HybridWorldController::instance();
    const HybridWorldSpaceTransform* space_transform =
        controller.hasSpaceTransform() ? &controller.spaceTransform() : nullptr;
    renderAssetPrimitives(*mAsset, mConvertYUpToZUp, true, unlit, space_transform,
                          mSelectedGltfNodeIndex, mSelectedGltfPrimitiveIndex);
}
#endif

} // namespace hybridworld
