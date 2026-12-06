#pragma once

#include "hybridworld_interfaces.h"
#include "hybridworld_types.h"
#include <memory>
#include <string>

#ifndef HYBRIDWORLD_STANDALONE
namespace LL { namespace GLTF { class Asset; } }
#endif

namespace hybridworld
{

class HybridWorldScene : public IWorldSceneProvider
{
public:
    HybridWorldScene() = default;
    ~HybridWorldScene() override;

    bool loadScene(const std::string& file_path, bool convert_y_up_to_z_up, std::string& out_error) override;
    void unloadScene() override;

    bool isLoaded() const override { return mLoaded; }
    const std::string& getScenePath() const override { return mScenePath; }
    bool usesYUpToZUp() const { return mConvertYUpToZUp; }

#ifndef HYBRIDWORLD_STANDALONE
    void renderOpaque(bool unlit = false) override;
    void renderAlpha(bool unlit = false) override;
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
