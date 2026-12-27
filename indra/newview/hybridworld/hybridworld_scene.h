/**
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2026, SL Hybrid Viewer contributors.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * $/LicenseInfo$
 */

#pragma once

#include "hybridworld_interfaces.h"
#include "hybridworld_object.h"
#include "hybridworld_scene_package.h"
#include "hybridworld_types.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

#ifndef HYBRIDWORLD_STANDALONE
class LLVertexBuffer;
namespace hybridworld { struct HybridWorldGpuMesh; }
#endif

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
    bool loadScenePackage(const std::string& manifest_path, std::string& out_error);
    const std::vector<AABBCollider>& getPackageColliders() const { return mPackageColliders; }
    bool hasPackageGroundZ() const { return mHasPackageGroundZ; }
    float getPackageGroundZ() const { return mPackageGroundZ; }
    const HWVec3& getPackageSpawn() const { return mPackageSpawn; }
    float getPackageSpawnYaw() const { return mPackageSpawnYaw; }
    bool hasPackageHeightField() const { return mHasPackageHeightField; }
    const HeightField& getPackageHeightField() const { return mPackageHeightField; }
    void unloadScene() override;

    bool isLoaded() const override { return mLoaded; }
    const std::string& getScenePath() const override { return mScenePath; }
    bool usesYUpToZUp() const { return mConvertYUpToZUp; }

    // Scene-owned object registry. IDs are InRealm-issued UUIDs, independent of SL objects.
    bool createPrimitive(const std::string& id, HybridWorldPrimitiveShape shape, const HybridWorldObjectTransform& transform, std::string& out_error);
    // Replace the persistent entity registry from a complete authoritative snapshot.
    // Validation is atomic: a malformed/duplicate entity leaves the current scene intact.
    bool replaceEntitySnapshot(const std::vector<HybridWorldObject>& entities);
    // Apply an authoritative InRealm event without generating a local edit.
    bool upsertEntity(const HybridWorldObject& object);
    bool applyEntityDeletion(const std::string& id, std::uint64_t revision);

    // Transient render-only proxies for InRealm sessions without an SL avatar.
    // They are deliberately excluded from getObjects(), picking and persistence.
    bool updateRemoteAvatarProxy(const std::string& session_id,
                                 const HybridTransform& pose,
                                 MotionState motion_state,
                                 bool grounded);
    bool removeRemoteAvatarProxy(const std::string& session_id);
    void clearRemoteAvatarProxies();
    std::size_t remoteAvatarProxyCount() const { return mRemoteAvatarProxies.size(); }
    bool createGltfInstance(const std::string& id, const std::string& asset_uri, const HybridWorldObjectTransform& transform, std::string& out_error);
    bool removeObject(const std::string& id);
    bool setObjectTransform(const std::string& id, const HybridWorldObjectTransform& transform);
    bool setObjectMaterial(const std::string& id, const HybridWorldMaterial& material);
    const HybridWorldObject* findObject(const std::string& id) const;
    const std::map<std::string, HybridWorldObject>& getObjects() const { return mObjects; }

    // Ray input, hit position, hit normal, and max_distance all use InRealm scene-local units.
    // Convert SL camera rays with HybridWorldSpaceTransform before calling this API.
    bool raycast(const HybridWorldRay& ray, HybridWorldRayHit& out_hit, float max_distance = 10000.0f) const;
    bool pickObject(const HybridWorldRay& ray, float max_distance = 10000.0f);

    bool selectObject(const std::string& id);
    void clearSelection();
    const std::string& getSelectedObjectId() const { return mSelectedObjectId; }
    int getSelectedGltfNodeIndex() const { return mSelectedGltfNodeIndex; }
    int getSelectedGltfPrimitiveIndex() const { return mSelectedGltfPrimitiveIndex; }
    const HybridWorldObject* getSelectedObject() const;

#ifndef HYBRIDWORLD_STANDALONE
    void renderOpaque(bool unlit = false) override;
    void renderAlpha(bool unlit = false) override;

    // Attach an already-resolved, prepared Viewer GLTF asset to one InRealm entity.
    // URI resolution/download is deliberately handled by the InRealm asset adapter,
    // never by passing inrealm:// or arbitrary HTTPS URLs to SL asset storage.
    bool attachResolvedGltfAsset(const std::string& entity_id,
                                 const std::shared_ptr<LL::GLTF::Asset>& asset);
#endif

private:
    bool mLoaded = false;
    bool mConvertYUpToZUp = true;
    std::string mScenePath;
    std::map<std::string, HybridWorldObject> mObjects;
    struct RemoteAvatarProxyIds
    {
        std::string body_id;
        std::string head_id;
    };
    std::map<std::string, RemoteAvatarProxyIds> mRemoteAvatarProxies;
    std::map<std::string, HybridWorldObject> mRemoteAvatarObjects;
#ifndef HYBRIDWORLD_STANDALONE
    std::map<std::string, std::shared_ptr<HybridWorldGpuMesh>> mGpuMeshes;
    std::map<std::string, std::shared_ptr<HybridWorldGpuMesh>> mRemoteAvatarGpuMeshes;
#endif
    std::string mSelectedObjectId;
    int mSelectedGltfNodeIndex = -1;
    int mSelectedGltfPrimitiveIndex = -1;
    std::vector<AABBCollider> mPackageColliders;
    bool mHasPackageGroundZ = false;
    float mPackageGroundZ = 0.0f;
    HWVec3 mPackageSpawn{0.0f, 0.0f, 0.0f};
    float mPackageSpawnYaw = 0.0f;
    bool mHasPackageHeightField = false;
    HeightField mPackageHeightField;

#ifndef HYBRIDWORLD_STANDALONE
    std::shared_ptr<LL::GLTF::Asset> mAsset;
    // Each Runtime GLTF entity owns an independent scene instance reference and transform.
    // Asset objects are shared only when an upstream resolver deliberately supplies the
    // same prepared asset; transforms remain per entity in mObjects.
    std::map<std::string, std::shared_ptr<LL::GLTF::Asset>> mEntityAssets;
#endif
};

} // namespace hybridworld
