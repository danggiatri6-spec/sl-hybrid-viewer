#pragma once

#include "hybridworld_interfaces.h"
#include "hybridworld_object.h"
#include "hybridworld_types.h"
#include <map>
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

    // Scene-owned object registry. IDs are Otherlife UUIDs, independent of SL objects.
    bool createPrimitive(const std::string& id, HybridWorldPrimitiveShape shape, const HybridWorldObjectTransform& transform, std::string& out_error);
    bool createGltfInstance(const std::string& id, const std::string& asset_uri, const HybridWorldObjectTransform& transform, std::string& out_error);
    bool removeObject(const std::string& id);
    bool setObjectTransform(const std::string& id, const HybridWorldObjectTransform& transform);
    const HybridWorldObject* findObject(const std::string& id) const;
    const std::map<std::string, HybridWorldObject>& getObjects() const { return mObjects; }

    // Raycast against conservative unit local bounds transformed by each object.
    bool raycast(const HybridWorldRay& ray, HybridWorldRayHit& out_hit, float max_distance = 10000.0f) const;
    bool pickObject(const HybridWorldRay& ray, float max_distance = 10000.0f);

    bool selectObject(const std::string& id);
    // Preserve the typed target identity for action dispatch. Scene-asset node and
    // primitive indices are valid only for the currently loaded asset revision.
    bool selectHit(const HybridWorldRayHit& hit);
    void clearSelection()
    {
        mSelectedObjectId.clear();
        mSelectedHit = HybridWorldRayHit{};
        mHasSelectedHit = false;
    }
    const std::string& getSelectedObjectId() const { return mSelectedObjectId; }
    const HybridWorldObject* getSelectedObject() const;
    const HybridWorldRayHit* getSelectedHit() const { return mHasSelectedHit ? &mSelectedHit : nullptr; }

#ifndef HYBRIDWORLD_STANDALONE
    void renderOpaque(bool unlit = false) override;
    void renderForwardOpaque();
    void renderAlpha(bool unlit = false) override;
#endif

private:
    bool mLoaded = false;
    bool mConvertYUpToZUp = true;
    std::string mScenePath;
    std::map<std::string, HybridWorldObject> mObjects;
    std::string mSelectedObjectId;
    HybridWorldRayHit mSelectedHit;
    bool mHasSelectedHit = false;
#ifndef HYBRIDWORLD_STANDALONE
    bool mOpaqueUnlit = false;
#endif

#ifndef HYBRIDWORLD_STANDALONE
    std::shared_ptr<LL::GLTF::Asset> mAsset;
#endif
};

} // namespace hybridworld
