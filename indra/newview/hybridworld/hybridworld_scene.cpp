#include "hybridworld_scene.h"

#include <cstdint>
#include <fstream>
#include <vector>

#ifndef HYBRIDWORLD_STANDALONE
#include "../llviewerprecompiledheaders.h"
#include "../gltfscenemanager.h"
#include "../gltf/asset.h"
#include "llglslshader.h"
#include "../llviewershadermgr.h"
#include "llrender.h"
#endif

namespace hybridworld
{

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
    mAsset = std::move(asset);
#endif

    mScenePath = file_path;
    mConvertYUpToZUp = convert_y_up_to_z_up;
    mLoaded = true;
    return true;
}

void HybridWorldScene::unloadScene()
{
#ifndef HYBRIDWORLD_STANDALONE
    mAsset.reset();
#endif
    mScenePath.clear();
    mLoaded = false;
}

#ifndef HYBRIDWORLD_STANDALONE
void HybridWorldScene::renderOpaque(bool unlit)
{
    if (!mLoaded || !mAsset)
    {
        return;
    }

    U8 variant = 0;
    if (unlit)
    {
        variant |= LLGLSLShader::GLTFVariant::UNLIT;
    }

    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);
    if (mConvertYUpToZUp)
    {
        // +90 deg around X converts glTF Y-up to SL Z-up
        gGL.rotatef(90.f, 1.f, 0.f, 0.f);
    }
    LL::GLTFSceneManager::instance().render(*mAsset, variant);
    LL::GLTFSceneManager::instance().render(*mAsset, static_cast<U8>(variant | LLGLSLShader::GLTFVariant::MULTI_UV));
    gGL.popMatrix();
}

void HybridWorldScene::renderAlpha(bool unlit)
{
    if (!mLoaded || !mAsset)
    {
        return;
    }

    U8 variant = LLGLSLShader::GLTFVariant::ALPHA_BLEND;
    if (unlit)
    {
        variant |= LLGLSLShader::GLTFVariant::UNLIT;
    }

    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);
    if (mConvertYUpToZUp)
    {
        gGL.rotatef(90.f, 1.f, 0.f, 0.f);
    }
    LL::GLTFSceneManager::instance().render(*mAsset, variant);
    LL::GLTFSceneManager::instance().render(*mAsset, static_cast<U8>(variant | LLGLSLShader::GLTFVariant::MULTI_UV));
    gGL.popMatrix();
}
#endif

} // namespace hybridworld
