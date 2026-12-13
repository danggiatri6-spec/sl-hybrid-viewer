#include "inrealm_glb_scene_planner.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

// In SL Viewer build, OpenSSL EVP_Digest is available via llcommon;
// standalone builds can link OpenSSL::Crypto.
#include <openssl/evp.h>

#include <boost/json.hpp>

namespace hybridworld::scene_deployment {

namespace {

std::string jsonGetString(const boost::json::object& obj, boost::json::string_view key, const std::string& fallback = "") {
    if (const auto* v = obj.if_contains(key); v && v->is_string()) {
        return std::string(v->as_string().c_str(), v->as_string().size());
    }
    return fallback;
}

bool jsonGetBool(const boost::json::object& obj, boost::json::string_view key, bool fallback = false) {
    if (const auto* v = obj.if_contains(key); v && v->is_bool()) {
        return v->as_bool();
    }
    return fallback;
}

float jsonToFloat(const boost::json::value& v, float fallback = 0.0f) {
    if (v.is_double()) return static_cast<float>(v.as_double());
    if (v.is_int64()) return static_cast<float>(v.as_int64());
    if (v.is_uint64()) return static_cast<float>(v.as_uint64());
    return fallback;
}

float jsonGetFloat(const boost::json::object& obj, boost::json::string_view key, float fallback = 0.0f) {
    if (const auto* v = obj.if_contains(key)) {
        return jsonToFloat(*v, fallback);
    }
    return fallback;
}

int jsonToInt(const boost::json::value& v, int fallback = 0) {
    if (v.is_int64()) return static_cast<int>(v.as_int64());
    if (v.is_uint64()) return static_cast<int>(v.as_uint64());
    if (v.is_double()) return static_cast<int>(v.as_double());
    return fallback;
}

int jsonGetInt(const boost::json::object& obj, boost::json::string_view key, int fallback = 0) {
    if (const auto* v = obj.if_contains(key)) {
        return jsonToInt(*v, fallback);
    }
    return fallback;
}

uint32_t jsonGetUint(const boost::json::object& obj, boost::json::string_view key, uint32_t fallback = 0u) {
    if (const auto* v = obj.if_contains(key)) {
        if (v->is_uint64()) return static_cast<uint32_t>(v->as_uint64());
        if (v->is_int64() && v->as_int64() >= 0) return static_cast<uint32_t>(v->as_int64());
        if (v->is_double() && v->as_double() >= 0.0) return static_cast<uint32_t>(v->as_double());
    }
    return fallback;
}

constexpr uint32_t kGlbMagic = 0x46546C67;      // "glTF"
constexpr uint32_t kGlbVersion2 = 2;
constexpr uint32_t kChunkTypeJson = 0x4E4F534A; // "JSON"
constexpr uint32_t kChunkTypeBin = 0x004E4942;  // "BIN"

uint32_t readU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::array<float, 4> quatMultiply(const std::array<float, 4>& a, const std::array<float, 4>& b) {
    return {
        a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
        a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
        a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]
    };
}

std::array<float, 3> quatRotateVec(const std::array<float, 4>& q, const std::array<float, 3>& v) {
    std::array<float, 3> u{q[0], q[1], q[2]};
    float s = q[3];
    float dot_uv = u[0] * v[0] + u[1] * v[1] + u[2] * v[2];
    float dot_uu = u[0] * u[0] + u[1] * u[1] + u[2] * u[2];
    std::array<float, 3> cross_uv{
        u[1] * v[2] - u[2] * v[1],
        u[2] * v[0] - u[0] * v[2],
        u[0] * v[1] - u[1] * v[0]
    };
    return {
        2.0f * dot_uv * u[0] + (s * s - dot_uu) * v[0] + 2.0f * s * cross_uv[0],
        2.0f * dot_uv * u[1] + (s * s - dot_uu) * v[1] + 2.0f * s * cross_uv[1],
        2.0f * dot_uv * u[2] + (s * s - dot_uu) * v[2] + 2.0f * s * cross_uv[2]
    };
}

NodeTransform combineTransform(const NodeTransform& parent, const NodeTransform& local) {
    NodeTransform out;
    std::array<float, 3> scaled{
        local.position[0] * parent.scale[0],
        local.position[1] * parent.scale[1],
        local.position[2] * parent.scale[2]
    };
    std::array<float, 3> rotated = quatRotateVec(parent.rotation, scaled);
    out.position = {
        parent.position[0] + rotated[0],
        parent.position[1] + rotated[1],
        parent.position[2] + rotated[2]
    };
    out.rotation = quatMultiply(parent.rotation, local.rotation);
    out.scale = {
        parent.scale[0] * local.scale[0],
        parent.scale[1] * local.scale[1],
        parent.scale[2] * local.scale[2]
    };
    return out;
}

} // namespace

