#pragma once

#include <string>

namespace hybridworld
{

struct HybridWorldSettings
{
    std::string scene_path;

    // SL-connected InRealm presentation mode is independent of the walkable HybridWorld mode.
    // The panorama path is relative to the Viewer's local texture search directory for the first native-render milestone;
    // authenticated backend delivery will populate this field in a later phase.
    bool inrealm_presentation_enabled = false;
    std::string environment_panorama_path;
    float environment_panorama_rotation_degrees = 0.0f;

    // InRealm Control Plane configuration. World and scene IDs are selected
    // from the authenticated catalog; empty means not configured.
    std::string api_base_url;
    std::string device_client_id = "sl-hybrid-viewer";
    std::string world_id;
    std::string scene_package_id;
    std::string room_key = "main";

    // Explicitly test-only transport setting; never used for production runtime.
    std::string test_sync_ws_url;

    bool hide_sl_terrain = true;
    bool hide_sl_water = true;
    bool hide_sl_sky_geometry = true;
    bool hide_sl_world_objects = true;
    bool preserve_hud = true;
    bool preserve_name_tags = true;
    bool preserve_avatar_shadows = true;
    bool convert_gltf_y_up_to_z_up = true;
};

} // namespace hybridworld
