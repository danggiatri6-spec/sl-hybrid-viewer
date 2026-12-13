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

// Uses nlohmann/json or tinygltf already bundled in SL Viewer (LL::GLTF::Asset / LLGLTFLoader)
#include <nlohmann/json.hpp>

namespace hybridworld::scene_deployment {

namespace {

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

    nlohmann::json doc;
    try {
        doc = nlohmann::json::parse(json_text);
    } catch (const std::exception& ex) {
        out_error = std::string("GLB JSON parse error: ") + ex.what();
        return false;
    }

    if (!doc.contains("asset") || doc["asset"].value("version", "") != "2.0") {
        out_error = "glTF asset.version must be 2.0";
        return false;
    }

    // Verify self-contained buffers & images
    if (doc.contains("buffers") && doc["buffers"].is_array()) {
        for (const auto& buf : doc["buffers"]) {
            if (buf.contains("uri") && buf["uri"].is_string()) {
                const std::string uri = buf["uri"].get<std::string>();
                if (uri.rfind("data:", 0) != 0) {
                    out_error = "External buffer URI disallowed in self-contained GLB: " + uri;
                    return false;
                }
            }
        }
    }

    // Report unsupported extensions explicitly
    if (doc.contains("extensionsRequired") && doc["extensionsRequired"].is_array()) {
        for (const auto& ext : doc["extensionsRequired"]) {
            const std::string ext_name = ext.get<std::string>();
            if (ext_name != "KHR_materials_pbrSpecularGlossiness" &&
                ext_name != "KHR_texture_transform" &&
                ext_name != "KHR_materials_emissive_strength") {
                out_scene.warnings.push_back("Unsupported required extension: " + ext_name);
            }
        }
    }

    // Extract PBR Materials (Metallic-Roughness workflow -> SL PBR Material)
    if (doc.contains("materials") && doc["materials"].is_array()) {
        const auto& mats = doc["materials"];
        for (size_t i = 0; i < mats.size(); ++i) {
            const auto& m = mats[i];
            PbrMaterialSpec spec;
            spec.material_id = "mat_" + std::to_string(i);
            spec.name = m.value("name", spec.material_id);
            spec.alpha_mode = m.value("alphaMode", "OPAQUE");
            spec.alpha_cutoff = m.value("alphaCutoff", 0.5f);
            spec.double_sided = m.value("doubleSided", false);

            if (m.contains("pbrMetallicRoughness") && m["pbrMetallicRoughness"].is_object()) {
                const auto& pbr = m["pbrMetallicRoughness"];
                if (pbr.contains("baseColorFactor") && pbr["baseColorFactor"].is_array() && pbr["baseColorFactor"].size() == 4) {
                    for (int c = 0; c < 4; ++c) spec.base_color_factor[c] = pbr["baseColorFactor"][c].get<float>();
                }
                spec.metallic_factor = pbr.value("metallicFactor", 1.0f);
                spec.roughness_factor = pbr.value("roughnessFactor", 1.0f);
                if (pbr.contains("baseColorTexture") && pbr["baseColorTexture"].is_object()) {
                    spec.base_color_texture_index = pbr["baseColorTexture"].value("index", -1);
                }
                if (pbr.contains("metallicRoughnessTexture") && pbr["metallicRoughnessTexture"].is_object()) {
                    spec.metallic_roughness_texture_index = pbr["metallicRoughnessTexture"].value("index", -1);
                }
            }
            if (m.contains("normalTexture") && m["normalTexture"].is_object()) {
                spec.normal_texture_index = m["normalTexture"].value("index", -1);
            }
            if (m.contains("emissiveTexture") && m["emissiveTexture"].is_object()) {
                spec.emissive_texture_index = m["emissiveTexture"].value("index", -1);
            }
            if (m.contains("emissiveFactor") && m["emissiveFactor"].is_array() && m["emissiveFactor"].size() == 3) {
                for (int c = 0; c < 3; ++c) spec.emissive_factor[c] = m["emissiveFactor"][c].get<float>();
            }
            out_scene.materials.push_back(std::move(spec));
        }
    }

    // Track animated target nodes
    std::unordered_set<int> animated_nodes;
    if (doc.contains("animations") && doc["animations"].is_array()) {
        for (const auto& anim : doc["animations"]) {
            if (anim.contains("channels") && anim["channels"].is_array()) {
                for (const auto& ch : anim["channels"]) {
                    if (ch.contains("target") && ch["target"].contains("node")) {
                        animated_nodes.insert(ch["target"]["node"].get<int>());
                    }
                }
            }
        }
    }

