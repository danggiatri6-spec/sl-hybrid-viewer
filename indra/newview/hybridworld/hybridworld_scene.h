#pragma once

#include "hybridworld_types.h"
#include <memory>
#include <string>

#ifndef HYBRIDWORLD_STANDALONE
namespace LL { namespace GLTF { class Asset; } }
#endif

namespace hybridworld
{

class HybridWorldScene
{
public:
    HybridWorldScene() = default;
    ~HybridWorldScene();

    bool loadScene(const std::string& file_path, bool convert_y_up_to_z_up, std::string& out_error);
    void unloadScene();

    bool isLoaded() const { return mLoaded; }
    const std::string& getScenePath() const { return mScenePath; }
    bool usesYUpToZUp() const { return mConvertYUpToZUp; }

#ifndef HYBRIDWORLD_STANDALONE
    void renderOpaque(bool unlit = false);
    void renderAlpha(bool unlit = false);
#endif

private:
    bool mLoaded = false;
    bool mConvertYUpToZUp = true;
    std::string mScenePath;

#ifndef HYBRIDWORLD_STANDALONE
    std::shared_ptr<LL::GLTF::Asset> mAsset;
#endif
};

} // namespace hybridworld