std::string GlbScenePlanner::computeSha256Hex(const std::vector<uint8_t>& bytes) {
    unsigned char hash[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    if (!bytes.empty()) {
        EVP_DigestUpdate(ctx, bytes.data(), bytes.size());
    }
    EVP_DigestFinal_ex(ctx, hash, &len);
    EVP_MD_CTX_free(ctx);

    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < len; ++i) {
        oss << std::setw(2) << static_cast<int>(hash[i]);
    }
    return oss.str();
}

bool GlbScenePlanner::parseGlb2(
    const std::vector<uint8_t>& glb_bytes,
    const std::string& expected_sha256,
    ParsedGlbScene& out_scene,
    std::string& out_error
) {
    if (glb_bytes.size() < 20) {
        out_error = "GLB file is smaller than 20-byte header";
        return false;
    }

    const std::string actual_sha256 = computeSha256Hex(glb_bytes);
    if (!expected_sha256.empty() && actual_sha256 != expected_sha256) {
        out_error = "GLB SHA-256 mismatch: expected " + expected_sha256 + " got " + actual_sha256;
        return false;
    }
    out_scene.sha256_hex = actual_sha256;

    const uint32_t magic = readU32LE(glb_bytes.data());
    const uint32_t version = readU32LE(glb_bytes.data() + 4);
    const uint32_t declared_len = readU32LE(glb_bytes.data() + 8);
    if (magic != kGlbMagic || version != kGlbVersion2 || declared_len != glb_bytes.size()) {
        out_error = "Invalid GLB 2.0 header or declared length mismatch";
        return false;
    }

    size_t offset = 12;
    std::string json_text;
    bool found_json = false;
    size_t bin_offset = 0;
    size_t bin_length = 0;

    while (offset < glb_bytes.size()) {
        if (offset + 8 > glb_bytes.size()) {
            out_error = "Truncated GLB chunk header";
            return false;
        }
        const uint32_t chunk_len = readU32LE(glb_bytes.data() + offset);
        const uint32_t chunk_type = readU32LE(glb_bytes.data() + offset + 4);
        offset += 8;
        if (chunk_len % 4 != 0 || offset + chunk_len > glb_bytes.size()) {
            out_error = "Unaligned or truncated GLB chunk";
            return false;
        }
        if (chunk_type == kChunkTypeJson) {
            if (found_json) {
                out_error = "Duplicate JSON chunks in GLB";
                return false;
            }
            json_text.assign(reinterpret_cast<const char*>(glb_bytes.data() + offset), chunk_len);
            found_json = true;
        } else if (chunk_type == kChunkTypeBin) {
            bin_offset = offset;
            bin_length = chunk_len;
        }
        offset += chunk_len;
    }

    if (!found_json) {
        out_error = "GLB missing JSON chunk";
        return false;
    }

    boost::json::value doc_val;
    try {
        doc_val = boost::json::parse(json_text);
    } catch (const std::exception& ex) {
        out_error = std::string("GLB JSON parse error: ") + ex.what();
        return false;
    }

    if (!doc_val.is_object()) {
        out_error = "GLB JSON root must be an object";
        return false;
    }
    const auto& doc = doc_val.as_object();

    const auto* asset_val = doc.if_contains("asset");
    if (!asset_val || !asset_val->is_object() ||
        jsonGetString(asset_val->as_object(), "version") != "2.0") {
        out_error = "glTF asset.version must be 2.0";
        return false;
    }

    // Verify self-contained buffers & images
    if (const auto* buffers_val = doc.if_contains("buffers"); buffers_val && buffers_val->is_array()) {
        for (const auto& buf_val : buffers_val->as_array()) {
            if (!buf_val.is_object()) continue;
            const std::string uri = jsonGetString(buf_val.as_object(), "uri");
            if (!uri.empty() && uri.rfind("data:", 0) != 0) {
                out_error = "External buffer URI disallowed in self-contained GLB: " + uri;
                return false;
            }
        }
    }

    // Report unsupported extensions explicitly
    if (const auto* exts_val = doc.if_contains("extensionsRequired"); exts_val && exts_val->is_array()) {
        for (const auto& ext : exts_val->as_array()) {
            if (!ext.is_string()) continue;
            const std::string ext_name(ext.as_string().c_str(), ext.as_string().size());
            if (ext_name != "KHR_materials_pbrSpecularGlossiness" &&
                ext_name != "KHR_texture_transform" &&
                ext_name != "KHR_materials_emissive_strength") {
                out_scene.warnings.push_back("Unsupported required extension: " + ext_name);
            }
        }
    }

    // Extract PBR Materials (Metallic-Roughness workflow -> SL PBR Material)
    if (const auto* mats_val = doc.if_contains("materials"); mats_val && mats_val->is_array()) {
        const auto& mats = mats_val->as_array();
        for (size_t i = 0; i < mats.size(); ++i) {
            if (!mats[i].is_object()) continue;
            const auto& m = mats[i].as_object();
            PbrMaterialSpec spec;
            spec.material_id = "mat_" + std::to_string(i);
            spec.name = jsonGetString(m, "name", spec.material_id);
            spec.alpha_mode = jsonGetString(m, "alphaMode", "OPAQUE");
            spec.alpha_cutoff = jsonGetFloat(m, "alphaCutoff", 0.5f);
            spec.double_sided = jsonGetBool(m, "doubleSided", false);

            if (const auto* pbr_val = m.if_contains("pbrMetallicRoughness"); pbr_val && pbr_val->is_object()) {
                const auto& pbr = pbr_val->as_object();
                if (const auto* bcf = pbr.if_contains("baseColorFactor"); bcf && bcf->is_array() && bcf->as_array().size() == 4) {
                    const auto& arr = bcf->as_array();
                    for (int c = 0; c < 4; ++c) spec.base_color_factor[c] = jsonToFloat(arr[c]);
                }
                spec.metallic_factor = jsonGetFloat(pbr, "metallicFactor", 1.0f);
                spec.roughness_factor = jsonGetFloat(pbr, "roughnessFactor", 1.0f);
                if (const auto* bct = pbr.if_contains("baseColorTexture"); bct && bct->is_object()) {
                    spec.base_color_texture_index = jsonGetInt(bct->as_object(), "index", -1);
                }
                if (const auto* mrt = pbr.if_contains("metallicRoughnessTexture"); mrt && mrt->is_object()) {
                    spec.metallic_roughness_texture_index = jsonGetInt(mrt->as_object(), "index", -1);
                }
            }
            if (const auto* nt = m.if_contains("normalTexture"); nt && nt->is_object()) {
                spec.normal_texture_index = jsonGetInt(nt->as_object(), "index", -1);
            }
            if (const auto* et = m.if_contains("emissiveTexture"); et && et->is_object()) {
                spec.emissive_texture_index = jsonGetInt(et->as_object(), "index", -1);
            }
            if (const auto* ef = m.if_contains("emissiveFactor"); ef && ef->is_array() && ef->as_array().size() == 3) {
                const auto& arr = ef->as_array();
                for (int c = 0; c < 3; ++c) spec.emissive_factor[c] = jsonToFloat(arr[c]);
            }
            out_scene.materials.push_back(std::move(spec));
        }
    }

    // Track animated target nodes
    std::unordered_set<int> animated_nodes;
    if (const auto* anims_val = doc.if_contains("animations"); anims_val && anims_val->is_array()) {
        for (const auto& anim_val : anims_val->as_array()) {
            if (!anim_val.is_object()) continue;
            const auto* chans = anim_val.as_object().if_contains("channels");
            if (!chans || !chans->is_array()) continue;
            for (const auto& ch_val : chans->as_array()) {
                if (!ch_val.is_object()) continue;
                const auto* target = ch_val.as_object().if_contains("target");
                if (target && target->is_object()) {
                    if (const auto* node_v = target->as_object().if_contains("node")) {
                        animated_nodes.insert(jsonToInt(*node_v));
                    }
                }
            }
        }
    }

    // Traverse Node Hierarchy from default scene roots
    const auto* nodes_val = doc.if_contains("nodes");
    if (!nodes_val || !nodes_val->is_array()) {
        return true;
    }

    const auto& nodes = nodes_val->as_array();
    const boost::json::array empty_arr;
    const auto* meshes_val = doc.if_contains("meshes");
    const auto& meshes = (meshes_val && meshes_val->is_array()) ? meshes_val->as_array() : empty_arr;
    const auto* accessors_val = doc.if_contains("accessors");
    const auto& accessors = (accessors_val && accessors_val->is_array()) ? accessors_val->as_array() : empty_arr;

    std::vector<int> root_indices;
    if (const auto* scenes_val = doc.if_contains("scenes"); scenes_val && scenes_val->is_array() && !scenes_val->as_array().empty()) {
        const auto& scenes = scenes_val->as_array();
        int scene_idx = jsonGetInt(doc, "scene", 0);
        if (scene_idx >= 0 && static_cast<size_t>(scene_idx) < scenes.size() && scenes[scene_idx].is_object()) {
            if (const auto* sc_nodes = scenes[scene_idx].as_object().if_contains("nodes"); sc_nodes && sc_nodes->is_array()) {
                for (const auto& rn : sc_nodes->as_array()) {
                    root_indices.push_back(jsonToInt(rn));
                }
            }
        }
    }
    if (root_indices.empty()) {
        for (size_t i = 0; i < nodes.size(); ++i) root_indices.push_back(static_cast<int>(i));
    }

    auto traverse = [&](auto& self, int node_idx, const NodeTransform& parent_tf) -> void {
        if (node_idx < 0 || static_cast<size_t>(node_idx) >= nodes.size()) return;
        if (!nodes[node_idx].is_object()) return;
        const auto& n = nodes[node_idx].as_object();

        NodeTransform local_tf;
        if (const auto* t = n.if_contains("translation"); t && t->is_array() && t->as_array().size() == 3) {
            const auto& arr = t->as_array();
            for (int i = 0; i < 3; ++i) local_tf.position[i] = jsonToFloat(arr[i]);
        }
        if (const auto* r = n.if_contains("rotation"); r && r->is_array() && r->as_array().size() == 4) {
            const auto& arr = r->as_array();
            for (int i = 0; i < 4; ++i) local_tf.rotation[i] = jsonToFloat(arr[i]);
        }
        if (const auto* s = n.if_contains("scale"); s && s->is_array() && s->as_array().size() == 3) {
            const auto& arr = s->as_array();
            for (int i = 0; i < 3; ++i) local_tf.scale[i] = jsonToFloat(arr[i]);
        }

        NodeTransform world_tf = combineTransform(parent_tf, local_tf);

        if (const auto* mesh_v = n.if_contains("mesh"); mesh_v && (mesh_v->is_int64() || mesh_v->is_uint64())) {
            int mesh_idx = jsonToInt(*mesh_v);
            GlbSceneNodeSpec spec;
            spec.source_node_id = "node_" + std::to_string(node_idx);
            spec.name = jsonGetString(n, "name", spec.source_node_id);
            spec.mesh_index = mesh_idx;
            spec.world_transform = world_tf;
            spec.has_animation = animated_nodes.count(node_idx) > 0;

            if (mesh_idx >= 0 && static_cast<size_t>(mesh_idx) < meshes.size() && meshes[mesh_idx].is_object()) {
                const auto& mesh_obj = meshes[mesh_idx].as_object();
                const auto* prims_val = mesh_obj.if_contains("primitives");
                const auto& prims = (prims_val && prims_val->is_array()) ? prims_val->as_array() : empty_arr;
                spec.primitive_count = static_cast<uint32_t>(prims.size());
                std::string sig_acc = "mesh:" + std::to_string(mesh_idx);
                for (const auto& prim_val : prims) {
                    if (!prim_val.is_object()) continue;
                    const auto& prim = prim_val.as_object();
                    if (spec.material_index < 0) {
                        if (const auto* mat_v = prim.if_contains("material")) {
                            spec.material_index = jsonToInt(*mat_v, -1);
                        }
                    }
                    if (const auto* attrs = prim.if_contains("attributes"); attrs && attrs->is_object()) {
                        if (const auto* pos_v = attrs->as_object().if_contains("POSITION")) {
                            int pos_acc = jsonToInt(*pos_v, -1);
                            if (pos_acc >= 0 && static_cast<size_t>(pos_acc) < accessors.size() && accessors[pos_acc].is_object()) {
                                spec.vertex_count += jsonGetUint(accessors[pos_acc].as_object(), "count", 0u);
                            }
                            sig_acc += ":pos" + std::to_string(pos_acc);
                        }
                    }
                    if (const auto* idx_v = prim.if_contains("indices")) {
                        int idx_acc = jsonToInt(*idx_v, -1);
                        if (idx_acc >= 0 && static_cast<size_t>(idx_acc) < accessors.size() && accessors[idx_acc].is_object()) {
                            spec.triangle_count += jsonGetUint(accessors[idx_acc].as_object(), "count", 0u) / 3u;
                        }
                        sig_acc += ":idx" + std::to_string(idx_acc);
                    }
                }
                std::vector<uint8_t> sig_bytes(sig_acc.begin(), sig_acc.end());
                spec.geometry_hash = computeSha256Hex(sig_bytes);
            }
            out_scene.nodes.push_back(std::move(spec));
        }

        if (const auto* children = n.if_contains("children"); children && children->is_array()) {
            for (const auto& ch : children->as_array()) {
                self(self, jsonToInt(ch), world_tf);
            }
        }
    };

    NodeTransform identity;
    for (int r : root_indices) {
        traverse(traverse, r, identity);
    }

    return true;
}

