#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace hybridworld::inrealm {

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
    bool allow_copy{true};     // Copyable 0-LI InRealm decor item (e.g. grass tuft x100)
    std::string owned_item_id; // Imago / InRealm inventory owned-item ID for sibling grouping
    std::string instance_id;   // Backend imago_inrealm_parcel_instances.id when synced
    int64_t revision{0};       // Optimistic concurrency revision from Imago backend
};

class InRealmSceneBuilder {
public:
    InRealmSceneBuilder() = default;
    ~InRealmSceneBuilder();

    void setAnchorPosition(const std::array<float, 3>& anchor);
    std::array<float, 3> anchorPosition() const;
    void setWorldYawRad(float yaw_rad);
    float worldYawRad() const;
    void moveSceneAnchor(float dx, float dy, float dz);
    void setRootPointXY(float world_x, float world_y);
    void setRootPointXYZ(float world_x, float world_y, float world_z);
    void setRootMarkerVisible(bool visible);
    void rotateSceneYaw(float delta_deg);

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
    void setCurrentCloudScene(const std::string& scene_id, const std::string& water_asset_path);
    std::string currentCloudSceneId() const;

    // Builder actions
    int addLocalGlb(const std::string& file_path, const std::array<float, 3>& world_pos, std::string& out_error);
    int addPlaceholder(const std::string& kind, const std::array<float, 3>& world_pos);
    bool attachGlbToSelected(const std::string& file_path, std::string& out_error);
    bool removeSelected();
    int duplicateSelected(float offset_x = 0.5f, float offset_y = 0.0f, float offset_z = 0.0f, std::string* out_error = nullptr);
    std::vector<int> siblingIndicesForSelected() const;
    bool isSelectedCopyable() const;
    void selectIndex(int idx);
    int selectedIndex() const;
    std::vector<std::string> selectedMaterialNames() const;
    bool replaceSelectedMaterialTexture(int material_index, const std::string& image_path, std::string& out_error);
    bool resetSelectedMaterialTexture(int material_index);

    // SL-style direct 3D picking & translation gizmo
    int pickItemByRay(const std::array<float, 3>& ray_origin, const std::array<float, 3>& ray_dir) const;
    int pickGizmoAxis(
        const std::array<float, 3>& ray_origin,
        const std::array<float, 3>& ray_dir,
        const std::array<float, 3>& camera_pos) const;
    void dragGizmoAxis(
        int axis,
        const std::array<float, 3>& prev_origin,
        const std::array<float, 3>& prev_dir,
        const std::array<float, 3>& cur_origin,
        const std::array<float, 3>& cur_dir);
    enum class GizmoMode { Move = 0, Rotate = 1, Scale = 2 };

    void setGizmoVisible(bool visible);
    bool isGizmoVisible() const;
    void setGizmoMode(GizmoMode mode);
    GizmoMode gizmoMode() const;
    void setActiveGizmoAxis(int axis);
    int activeGizmoAxis() const;
    std::array<float, 3> selectedWorldCenter() const;

    void moveSelected(float dx, float dy, float dz);
    void rotateSelectedYaw(float delta_deg);
    void scaleSelected(float delta);
    void moveSelectedToWorld(const std::array<float, 3>& world_pos);

    std::vector<SceneBuilderItem> itemsSnapshot() const;

    // True while background-parsed cloud GLB models are still queued for GPU upload.
    bool hasPendingCloudModels() const;

    // Render all GLB models + placeholders + selected bounding box
    void renderAll(const std::array<float, 3>& camera_pos);

    // Render an offscreen half-res planar mirror reflection of all GLB mountains & trees above water_z
    unsigned int renderPlanarReflection(
        const std::array<float, 3>& camera_pos,
        float water_z,
        int& out_vp_w,
        int& out_vp_h
    );

    // Sample top-down baked GLB surface height (world/agent Z) at (world_x, world_y).
    // Returns true if a GLB surface exists underneath (world_x, world_y).
    bool sampleGlbSurfaceHeight(float world_x, float world_y, float& out_surface_z) const;

    // Auto-detect the largest flat, dry open clearing above min_water_z using the baked GLB heightmap.
    // Returns true and outputs world-space (x, y, z) center if a suitable build pad is found.
    bool findLargestFlatClearing(
        float& out_world_x,
        float& out_world_y,
        float& out_world_z,
        float min_water_z
    ) const;

    // Build inrealm-scene-pack v1 manifest JSON
    std::string buildManifestJson(const std::string& scene_id, const std::string& title) const;

    // Export layout JSON locally
    bool exportLayoutJson(const std::string& title, const std::string& out_path, std::string& out_error) const;

    // Upload local GLBs + manifest, publish & bind to region in InRealm2 backend
    void saveAndPublishSceneAsync(
        const std::string& cloud_api_base,
        const std::string& api_key,
        const std::string& gateway_token,
        const std::string& region_name,
        const std::string& title,
        std::function<void(bool, const std::string&)> callback
    );

private:
    mutable std::mutex mtx_;
    std::array<float, 3> anchor_pos_{128.0f, 128.0f, 20.0f};
    float world_yaw_rad_{0.0f};
    std::vector<SceneBuilderItem> items_;
    std::string current_scene_id_;
    std::string current_water_path_;
    int selected_index_{-1};
    bool gizmo_visible_{false};
    bool root_marker_visible_{false};
    GizmoMode gizmo_mode_{GizmoMode::Move};
    int active_gizmo_axis_{-1};
    uint32_t next_id_{1};
};

void setInRealmGlbSeason(int season_mode);
void setInRealmGlbSeasonStrength(float strength);
float getInRealmGlbSeasonStrength();
void randomizeInRealmGlbSeasonColors();
void setInRealmGlbSeasonColorSeed(int seed);
int getInRealmGlbSeasonColorSeed();
void setInRealmGlbSunDir(const float dir[3]);
void setInRealmGlbWindStrength(float strength);
float getInRealmGlbWindStrength();
void setInRealmGlbFoliageScale(float scale);
float getInRealmGlbFoliageScale();

// Automatic SL house / building OBB cutout for GPU instanced 3D meadow grass
struct GrassCutoutObb {
    float cx{0.0f};
    float cy{0.0f};
    float half_x{1.0f};
    float half_y{1.0f};
    float yaw_rad{0.0f};
};
void setInRealmGrassCutouts(const std::vector<GrassCutoutObb>& cutouts);
void setInRealmGrassDensity(float density);
float getInRealmGrassDensity();
void setInRealmGrassHeight(float height_m);
float getInRealmGrassHeight();
void setInRealmGrassSway(float sway);
float getInRealmGrassSway();
void setInRealmGrassMaxElev(float max_elev_m);
float getInRealmGrassMaxElev();
void setInRealmGrassFlowerRatio(float ratio);
float getInRealmGrassFlowerRatio();
void randomizeInRealmGrassSeed();
void setInRealmGrassSeed(int seed);
int getInRealmGrassSeed();

// Rain wetness (0..1) + weather snow cover (0..1, ONLY when weather is Snow!) + planar reflection texture
void setInRealmRainWetness(float wetness);
float getInRealmRainWetness();
void setInRealmWeatherSnow(float snow);
float getInRealmWeatherSnow();
void setInRealmPlanarReflectionTex(unsigned int tex_id, int vp_w, int vp_h);

// Snow footprints (fade out & expire after 600 seconds / 10 minutes)
void addInRealmSnowFootprint(float x, float y, float z, float yaw_rad, double now_sec, bool is_right);
void clearInRealmSnowFootprints();

} // namespace hybridworld::inrealm