    // Traverse Node Hierarchy from default scene roots
    if (!doc.contains("nodes") || !doc["nodes"].is_array()) {
        return true;
    }

    const auto& nodes = doc["nodes"];
    const auto& meshes = doc.value("meshes", nlohmann::json::array());
    const auto& accessors = doc.value("accessors", nlohmann::json::array());

    std::vector<int> root_indices;
    if (doc.contains("scenes") && doc["scenes"].is_array() && !doc["scenes"].empty()) {
        int scene_idx = doc.value("scene", 0);
        if (scene_idx >= 0 && static_cast<size_t>(scene_idx) < doc["scenes"].size()) {
            const auto& sc = doc["scenes"][scene_idx];
            if (sc.contains("nodes") && sc["nodes"].is_array()) {
                for (const auto& rn : sc["nodes"]) {
                    root_indices.push_back(rn.get<int>());
                }
            }
        }
    }
    if (root_indices.empty()) {
        for (size_t i = 0; i < nodes.size(); ++i) root_indices.push_back(static_cast<int>(i));
    }

    auto traverse = [&](auto& self, int node_idx, const NodeTransform& parent_tf) -> void {
        if (node_idx < 0 || static_cast<size_t>(node_idx) >= nodes.size()) return;
        const auto& n = nodes[node_idx];

        NodeTransform local_tf;
        if (n.contains("translation") && n["translation"].is_array() && n["translation"].size() == 3) {
            for (int i = 0; i < 3; ++i) local_tf.position[i] = n["translation"][i].get<float>();
        }
        if (n.contains("rotation") && n["rotation"].is_array() && n["rotation"].size() == 4) {
            for (int i = 0; i < 4; ++i) local_tf.rotation[i] = n["rotation"][i].get<float>();
        }
        if (n.contains("scale") && n["scale"].is_array() && n["scale"].size() == 3) {
            for (int i = 0; i < 3; ++i) local_tf.scale[i] = n["scale"][i].get<float>();
        }

        NodeTransform world_tf = combineTransform(parent_tf, local_tf);

        if (n.contains("mesh") && n["mesh"].is_number_integer()) {
            int mesh_idx = n["mesh"].get<int>();
            GlbSceneNodeSpec spec;
            spec.source_node_id = "node_" + std::to_string(node_idx);
            spec.name = n.value("name", spec.source_node_id);
            spec.mesh_index = mesh_idx;
            spec.world_transform = world_tf;
            spec.has_animation = animated_nodes.count(node_idx) > 0;

            if (mesh_idx >= 0 && static_cast<size_t>(mesh_idx) < meshes.size()) {
                const auto& mesh_obj = meshes[mesh_idx];
                const auto& prims = mesh_obj.value("primitives", nlohmann::json::array());
                spec.primitive_count = static_cast<uint32_t>(prims.size());
                std::string sig_acc = "mesh:" + std::to_string(mesh_idx);
                for (const auto& prim : prims) {
                    if (spec.material_index < 0 && prim.contains("material")) {
                        spec.material_index = prim["material"].get<int>();
                    }
                    if (prim.contains("attributes") && prim["attributes"].contains("POSITION")) {
                        int pos_acc = prim["attributes"]["POSITION"].get<int>();
                        if (pos_acc >= 0 && static_cast<size_t>(pos_acc) < accessors.size()) {
                            spec.vertex_count += accessors[pos_acc].value("count", 0u);
                        }
                        sig_acc += ":pos" + std::to_string(pos_acc);
                    }
                    if (prim.contains("indices")) {
                        int idx_acc = prim["indices"].get<int>();
                        if (idx_acc >= 0 && static_cast<size_t>(idx_acc) < accessors.size()) {
                            spec.triangle_count += accessors[idx_acc].value("count", 0u) / 3u;
                        }
                        sig_acc += ":idx" + std::to_string(idx_acc);
                    }
                }
                std::vector<uint8_t> sig_bytes(sig_acc.begin(), sig_acc.end());
                spec.geometry_hash = computeSha256Hex(sig_bytes);
            }
            out_scene.nodes.push_back(std::move(spec));
        }

        if (n.contains("children") && n["children"].is_array()) {
            for (const auto& ch : n["children"]) {
                self(self, ch.get<int>(), world_tf);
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