std::vector<PlannedSlObject> GlbScenePlanner::buildDeploymentPlan(
    const ParsedGlbScene& scene,
    const std::array<float, 3>& region_anchor_pos
) {
    std::vector<PlannedSlObject> plan;
    std::unordered_set<std::string> seen_geometry_hashes;

    for (const auto& node : scene.nodes) {
        PlannedSlObject item;
        item.source_node_id = node.source_node_id;
        item.object_name = node.name;
        item.mesh_index = node.mesh_index;
        item.material_index = node.material_index;
        item.geometry_hash = node.geometry_hash;

        // Convert glTF Y-up coordinates into Second Life Z-up region coordinates:
        // SL X = anchor.x + gltf.x
        // SL Y = anchor.y - gltf.z
        // SL Z = anchor.z + gltf.y
        item.target_sl_transform.position = {
            region_anchor_pos[0] + node.world_transform.position[0],
            region_anchor_pos[1] - node.world_transform.position[2],
            region_anchor_pos[2] + node.world_transform.position[1]
        };
        item.target_sl_transform.rotation = {
            node.world_transform.rotation[0],
            -node.world_transform.rotation[2],
            node.world_transform.rotation[1],
            node.world_transform.rotation[3]
        };
        for (int axis = 0; axis < 3; ++axis) {
            float raw_s = std::abs(node.world_transform.scale[axis]);
            item.target_sl_transform.scale[axis] = std::clamp(raw_s, kMinSlPrimScaleMeters, kMaxSlPrimScaleMeters);
        }

        if (node.vertex_count > kMaxSlVerticesPerMesh || node.primitive_count > kMaxSlFacesPerMesh) {
            item.strategy = NodeDeployStrategy::SplitByLimit;
        } else if (!node.geometry_hash.empty() && seen_geometry_hashes.count(node.geometry_hash) > 0) {
            item.strategy = NodeDeployStrategy::InstancedReuse;
            item.reuse_existing_mesh = true;
        } else {
            item.strategy = NodeDeployStrategy::IndividualObject;
            if (!node.geometry_hash.empty()) {
                seen_geometry_hashes.insert(node.geometry_hash);
            }
        }

        plan.push_back(std::move(item));
    }

    return plan;
}

} // namespace hybridworld::scene_deployment
