#include "hybridworld_scene.h"
#include "hybridworld_object.h"

#include <cstdint>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#ifndef HYBRIDWORLD_STANDALONE
#include "../llviewerprecompiledheaders.h"
#include "../llagent.h"
#include "../gltfscenemanager.h"
#include "../gltf/asset.h"
#include "../pipeline.h"
#include "../llfetchedgltfmaterial.h"
#include "llglslshader.h"
#include "../llviewershadermgr.h"
#include "llrender.h"
#endif

namespace hybridworld
{

bool HybridWorldScene::createPrimitive(const std::string& id, HybridWorldPrimitiveShape shape,
                                         const HybridWorldObjectTransform& transform, std::string& out_error)
{
    if (!mLoaded) { out_error = "HybridWorld scene is not loaded"; return false; }
    if (!isValidHybridWorldObjectId(id)) { out_error = "Object ID must be an Otherlife UUID"; return false; }
    if (!isValidHybridWorldObjectTransform(transform)) { out_error = "Invalid object transform"; return false; }
    if (mObjects.find(id) != mObjects.end()) { out_error = "Object ID already exists"; return false; }

    HybridWorldObject object;
    object.id = id;
    object.kind = HybridWorldObjectKind::Primitive;
    object.primitive_shape = shape;
    object.transform = transform;
    mObjects.emplace(id, object);
    return true;
}

bool HybridWorldScene::createGltfInstance(const std::string& id, const std::string& asset_uri,
                                          const HybridWorldObjectTransform& transform, std::string& out_error)
{
    if (!mLoaded) { out_error = "HybridWorld scene is not loaded"; return false; }
    if (!isValidHybridWorldObjectId(id)) { out_error = "Object ID must be an Otherlife UUID"; return false; }
    if (!isApprovedHybridWorldAssetUri(asset_uri)) { out_error = "Asset URI is not approved"; return false; }
    if (!isValidHybridWorldObjectTransform(transform)) { out_error = "Invalid object transform"; return false; }
    if (mObjects.find(id) != mObjects.end()) { out_error = "Object ID already exists"; return false; }

    HybridWorldObject object;
    object.id = id;
    object.kind = HybridWorldObjectKind::GltfInstance;
    object.asset_uri = asset_uri;
    object.transform = transform;
    mObjects.emplace(id, object);
    return true;
}

bool HybridWorldScene::removeObject(const std::string& id)
{
    auto it = mObjects.find(id);
    if (it == mObjects.end()) return false;
    if (mSelectedObjectId == id) clearSelection();
    mObjects.erase(it);
    return true;
}

bool HybridWorldScene::setObjectTransform(const std::string& id, const HybridWorldObjectTransform& transform)
{
    if (!isValidHybridWorldObjectTransform(transform)) return false;
    auto it = mObjects.find(id);
    if (it == mObjects.end()) return false;
    it->second.transform = transform;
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

bool intersectUnitBox(const HWVec3& origin, const HWVec3& direction, float& distance, HWVec3& normal)
{
    const float o[3] = {origin.x, origin.y, origin.z};
    const float d[3] = {direction.x, direction.y, direction.z};
    float t_min = -std::numeric_limits<float>::infinity();
    float t_max = std::numeric_limits<float>::infinity();
    int near_axis = -1;
    float near_sign = 0.0f;
    for (int axis = 0; axis < 3; ++axis)
    {
        if (std::abs(d[axis]) < 0.000001f)
        {
            if (o[axis] < -0.5f || o[axis] > 0.5f) return false;
            continue;
        }
        float t1 = (-0.5f - o[axis]) / d[axis];
        float t2 = ( 0.5f - o[axis]) / d[axis];
        float sign = -1.0f;
        if (t1 > t2) { std::swap(t1, t2); sign = 1.0f; }
        if (t1 > t_min) { t_min = t1; near_axis = axis; near_sign = sign; }
        t_max = std::min(t_max, t2);
        if (t_min > t_max) return false;
    }
    const float t = t_min >= 0.0f ? t_min : t_max;
    if (t < 0.0f || !std::isfinite(t)) return false;
    distance = t;
    normal = HWVec3(0,0,0);
    if (near_axis >= 0)
    {
        if (near_axis == 0) normal.x = near_sign;
        if (near_axis == 1) normal.y = near_sign;
        if (near_axis == 2) normal.z = near_sign;
    }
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

        float local_t = 0.0f;
        HWVec3 local_normal;
        if (!intersectUnitBox(local_origin, local_direction, local_t, local_normal)) continue;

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
    // The imported scene asset is rendered at the Agent's current region-local
    // position. Convert the same world-space ray into the Asset's local frame
    // and delegate triangle tests to the Viewer GLTF primitive octrees.
    if (mAsset)
    {
        const LLVector3 anchor = gAgent.getPositionAgent();
        const HWVec3 anchor_hw(anchor.mV[VX], anchor.mV[VY], anchor.mV[VZ]);
        const HWVec3 relative_start = ray.origin - anchor_hw;
        const HWVec3 relative_end = ray.origin + world_direction * nearest - anchor_hw;

        const auto to_asset_space = [this](const HWVec3& p) -> HWVec3
        {
            return mConvertYUpToZUp ? HWVec3(p.x, p.z, -p.y) : p;
        };
        const auto from_asset_space = [this](const HWVec3& p) -> HWVec3
        {
            return mConvertYUpToZUp ? HWVec3(p.x, -p.z, p.y) : p;
        };

        const HWVec3 asset_start_hw = to_asset_space(relative_start);
        const HWVec3 asset_end_hw = to_asset_space(relative_end);
        const LLVector3 asset_start_vec(asset_start_hw.x, asset_start_hw.y, asset_start_hw.z);
        const LLVector3 asset_end_vec(asset_end_hw.x, asset_end_hw.y, asset_end_hw.z);
        LLVector4a asset_start;
        LLVector4a asset_end;
        LLVector4a asset_intersection;
        LLVector4a asset_normal;
        asset_start.load3(asset_start_vec.mV);
        asset_end.load3(asset_end_vec.mV);

        S32 primitive_index = -1;
        const S32 node_index = mAsset->lineSegmentIntersect(
            asset_start, asset_end, &asset_intersection, nullptr,
            &asset_normal, nullptr, &primitive_index);

        if (node_index >= 0)
        {
            const F32* hit = asset_intersection.getF32ptr();
            const F32* normal = asset_normal.getF32ptr();
            const HWVec3 asset_hit(hit[0], hit[1], hit[2]);
            const HWVec3 world_hit = anchor_hw + from_asset_space(asset_hit);
            const float world_distance = (world_hit - ray.origin).length();

            if (world_distance <= nearest)
            {
                HWVec3 world_normal = from_asset_space(HWVec3(normal[0], normal[1], normal[2]));
                const float normal_length = world_normal.length();
                if (normal_length > 0.000001f)
                {
                    world_normal = world_normal * (1.0f / normal_length);
                }

                nearest_hit.kind = HybridWorldRayHitKind::SceneAsset;
                nearest_hit.object_id.clear();
                nearest_hit.asset_uri = mScenePath;
                nearest_hit.asset_node_index = node_index;
                nearest_hit.asset_primitive_index = primitive_index;
                nearest_hit.distance = world_distance;
                nearest_hit.world_position = world_hit;
                nearest_hit.world_normal = world_normal;
                nearest = world_distance;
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
    return selectObject(hit.object_id);
}

bool HybridWorldScene::selectObject(const std::string& id)
{
    HybridWorldRayHit hit;
    hit.kind = HybridWorldRayHitKind::RegisteredObject;
    hit.object_id = id;
    return selectHit(hit);
}

bool HybridWorldScene::selectHit(const HybridWorldRayHit& hit)
{
    if (!mLoaded)
    {
        return false;
    }

    if (hit.kind == HybridWorldRayHitKind::RegisteredObject)
    {
        if (hit.object_id.empty() || mObjects.find(hit.object_id) == mObjects.end())
        {
            return false;
        }
        mSelectedObjectId = hit.object_id;
    }
    else
    {
        // Node/primitive indices are scoped to this exact loaded scene asset.
        if (hit.asset_uri.empty() || hit.asset_uri != mScenePath ||
            hit.asset_node_index < 0 || hit.asset_primitive_index < 0)
        {
            return false;
        }
        mSelectedObjectId.clear();
    }

    mSelectedHit = hit;
    mHasSelectedHit = true;
    return true;
}

const HybridWorldObject* HybridWorldScene::getSelectedObject() const
{
    return findObject(mSelectedObjectId);
}

HybridWorldScene::~HybridWorldScene()
{
    unloadScene();
}

bool HybridWorldScene::loadScene(const std::string& file_path, bool convert_y_up_to_z_up, std::string& out_error)
{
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
    const bool is_json_gltf = (header[0] == '{' || header[0] == ' ' || header[0] == '
' || header[0] == '\r' || header[0] == '\t');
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
    clearSelection();
    mObjects.clear();
#ifndef HYBRIDWORLD_STANDALONE
    mAsset.reset();
#endif
    mScenePath.clear();
    mLoaded = false;
}

#ifndef HYBRIDWORLD_STANDALONE
namespace
{
void renderAssetPrimitives(LL::GLTF::Asset& asset, bool convert_y_up_to_z_up, bool want_alpha, bool unlit, bool forward_unlit = false)
{
    U8 base_variant = want_alpha ? LLGLSLShader::GLTFVariant::ALPHA_BLEND :
        ((unlit || forward_unlit) ? LLGLSLShader::GLTFVariant::UNLIT : 0);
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
    const LLVector3 origin = gAgent.getPositionAgent();
    gGL.translatef(origin.mV[VX], origin.mV[VY], origin.mV[VZ]);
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
            const bool material_unlit = (primitive.mShaderVariant & LLGLSLShader::GLTFVariant::UNLIT) != 0;
            if (!want_alpha && (unlit || material_unlit) != forward_unlit)
            {
                // Lit opaque primitives belong in the deferred G-buffer. Unlit opaque
                // primitives write final colour and belong in the forward screen pass.
                continue;
            }
            // Skip rigged primitives in static scene pass (no skin UBO bound)
            if (primitive.mShaderVariant & LLGLSLShader::GLTFVariant::RIGGED)
            {
                continue;
            }

            if (use_gltf_shader)
            {
                // Preserve material-level KHR_materials_unlit as well as the
                // multi-UV permutation. The global unlit argument remains an override.
                U8 variant = static_cast<U8>(
                    base_variant |
                    (primitive.mShaderVariant & (LLGLSLShader::GLTFVariant::UNLIT |
                                                 LLGLSLShader::GLTFVariant::MULTI_UV)));
                if (gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.size() <= variant)
                {
                    // Do not silently shade an explicitly unlit material with the lit
                    // G-buffer variant when its required permutation is unavailable.
                    if ((variant & LLGLSLShader::GLTFVariant::UNLIT) != 0 &&
                        (base_variant & LLGLSLShader::GLTFVariant::UNLIT) == 0)
                    {
                        continue;
                    }
                    // The base variant preserves UNLIT in the forward opaque pass;
                    // only the optional multi-UV permutation may be dropped.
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

    gGL.popMatrix();
    gGL.syncMatrices();
}

// First visible pass for scene-owned authoring objects. All registered shapes currently
// use a unit-box proxy; exact sphere/cylinder/cone/torus meshes follow in the mesh pass.
void renderRegisteredObjects(const std::map<std::string, HybridWorldObject>& objects,
                             const std::string& selected_id)
{
    if (objects.empty()) return;

    const LLVector3 anchor = gAgent.getPositionAgent();
    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE);
    LLGLDisable cull_face(GL_CULL_FACE);
    gDebugProgram.bind();
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);
    gGL.translatef(anchor.mV[VX], anchor.mV[VY], anchor.mV[VZ]);
    gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

    static const S32 triangles[36] = {
        0,2,1, 0,3,2, 4,5,6, 4,6,7,
        0,1,5, 0,5,4, 3,7,6, 3,6,2,
        0,4,7, 0,7,3, 1,2,6, 1,6,5
    };
    static const HWVec3 corners[8] = {
        HWVec3(-0.5f,-0.5f,-0.5f), HWVec3(0.5f,-0.5f,-0.5f),
        HWVec3(0.5f,0.5f,-0.5f), HWVec3(-0.5f,0.5f,-0.5f),
        HWVec3(-0.5f,-0.5f,0.5f), HWVec3(0.5f,-0.5f,0.5f),
        HWVec3(0.5f,0.5f,0.5f), HWVec3(-0.5f,0.5f,0.5f)
    };
    static const S32 edges[24] = {
        0,1, 1,2, 2,3, 3,0, 4,5, 5,6, 6,7, 7,4, 0,4, 1,5, 2,6, 3,7
    };

    for (const auto& entry : objects)
    {
        const HybridWorldObject& object = entry.second;
        const bool selected = object.id == selected_id;
        HWVec3 world[8];
        for (S32 i = 0; i < 8; ++i)
        {
            const HWVec3 scaled(corners[i].x * object.transform.scale.x,
                                corners[i].y * object.transform.scale.y,
                                corners[i].z * object.transform.scale.z);
            world[i] = object.transform.position + rotateByQuaternion(object.transform.rotation, scaled);
        }

        gGL.diffuseColor4f(selected ? 0.95f : 0.18f,
                           selected ? 0.72f : 0.42f,
                           selected ? 0.12f : 0.62f, 1.0f);
        gGL.begin(LLRender::TRIANGLES);
        for (S32 i = 0; i < 36; ++i)
        {
            const HWVec3& v = world[triangles[i]];
            gGL.vertex3f(v.x, v.y, v.z);
        }
        gGL.end();

        if (selected)
        {
            gGL.diffuseColor4f(1.0f, 0.85f, 0.15f, 1.0f);
            gGL.begin(LLRender::LINES);
            for (S32 i = 0; i < 24; ++i)
            {
                const HWVec3& v = world[edges[i]];
                gGL.vertex3f(v.x, v.y, v.z);
            }
            gGL.end();
        }
    }

    gGL.popMatrix();
    gGL.syncMatrices();
}

} // namespace

void HybridWorldScene::renderOpaque(bool unlit)
{
    if (!mLoaded) return;
    mOpaqueUnlit = unlit;

    if (mAsset && !gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.empty())
    {
        renderAssetPrimitives(*mAsset, mConvertYUpToZUp, false, unlit);
    }

}

void HybridWorldScene::renderForwardOpaque()
{
    if (!mLoaded) return;

    // KHR_materials_unlit primitives use a single final-colour output, not the
    // deferred G-buffer layout, so render them alongside registered proxies.
    if (mAsset && !gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.empty())
    {
        renderAssetPrimitives(*mAsset, mConvertYUpToZUp, false, mOpaqueUnlit, true);
    }

    // Registered scene objects use gDebugProgram (single final-colour output).
    renderRegisteredObjects(mObjects, mSelectedObjectId);
}

void HybridWorldScene::renderAlpha(bool unlit)
{
    if (!mLoaded || !mAsset)
    {
        return;
    }
    if (gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.empty())
    {
        renderAssetPrimitives(*mAsset, mConvertYUpToZUp, false, unlit);
        return;
    }
    renderAssetPrimitives(*mAsset, mConvertYUpToZUp, true, unlit);
}
#endif

} // namespace hybridworld
