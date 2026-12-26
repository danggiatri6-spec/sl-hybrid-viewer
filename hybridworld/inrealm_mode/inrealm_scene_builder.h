/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace hybridworld::inrealm {

// Must be called while the viewer's OpenGL context is current, before GL teardown.
void releaseInRealmSceneBuilderGpuResources();

struct SceneBuilderItem {
    std::string id;
    std::string name;
    std::string kind;          // "glb", "tree", "pier", "boat", "rock"
    std::string local_glb_path;
    std::string cloud_asset_path;
    std::array<float, 3> position{0.0f, 0.0f, 0.0f};     // Relative to scene anchor
    std::array<float, 3> rotation_deg{0.0f, 0.0f, 0.0f}; // Euler XYZ degrees
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    std::string model_key;     // Key into GPU model cache
    std::string cloud_instance_id;
    std::string owned_item_id;
    bool allow_copy{true};
};

class InRealmSceneBuilder {
public:
    InRealmSceneBuilder() = default;
    ~InRealmSceneBuilder();

    void setAnchorPosition(const std::array<float, 3>& anchor);
    std::array<float, 3> anchorPosition() const;

    // Load from cloud-downloaded GLB bytes (used for formatVersion 1 scenes like Tropical island #1)
    bool loadCloudModel(
        const std::string& id,
        const std::string& name,
        const std::string& cloud_asset_path,
        const std::vector<uint8_t>& glb_bytes,
        const std::array<float, 3>& pos,
        const std::array<float, 4>& quat_xyzw,
        const std::array<float, 3>& scl,
        std::string& out_error
    );

    void clearCloudModels();

    // Builder actions
    int addLocalGlb(const std::string& file_path, const std::array<float, 3>& world_pos, std::string& out_error);
    int addPlaceholder(const std::string& kind, const std::array<float, 3>& world_pos);
    bool attachGlbToSelected(const std::string& file_path, std::string& out_error);
    bool removeSelected();
    int duplicateSelected(float offset_x = 0.5f, float offset_y = 0.0f, float offset_z = 0.0f, std::string* out_error = nullptr);
    std::vector<int> siblingIndicesForSelected() const;
    bool isSelectedCopyable() const;
    bool setCloudInstanceId(const std::string& local_item_id, const std::string& cloud_instance_id);
    bool setCloudItemMetadata(const std::string& local_item_id, const std::string& owned_item_id, bool allow_copy);
    bool updateItemTransformById(const std::string& local_item_id, const std::array<float, 3>& position, const std::array<float, 3>& rotation_deg, const std::array<float, 3>& scale);
    bool removeItemById(const std::string& local_item_id);
    void selectIndex(int idx);
    int selectedIndex() const;

    void moveSelected(float dx, float dy, float dz);
    void rotateSelectedYaw(float delta_deg);
    void scaleSelected(float delta);
    void moveSelectedToWorld(const std::array<float, 3>& world_pos);

    std::vector<SceneBuilderItem> itemsSnapshot() const;

    // World-space AABB of every scene item (anchor + item transform, yaw + scale
    // only, matching buildTransformMatrix). Uses GPU model bounds when uploaded,
    // otherwise computes bounds from the pending CPU model; placeholders use
    // their marker box. Returns false when the scene has no items.
    bool computeWorldBounds(std::array<float, 3>& out_min, std::array<float, 3>& out_max) const;

    // Render all GLB models + placeholders + selected bounding box
    void renderAll(const std::array<float, 3>& camera_pos);

    // Build inrealm-scene-pack v1 manifest JSON
    std::string buildManifestJson(const std::string& scene_id, const std::string& title) const;

    // Export layout JSON locally
    bool exportLayoutJson(const std::string& title, const std::string& out_path, std::string& out_error) const;

    // Export the current builder content as a local ".inrealm" scene pack
    // (Creator local save; purely local, no cloud API, owner key or network).
    // The scene id is derived deterministically from the title so re-exporting
    // and importing replaces the same local scene in the library.
    bool exportLocalPack(const std::string& title, const std::string& out_path, std::string& out_error) const;
    static std::string localPackSceneIdForTitle(const std::string& title);

    // Upload local GLBs + manifest & publish to InRealm2 backend
    void saveAndSubmitForReviewAsync(
        const std::string& cloud_api_base,
        const std::string& api_key,
        const std::string& title,
        std::function<void(bool, const std::string&)> callback
    );

private:
    mutable std::mutex mtx_;
    std::array<float, 3> anchor_pos_{128.0f, 128.0f, 20.0f};
    std::vector<SceneBuilderItem> items_;
    int selected_index_{-1};
    uint32_t next_id_{1};
};

} // namespace hybridworld::inrealm
