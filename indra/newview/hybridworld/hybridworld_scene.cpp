#include "hybridworld_scene.h"
#include "hybridworld_object.h"

#include <cstdint>
#include <fstream>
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

bool HybridWorldScene::selectObject(const std::string& id)
{
    if (mObjects.find(id) == mObjects.end()) return false;
    mSelectedObjectId = id;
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
void renderAssetPrimitives(LL::GLTF::Asset& asset, bool convert_y_up_to_z_up, bool want_alpha, bool unlit)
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

    gGL.popMatrix();
    gGL.syncMatrices();
}
} // namespace

void HybridWorldScene::renderOpaque(bool unlit)
{
    if (!mLoaded || !mAsset)
    {
        return;
    }
    if (gGLTFPBRMetallicRoughnessProgram.mGLTFVariants.empty())
    {
        // Deferred G-buffer requires PBR shaders; forward fallback runs in renderAlpha()
        return;
    }
    renderAssetPrimitives(*mAsset, mConvertYUpToZUp, false, unlit);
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
