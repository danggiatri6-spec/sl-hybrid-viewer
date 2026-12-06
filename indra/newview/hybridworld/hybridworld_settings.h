#pragma once

#include <string>

namespace hybridworld
{

struct HybridWorldSettings
{
    std::string scene_path;
    std::string world_id = "otherlife_hub_001";
    std::string sync_ws_url = "ws://127.0.0.1:8765";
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
