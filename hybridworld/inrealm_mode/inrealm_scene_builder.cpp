#include "llviewerprecompiledheaders.h"
#include "inrealm_scene_builder.h"

#include "llcorehttputil.h"
#include "llcoros.h"
#include "llenvironment.h"
#include "llgl.h"
#include "llrender.h"

// Reuse Firestorm's single TinyGLTF implementation in llgltfloader.cpp.
// Defining TINYGLTF_IMPLEMENTATION here would create duplicate implementation symbols.
#include "tinygltf/tiny_gltf.h"

#include <boost/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace hybridworld::inrealm {

namespace {

struct GlbVertex {
    float pos[3];
    float nor[3];
    float uv[2];
};

struct GlbPrimitiveGpu {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei index_count = 0;
    GLuint tex_id = 0;
    float base_color[4] = {0.8f, 0.8f, 0.8f, 1.0f};
};

struct GlbModelGpu {
    std::vector<GlbPrimitiveGpu> primitives;
    float bbox_min[3] = {-0.5f, -0.5f, 0.0f};
    float bbox_max[3] = {0.5f, 0.5f, 1.0f};
};

struct GlbRenderState {
    GLuint program = 0;
    bool attempted = false;
    GLint u_mvp = -1;
    GLint u_model = -1;
    GLint u_base_color = -1;
    GLint u_has_tex = -1;
    GLint u_tex = -1;
    GLint u_sun_dir = -1;
    std::mutex model_mtx;
    std::unordered_map<std::string, tinygltf::Model> pending_models;
    std::unordered_map<std::string, GlbModelGpu> gpu_models;
};

GlbRenderState& glbState() {
    static GlbRenderState st;
    return st;
}

void destroyGlbModelGpu(GlbModelGpu& model) {
    std::unordered_set<GLuint> textures;
    for (auto& primitive : model.primitives) {
        if (primitive.vao) glDeleteVertexArrays(1, &primitive.vao);
        if (primitive.vbo) glDeleteBuffers(1, &primitive.vbo);
        if (primitive.ebo) glDeleteBuffers(1, &primitive.ebo);
        if (primitive.tex_id) textures.insert(primitive.tex_id);
        primitive.vao = primitive.vbo = primitive.ebo = primitive.tex_id = 0;
        primitive.index_count = 0;
    }
    for (GLuint texture : textures) {
        glDeleteTextures(1, &texture);
    }
    model.primitives.clear();
}


const char* kGlbVS = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_nor;
layout(location = 2) in vec2 a_uv;

uniform mat4 u_mvp;
uniform mat4 u_model;

out vec3 v_nor;
out vec2 v_uv;

void main() {
    v_nor = normalize(mat3(u_model) * a_nor);
    v_uv = a_uv;
    gl_Position = u_mvp * vec4(a_pos, 1.0);
}
)GLSL";

const char* kGlbFS = R"GLSL(
#version 330 core
in vec3 v_nor;
in vec2 v_uv;

uniform vec4 u_base_color;
uniform int u_has_tex;
uniform sampler2D u_tex;
uniform vec3 u_sun_dir;

out vec4 FragColor;

void main() {
    vec4 col = u_base_color;
    if (u_has_tex != 0) {
        col *= texture(u_tex, v_uv);
    }
    vec3 n = normalize(v_nor);
    float ndl = max(dot(n, normalize(u_sun_dir)), 0.0);
    vec3 lit = col.rgb * (0.38 + 0.72 * ndl);
    FragColor = vec4(lit, col.a);
}
)GLSL";

GLuint compileStage(GLenum type, const char* src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

bool ensureGlbShader() {
    auto& st = glbState();
    if (st.program) return true;
    if (st.attempted) return false;
    st.attempted = true;

    GLuint vs = compileStage(GL_VERTEX_SHADER, kGlbVS);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, kGlbFS);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    st.program = prog;
    st.u_mvp = glGetUniformLocation(prog, "u_mvp");
    st.u_model = glGetUniformLocation(prog, "u_model");
    st.u_base_color = glGetUniformLocation(prog, "u_base_color");
    st.u_has_tex = glGetUniformLocation(prog, "u_has_tex");
    st.u_tex = glGetUniformLocation(prog, "u_tex");
    st.u_sun_dir = glGetUniformLocation(prog, "u_sun_dir");
    return true;
}

void mat4Mul(const float a[16], const float b[16], float out[16]) {
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            out[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
}

void buildTransformMatrix(
    const std::array<float, 3>& pos,
    const std::array<float, 3>& rot_deg,
    const std::array<float, 3>& scl,
    float out[16])
{
    const float kDeg2Rad = 3.1415926535f / 180.0f;
    float cz = std::cos(rot_deg[2] * kDeg2Rad);
    float sz = std::sin(rot_deg[2] * kDeg2Rad);

    std::memset(out, 0, sizeof(float) * 16);
    out[0] = cz * scl[0];
    out[1] = sz * scl[0];
    out[4] = -sz * scl[1];
    out[5] = cz * scl[1];
    out[10] = scl[2];
    out[12] = pos[0];
    out[13] = pos[1];
    out[14] = pos[2];
    out[15] = 1.0f;
}

void uploadPendingModelToGpu(const std::string& key, const tinygltf::Model& model) {
    auto& st = glbState();
    {
        std::lock_guard<std::mutex> cache_lock(st.model_mtx);
        if (st.gpu_models.find(key) != st.gpu_models.end()) return;
    }
    GLint prev_vao = 0, prev_array_buffer = 0, prev_active_texture = GL_TEXTURE0, prev_texture_2d = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_texture);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_texture_2d);

    GlbModelGpu gpu;
    gpu.bbox_min[0] = gpu.bbox_min[1] = gpu.bbox_min[2] = 1e9f;
    gpu.bbox_max[0] = gpu.bbox_max[1] = gpu.bbox_max[2] = -1e9f;

    std::vector<GLuint> tex_ids(model.textures.size(), 0);
    for (size_t ti = 0; ti < model.textures.size(); ++ti) {
        int img_idx = model.textures[ti].source;
        if (img_idx < 0 || img_idx >= static_cast<int>(model.images.size())) continue;
        const auto& img = model.images[img_idx];
        if (img.image.empty() || img.width <= 0 || img.height <= 0) continue;
        GLuint tid = 0;
        glGenTextures(1, &tid);
        glBindTexture(GL_TEXTURE_2D, tid);
        GLenum fmt = (img.component == 4) ? GL_RGBA : (img.component == 3 ? GL_RGB : GL_RED);
        glTexImage2D(GL_TEXTURE_2D, 0, fmt, img.width, img.height, 0, fmt, GL_UNSIGNED_BYTE, img.image.data());
        glGenerateMipmap(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        tex_ids[ti] = tid;
    }

    auto processMesh = [&](const tinygltf::Mesh& mesh, const float node_mat[16]) {
        for (const auto& prim : mesh.primitives) {
            if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1) continue;
            auto pos_it = prim.attributes.find("POSITION");
            if (pos_it == prim.attributes.end()) continue;

            const auto& pos_acc = model.accessors[pos_it->second];
            const auto& pos_bv = model.bufferViews[pos_acc.bufferView];
            const auto& pos_buf = model.buffers[pos_bv.buffer];
            const uint8_t* pos_ptr = pos_buf.data.data() + pos_bv.byteOffset + pos_acc.byteOffset;
            size_t pos_stride = pos_acc.ByteStride(pos_bv) ? pos_acc.ByteStride(pos_bv) : 12;

            const uint8_t* nor_ptr = nullptr;
            size_t nor_stride = 12;
            if (auto it = prim.attributes.find("NORMAL"); it != prim.attributes.end()) {
                const auto& acc = model.accessors[it->second];
                const auto& bv = model.bufferViews[acc.bufferView];
                nor_ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                if (acc.ByteStride(bv)) nor_stride = acc.ByteStride(bv);
            }

            const uint8_t* uv_ptr = nullptr;
            size_t uv_stride = 8;
            if (auto it = prim.attributes.find("TEXCOORD_0"); it != prim.attributes.end()) {
                const auto& acc = model.accessors[it->second];
                const auto& bv = model.bufferViews[acc.bufferView];
                if (acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT) {
                    uv_ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                    if (acc.ByteStride(bv)) uv_stride = acc.ByteStride(bv);
                }
            }

            std::vector<GlbVertex> verts(pos_acc.count);
            for (size_t i = 0; i < pos_acc.count; ++i) {
                const float* p = reinterpret_cast<const float*>(pos_ptr + i * pos_stride);
                // Convert glTF Y-up (x, y, z) -> SL Z-up (x, -z, y) after node_mat
                float wx = node_mat[0] * p[0] + node_mat[4] * p[1] + node_mat[8] * p[2] + node_mat[12];
                float wy = node_mat[1] * p[0] + node_mat[5] * p[1] + node_mat[9] * p[2] + node_mat[13];
                float wz = node_mat[2] * p[0] + node_mat[6] * p[1] + node_mat[10] * p[2] + node_mat[14];
                float sx = wx;
                float sy = -wz;
                float sz = wy;

                verts[i].pos[0] = sx;
                verts[i].pos[1] = sy;
                verts[i].pos[2] = sz;
                gpu.bbox_min[0] = std::min(gpu.bbox_min[0], sx);
                gpu.bbox_min[1] = std::min(gpu.bbox_min[1], sy);
                gpu.bbox_min[2] = std::min(gpu.bbox_min[2], sz);
                gpu.bbox_max[0] = std::max(gpu.bbox_max[0], sx);
                gpu.bbox_max[1] = std::max(gpu.bbox_max[1], sy);
                gpu.bbox_max[2] = std::max(gpu.bbox_max[2], sz);

                if (nor_ptr) {
                    const float* n = reinterpret_cast<const float*>(nor_ptr + i * nor_stride);
                    verts[i].nor[0] = n[0];
                    verts[i].nor[1] = -n[2];
                    verts[i].nor[2] = n[1];
                } else {
                    verts[i].nor[0] = 0.0f;
                    verts[i].nor[1] = 0.0f;
                    verts[i].nor[2] = 1.0f;
                }

                if (uv_ptr) {
                    const float* u = reinterpret_cast<const float*>(uv_ptr + i * uv_stride);
                    verts[i].uv[0] = u[0];
                    verts[i].uv[1] = u[1];
                } else {
                    verts[i].uv[0] = 0.0f;
                    verts[i].uv[1] = 0.0f;
                }
            }

            std::vector<uint32_t> indices;
            if (prim.indices >= 0) {
                const auto& acc = model.accessors[prim.indices];
                const auto& bv = model.bufferViews[acc.bufferView];
                const uint8_t* ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                indices.resize(acc.count);
                for (size_t i = 0; i < acc.count; ++i) {
                    if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) {
                        indices[i] = reinterpret_cast<const uint32_t*>(ptr)[i];
                    } else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
                        indices[i] = reinterpret_cast<const uint16_t*>(ptr)[i];
                    } else {
                        indices[i] = ptr[i];
                    }
                }
            } else {
                indices.resize(pos_acc.count);
                for (size_t i = 0; i < pos_acc.count; ++i) indices[i] = static_cast<uint32_t>(i);
            }

            GlbPrimitiveGpu gp;
            if (prim.material >= 0 && prim.material < static_cast<int>(model.materials.size())) {
                const auto& m = model.materials[prim.material];
                const auto& bc = m.pbrMetallicRoughness.baseColorFactor;
                if (bc.size() == 4) {
                    for (int c = 0; c < 4; ++c) gp.base_color[c] = static_cast<float>(bc[c]);
                }
                int t_idx = m.pbrMetallicRoughness.baseColorTexture.index;
                if (t_idx >= 0 && t_idx < static_cast<int>(tex_ids.size())) {
                    gp.tex_id = tex_ids[t_idx];
                }
            }

            glGenVertexArrays(1, &gp.vao);
            glGenBuffers(1, &gp.vbo);
            glGenBuffers(1, &gp.ebo);
            glBindVertexArray(gp.vao);
            glBindBuffer(GL_ARRAY_BUFFER, gp.vbo);
            glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(GlbVertex), verts.data(), GL_STATIC_DRAW);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gp.ebo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(uint32_t), indices.data(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, pos));
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, nor));
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, uv));
            glBindVertexArray(0);

            gp.index_count = static_cast<GLsizei>(indices.size());
            gpu.primitives.push_back(gp);
        }
    };

    float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    for (const auto& node : model.nodes) {
        if (node.mesh >= 0 && node.mesh < static_cast<int>(model.meshes.size())) {
            float node_mat[16];
            std::memcpy(node_mat, identity, sizeof(identity));
            if (node.translation.size() == 3) {
                node_mat[12] = static_cast<float>(node.translation[0]);
                node_mat[13] = static_cast<float>(node.translation[1]);
                node_mat[14] = static_cast<float>(node.translation[2]);
            }
            processMesh(model.meshes[node.mesh], node_mat);
        }
    }
    if (gpu.primitives.empty()) {
        for (const auto& mesh : model.meshes) {
            processMesh(mesh, identity);
        }
    }
    if (gpu.bbox_min[0] > gpu.bbox_max[0]) {
        gpu.bbox_min[0] = gpu.bbox_min[1] = gpu.bbox_min[2] = -0.5f;
        gpu.bbox_max[0] = gpu.bbox_max[1] = gpu.bbox_max[2] = 0.5f;
    }
    bool inserted = false;
    {
        std::lock_guard<std::mutex> lock(st.model_mtx);
        if (st.gpu_models.find(key) == st.gpu_models.end()) {
            st.gpu_models.emplace(key, std::move(gpu));
            inserted = true;
        }
    }
    if (!inserted) {
        // Another upload won the cache race; dispose of this duplicate GPU allocation.
        destroyGlbModelGpu(gpu);
    }

    // Restore the viewer's bindings; element-array binding is VAO state and is restored
    // by rebinding the previous VAO.
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buffer));
    glActiveTexture(static_cast<GLenum>(prev_active_texture));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_texture_2d));
}

} // namespace

void releaseInRealmSceneBuilderGpuResources() {
    auto& st = glbState();
    std::vector<GlbModelGpu> retired_models;
    GLuint program = 0;
    {
        std::lock_guard<std::mutex> cache_lock(st.model_mtx);
        st.pending_models.clear();
        retired_models.reserve(st.gpu_models.size());
        for (auto& entry : st.gpu_models) {
            retired_models.push_back(std::move(entry.second));
        }
        st.gpu_models.clear();
        program = st.program;
        st.program = 0;
        st.attempted = false;
        st.u_mvp = st.u_model = st.u_base_color = st.u_has_tex = st.u_tex = st.u_sun_dir = -1;
    }
    for (auto& model : retired_models) {
        destroyGlbModelGpu(model);
    }
    if (program) glDeleteProgram(program);
}

InRealmSceneBuilder::~InRealmSceneBuilder() = default;

void InRealmSceneBuilder::setAnchorPosition(const std::array<float, 3>& anchor) {
    std::lock_guard<std::mutex> lk(mtx_);
    anchor_pos_ = anchor;
}

std::array<float, 3> InRealmSceneBuilder::anchorPosition() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return anchor_pos_;
}

bool InRealmSceneBuilder::loadCloudModel(
    const std::string& id,
    const std::string& name,
    const std::string& cloud_asset_path,
    const std::vector<uint8_t>& glb_bytes,
    const std::array<float, 3>& pos,
    const std::array<float, 4>& quat_xyzw,
    const std::array<float, 3>& scl,
    std::string& out_error)
{
    const std::string key = "cloud:" + cloud_asset_path;
    auto& st = glbState();
    bool model_cached = false;
    {
        std::lock_guard<std::mutex> cache_lock(st.model_mtx);
        model_cached = st.gpu_models.find(key) != st.gpu_models.end()
            || st.pending_models.find(key) != st.pending_models.end();
    }
    if (!model_cached)
    {
        tinygltf::TinyGLTF loader;
        tinygltf::Model model;
        std::string err, warn;
        if (!loader.LoadBinaryFromMemory(&model, &err, &warn, glb_bytes.data(), static_cast<unsigned int>(glb_bytes.size()))) {
            out_error = "GLB parse failed: " + err;
            return false;
        }
        std::lock_guard<std::mutex> cache_lock(st.model_mtx);
        if (st.gpu_models.find(key) == st.gpu_models.end()
            && st.pending_models.find(key) == st.pending_models.end())
        {
            st.pending_models.emplace(key, std::move(model));
        }
    }

    float yaw_rad = std::atan2(
        2.0f * (quat_xyzw[3] * quat_xyzw[2] + quat_xyzw[0] * quat_xyzw[1]),
        1.0f - 2.0f * (quat_xyzw[1] * quat_xyzw[1] + quat_xyzw[2] * quat_xyzw[2])
    );

    std::lock_guard<std::mutex> lk(mtx_);
    SceneBuilderItem item;
    item.id = id;
    item.cloud_instance_id = id;
    item.name = name.empty() ? id : name;
    item.kind = "glb";
    item.cloud_asset_path = cloud_asset_path;
    item.position = pos;
    item.rotation_deg = {0.0f, 0.0f, yaw_rad * (180.0f / 3.1415926535f)};
    item.scale = scl;
    item.model_key = key;
    items_.push_back(std::move(item));
    if (selected_index_ < 0) selected_index_ = 0;
    return true;
}

void InRealmSceneBuilder::clearCloudModels() {
    std::lock_guard<std::mutex> lk(mtx_);
    items_.erase(
        std::remove_if(items_.begin(), items_.end(), [](const SceneBuilderItem& it) {
            return !it.cloud_asset_path.empty() && it.local_glb_path.empty();
        }),
        items_.end()
    );
    if (selected_index_ >= static_cast<int>(items_.size())) {
        selected_index_ = items_.empty() ? -1 : static_cast<int>(items_.size()) - 1;
    }
}

int InRealmSceneBuilder::addLocalGlb(const std::string& file_path, const std::array<float, 3>& world_pos, std::string& out_error) {
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err, warn;
    if (!loader.LoadBinaryFromFile(&model, &err, &warn, file_path)) {
        out_error = "Failed to load GLB: " + err;
        return -1;
    }

    const std::string key = "local:" + file_path;
    {
        auto& cache = glbState();
        std::lock_guard<std::mutex> cache_lock(cache.model_mtx);
        cache.pending_models.insert_or_assign(key, std::move(model));
    }

    std::lock_guard<std::mutex> lk(mtx_);
    SceneBuilderItem item;
    item.id = "obj_" + std::to_string(next_id_++);
    item.name = std::filesystem::path(file_path).stem().string();
    item.kind = "glb";
    item.local_glb_path = file_path;
    item.position = {
        world_pos[0] - anchor_pos_[0],
        world_pos[1] - anchor_pos_[1],
        world_pos[2] - anchor_pos_[2]
    };
    item.model_key = key;
    items_.push_back(std::move(item));
    selected_index_ = static_cast<int>(items_.size()) - 1;
    return selected_index_;
}

int InRealmSceneBuilder::addPlaceholder(const std::string& kind, const std::array<float, 3>& world_pos) {
    std::lock_guard<std::mutex> lk(mtx_);
    SceneBuilderItem item;
    uint32_t num = next_id_++;
    item.id = kind + "_" + std::to_string(num);
    item.name = kind + " #" + std::to_string(num);
    item.kind = kind;
    item.position = {
        world_pos[0] - anchor_pos_[0],
        world_pos[1] - anchor_pos_[1],
        world_pos[2] - anchor_pos_[2]
    };
    items_.push_back(std::move(item));
    selected_index_ = static_cast<int>(items_.size()) - 1;
    return selected_index_;
}

bool InRealmSceneBuilder::attachGlbToSelected(const std::string& file_path, std::string& out_error) {
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err, warn;
    if (!loader.LoadBinaryFromFile(&model, &err, &warn, file_path)) {
        out_error = "Failed to load GLB: " + err;
        return false;
    }
    const std::string key = "local:" + file_path;

    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        out_error = "No item selected";
        return false;
    }
    {
        auto& cache = glbState();
        std::lock_guard<std::mutex> cache_lock(cache.model_mtx);
        cache.pending_models.insert_or_assign(key, std::move(model));
    }
    items_[selected_index_].local_glb_path = file_path;
    items_[selected_index_].model_key = key;
    items_[selected_index_].kind = "glb";
    return true;
}

bool InRealmSceneBuilder::removeSelected() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return false;
    items_.erase(items_.begin() + selected_index_);
    if (items_.empty()) selected_index_ = -1;
    else if (selected_index_ >= static_cast<int>(items_.size())) selected_index_ = static_cast<int>(items_.size()) - 1;
    return true;
}


namespace {
std::string siblingGroupKey(const SceneBuilderItem& item) {
    if (!item.owned_item_id.empty()) return "owned:" + item.owned_item_id;
    if (!item.model_key.empty()) return "model:" + item.model_key;
    if (!item.cloud_asset_path.empty()) return "cloud:" + item.cloud_asset_path;
    if (!item.local_glb_path.empty()) return "local:" + item.local_glb_path;
    return "kind:" + item.kind;
}
}

int InRealmSceneBuilder::duplicateSelected(float offset_x, float offset_y, float offset_z, std::string* out_error) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        if (out_error) *out_error = "Nothing selected";
        return -1;
    }
    const SceneBuilderItem& src = items_[selected_index_];
    if (!src.allow_copy) {
        if (out_error) *out_error = "Item is no-copy";
        return -1;
    }
    SceneBuilderItem copy = src;
    copy.id = (src.kind.empty() ? "obj" : src.kind) + "_" + std::to_string(next_id_++);
    copy.cloud_instance_id.clear();
    copy.position[0] += offset_x;
    copy.position[1] += offset_y;
    copy.position[2] += offset_z;
    items_.push_back(std::move(copy));
    selected_index_ = static_cast<int>(items_.size()) - 1;
    return selected_index_;
}

std::vector<int> InRealmSceneBuilder::siblingIndicesForSelected() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<int> siblings;
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return siblings;
    const std::string key = siblingGroupKey(items_[selected_index_]);
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        if (siblingGroupKey(items_[i]) == key) siblings.push_back(i);
    }
    return siblings;
}

bool InRealmSceneBuilder::isSelectedCopyable() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return selected_index_ >= 0 && selected_index_ < static_cast<int>(items_.size()) && items_[selected_index_].allow_copy;
}

bool InRealmSceneBuilder::setCloudInstanceId(const std::string& local_item_id, const std::string& cloud_instance_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& item : items_) if (item.id == local_item_id) { item.cloud_instance_id = cloud_instance_id; return true; }
    return false;
}

bool InRealmSceneBuilder::setCloudItemMetadata(const std::string& local_item_id, const std::string& owned_item_id, bool allow_copy) {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& item : items_) if (item.id == local_item_id) { item.owned_item_id = owned_item_id; item.allow_copy = allow_copy; return true; }
    return false;
}

bool InRealmSceneBuilder::updateItemTransformById(const std::string& local_item_id, const std::array<float, 3>& position, const std::array<float, 3>& rotation_deg, const std::array<float, 3>& scale) {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& item : items_) if (item.id == local_item_id) { item.position = position; item.rotation_deg = rotation_deg; item.scale = scale; return true; }
    return false;
}

bool InRealmSceneBuilder::removeItemById(const std::string& local_item_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = std::find_if(items_.begin(), items_.end(), [&](const SceneBuilderItem& item) { return item.id == local_item_id; });
    if (it == items_.end()) return false;
    const int removed = static_cast<int>(std::distance(items_.begin(), it));
    items_.erase(it);
    if (selected_index_ == removed) selected_index_ = items_.empty() ? -1 : std::min(removed, static_cast<int>(items_.size()) - 1);
    else if (selected_index_ > removed) --selected_index_;
    return true;
}

void InRealmSceneBuilder::selectIndex(int idx) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (idx >= 0 && idx < static_cast<int>(items_.size())) selected_index_ = idx;
}

int InRealmSceneBuilder::selectedIndex() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return selected_index_;
}

void InRealmSceneBuilder::moveSelected(float dx, float dy, float dz) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    items_[selected_index_].position[0] += dx;
    items_[selected_index_].position[1] += dy;
    items_[selected_index_].position[2] += dz;
}

void InRealmSceneBuilder::rotateSelectedYaw(float delta_deg) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    items_[selected_index_].rotation_deg[2] += delta_deg;
}

void InRealmSceneBuilder::scaleSelected(float delta) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    auto& s = items_[selected_index_].scale;
    s[0] = std::max(0.05f, s[0] + delta);
    s[1] = std::max(0.05f, s[1] + delta);
    s[2] = std::max(0.05f, s[2] + delta);
}

void InRealmSceneBuilder::moveSelectedToWorld(const std::array<float, 3>& world_pos) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    items_[selected_index_].position = {
        world_pos[0] - anchor_pos_[0],
        world_pos[1] - anchor_pos_[1],
        world_pos[2] - anchor_pos_[2]
    };
}

std::vector<SceneBuilderItem> InRealmSceneBuilder::itemsSnapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return items_;
}

void InRealmSceneBuilder::renderAll(const std::array<float, 3>& /*camera_pos*/) {
    std::vector<SceneBuilderItem> items;
    std::array<float, 3> anchor;
    int sel = -1;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        items = items_;
        anchor = anchor_pos_;
        sel = selected_index_;
    }

    std::unordered_set<std::string> live_model_keys;
    for (const auto& item : items) {
        if (!item.model_key.empty()) live_model_keys.insert(item.model_key);
    }

    auto& st = glbState();
    std::vector<GlbModelGpu> retired_models;
    std::unordered_map<std::string, tinygltf::Model> pending_models;
    {
        std::lock_guard<std::mutex> cache_lock(st.model_mtx);
        for (auto it = st.pending_models.begin(); it != st.pending_models.end();) {
            if (live_model_keys.find(it->first) == live_model_keys.end()) {
                it = st.pending_models.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = st.gpu_models.begin(); it != st.gpu_models.end();) {
            if (live_model_keys.find(it->first) == live_model_keys.end()) {
                retired_models.push_back(std::move(it->second));
                it = st.gpu_models.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& retired : retired_models) {
        destroyGlbModelGpu(retired);
    }
    if (items.empty()) return;
    {
        std::lock_guard<std::mutex> cache_lock(st.model_mtx);
        pending_models.swap(st.pending_models);
    }
    for (const auto& [key, model] : pending_models) {
        uploadPendingModelToGpu(key, model);
    }

    float mv[16], proj[16], vp[16];
    for (int i = 0; i < 16; ++i) {
        mv[i] = static_cast<float>(gGLModelView[i]);
        proj[i] = static_cast<float>(gGLProjection[i]);
    }
    mat4Mul(proj, mv, vp);

    if (ensureGlbShader()) {
        GLint prev_program = 0, prev_vao = 0, prev_active_texture = GL_TEXTURE0, prev_texture_0 = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &prev_program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active_texture);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_texture_0);

        glUseProgram(st.program);
        glUniform3f(st.u_sun_dir, 0.45f, 0.35f, 0.82f);

        for (size_t idx = 0; idx < items.size(); ++idx) {
            const auto& item = items[idx];
            if (item.model_key.empty()) continue;
            GlbModelGpu gpu_model;
            bool has_gpu_model = false;
            {
                std::lock_guard<std::mutex> cache_lock(st.model_mtx);
                auto it = st.gpu_models.find(item.model_key);
                if (it != st.gpu_models.end())
                {
                    gpu_model = it->second;
                    has_gpu_model = true;
                }
            }
            if (!has_gpu_model) continue;

            std::array<float, 3> wpos = {
                anchor[0] + item.position[0],
                anchor[1] + item.position[1],
                anchor[2] + item.position[2]
            };
            float model_mat[16], mvp[16];
            buildTransformMatrix(wpos, item.rotation_deg, item.scale, model_mat);
            mat4Mul(vp, model_mat, mvp);

            glUniformMatrix4fv(st.u_mvp, 1, GL_FALSE, mvp);
            glUniformMatrix4fv(st.u_model, 1, GL_FALSE, model_mat);

            for (const auto& gp : gpu_model.primitives) {
                glUniform4fv(st.u_base_color, 1, gp.base_color);
                if (gp.tex_id) {
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, gp.tex_id);
                    glUniform1i(st.u_tex, 0);
                    glUniform1i(st.u_has_tex, 1);
                } else {
                    glUniform1i(st.u_has_tex, 0);
                }
                glBindVertexArray(gp.vao);
                glDrawElements(GL_TRIANGLES, gp.index_count, GL_UNSIGNED_INT, nullptr);
            }
        }
        glBindVertexArray(static_cast<GLuint>(prev_vao));
        glUseProgram(static_cast<GLuint>(prev_program));
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_texture_0));
        glActiveTexture(static_cast<GLenum>(prev_active_texture));
    }

    // Draw placeholder markers + selection highlight box using immediate gGL lines
    for (size_t idx = 0; idx < items.size(); ++idx) {
        const auto& item = items[idx];
        const bool is_sel = (static_cast<int>(idx) == sel);
        const bool is_placeholder = item.model_key.empty();
        if (!is_sel && !is_placeholder) continue;

        float cx = anchor[0] + item.position[0];
        float cy = anchor[1] + item.position[1];
        float cz = anchor[2] + item.position[2];

        float bmin[3] = {-0.6f, -0.6f, 0.0f};
        float bmax[3] = {0.6f, 0.6f, 1.8f};
        if (!is_placeholder) {
            std::array<float, 3> model_bbox_min{};
            std::array<float, 3> model_bbox_max{};
            bool has_model_bounds = false;
            {
                std::lock_guard<std::mutex> cache_lock(st.model_mtx);
                auto it = st.gpu_models.find(item.model_key);
                if (it != st.gpu_models.end()) {
                    for (int k = 0; k < 3; ++k) {
                        model_bbox_min[k] = it->second.bbox_min[k];
                        model_bbox_max[k] = it->second.bbox_max[k];
                    }
                    has_model_bounds = true;
                }
            }
            if (has_model_bounds) {
                for (int k = 0; k < 3; ++k) {
                    bmin[k] = model_bbox_min[k] * item.scale[k];
                    bmax[k] = model_bbox_max[k] * item.scale[k];
                }
            }
        }

        if (is_sel) gGL.color4f(0.1f, 0.95f, 1.0f, 1.0f);
        else if (item.kind == "tree") gGL.color4f(0.2f, 0.85f, 0.25f, 1.0f);
        else if (item.kind == "pier") gGL.color4f(0.85f, 0.62f, 0.25f, 1.0f);
        else if (item.kind == "boat") gGL.color4f(0.95f, 0.95f, 0.95f, 1.0f);
        else gGL.color4f(0.65f, 0.65f, 0.70f, 1.0f);

        float x0 = cx + bmin[0], x1 = cx + bmax[0];
        float y0 = cy + bmin[1], y1 = cy + bmax[1];
        float z0 = cz + bmin[2], z1 = cz + bmax[2];

        gGL.begin(LLRender::LINES);
        // Bottom
        gGL.vertex3f(x0,y0,z0); gGL.vertex3f(x1,y0,z0);
        gGL.vertex3f(x1,y0,z0); gGL.vertex3f(x1,y1,z0);
        gGL.vertex3f(x1,y1,z0); gGL.vertex3f(x0,y1,z0);
        gGL.vertex3f(x0,y1,z0); gGL.vertex3f(x0,y0,z0);
        // Top
        gGL.vertex3f(x0,y0,z1); gGL.vertex3f(x1,y0,z1);
        gGL.vertex3f(x1,y0,z1); gGL.vertex3f(x1,y1,z1);
        gGL.vertex3f(x1,y1,z1); gGL.vertex3f(x0,y1,z1);
        gGL.vertex3f(x0,y1,z1); gGL.vertex3f(x0,y0,z1);
        // Pillars
        gGL.vertex3f(x0,y0,z0); gGL.vertex3f(x0,y0,z1);
        gGL.vertex3f(x1,y0,z0); gGL.vertex3f(x1,y0,z1);
        gGL.vertex3f(x1,y1,z0); gGL.vertex3f(x1,y1,z1);
        gGL.vertex3f(x0,y1,z0); gGL.vertex3f(x0,y1,z1);
        gGL.end();
    }
}

std::string InRealmSceneBuilder::buildManifestJson(const std::string& scene_id, const std::string& title) const {
    auto items = itemsSnapshot();
    boost::json::object root;
    root["format"] = "inrealm-scene-pack";
    root["formatVersion"] = 1;

    boost::json::object sc;
    sc["id"] = scene_id;
    sc["title"] = title;
    root["scene"] = sc;

    boost::json::array models_arr;
    for (const auto& item : items) {
        boost::json::object m;
        m["id"] = item.id;
        m["name"] = item.name;
        m["kind"] = item.kind;
        if (!item.local_glb_path.empty()) {
            std::string fname = std::filesystem::path(item.local_glb_path).filename().string();
            m["asset"] = "assets/models/" + fname;
        } else if (!item.cloud_asset_path.empty()) {
            m["asset"] = item.cloud_asset_path;
        } else {
            m["asset"] = "assets/models/" + item.id + ".glb";
            m["pendingUpload"] = true;
        }
        m["position"] = boost::json::array{item.position[0], item.position[1], item.position[2]};
        float half_yaw = item.rotation_deg[2] * (3.1415926535f / 180.0f) * 0.5f;
        m["rotation"] = boost::json::array{0.0, 0.0, std::sin(half_yaw), std::cos(half_yaw)};
        m["scale"] = boost::json::array{item.scale[0], item.scale[1], item.scale[2]};
        models_arr.push_back(m);
    }

    boost::json::object content;
    content["models"] = models_arr;
    root["content"] = content;
    return boost::json::serialize(root);
}

bool InRealmSceneBuilder::exportLayoutJson(const std::string& title, const std::string& out_path, std::string& out_error) const {
    try {
        std::filesystem::path p(out_path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path());
        std::ofstream ofs(out_path, std::ios::binary);
        if (!ofs) {
            out_error = "Cannot write to " + out_path;
            return false;
        }
        ofs << buildManifestJson("local_draft", title);
        return true;
    } catch (const std::exception& e) {
        out_error = e.what();
        return false;
    }
}

void InRealmSceneBuilder::saveAndPublishSceneAsync(
    const std::string& cloud_api_base,
    const std::string& api_key,
    const std::string& title,
    std::function<void(bool, const std::string&)> callback)
{
    auto items = itemsSnapshot();
    LLCoros::instance().launch("InRealmSaveAsSceneCoro", [this, cloud_api_base, api_key, title, items, callback]() {
        LLCore::HttpOptions::ptr_t options = std::make_shared<LLCore::HttpOptions>();
        options->setFollowRedirects(false);
        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSceneBuilderSave", LLCore::HttpRequest::DEFAULT_POLICY_ID);
        LLCore::HttpRequest::ptr_t req = std::make_shared<LLCore::HttpRequest>();

        auto makeHeaders = [&](const std::string& ct) {
            LLCore::HttpHeaders::ptr_t h = std::make_shared<LLCore::HttpHeaders>();
            h->append("Content-Type", ct);
            h->append("Accept", "application/json");
            h->append("X-API-Key", api_key);
            return h;
        };

        // 1. POST /api/v1/scenes
        boost::json::object create_body;
        create_body["title"] = title;
        create_body["visibility"] = "unlisted";
        std::string create_str = boost::json::serialize(create_body);
        LLCore::BufferArray::ptr_t buf1(new LLCore::BufferArray());
        buf1->append(create_str.data(), create_str.size());
        LLSD res1 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes", buf1, options, makeHeaders("application/json"));
        LLCore::HttpStatus st1 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(res1);
        if (!st1) {
            if (callback) callback(false, "Create scene failed: " + st1.toString());
            return;
        }
        const auto& bin1 = res1[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW].asBinary();
        std::string json1(bin1.begin(), bin1.end());
        std::string scene_id;
        try {
            auto v = boost::json::parse(json1);
            if (v.is_object() && v.as_object().if_contains("id")) {
                auto s = v.as_object().at("id").as_string();
                scene_id.assign(s.c_str(), s.size());
            }
        } catch (...) {}
        if (scene_id.empty()) {
            if (callback) callback(false, "Missing scene id in response");
            return;
        }

        // 2. Upload all unique local GLB files
        std::unordered_map<std::string, bool> uploaded;
        for (const auto& item : items) {
            if (item.local_glb_path.empty() || uploaded[item.local_glb_path]) continue;
            std::ifstream ifs(item.local_glb_path, std::ios::binary);
            if (!ifs) continue;
            std::vector<char> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            std::string fname = std::filesystem::path(item.local_glb_path).filename().string();

            const std::string boundary = "----InRealmBoundary7MA4YWxkTrZu0gW";
            std::string head = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + fname + "\"\r\nContent-Type: model/gltf-binary\r\n\r\n";
            std::string tail = "\r\n--" + boundary + "--\r\n";

            std::vector<uint8_t> mp_bytes;
            mp_bytes.reserve(head.size() + bytes.size() + tail.size());
            mp_bytes.insert(mp_bytes.end(), head.begin(), head.end());
            mp_bytes.insert(mp_bytes.end(), bytes.begin(), bytes.end());
            mp_bytes.insert(mp_bytes.end(), tail.begin(), tail.end());

            LLSD res_up = adapter->putAndSuspend(
                req,
                cloud_api_base + "/api/v1/scenes/" + scene_id + "/assets/assets/models/" + fname,
                LLSD(mp_bytes),
                options,
                makeHeaders("multipart/form-data; boundary=" + boundary)
            );
            LLCore::HttpStatus st_up = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(res_up);
            if (!st_up) {
                if (callback) callback(false, "Upload " + fname + " failed: " + st_up.toString());
                return;
            }
            uploaded[item.local_glb_path] = true;
        }

        // 3. POST /api/v1/scenes/{id}/revisions
        std::string manifest_str = buildManifestJson(scene_id, title);
        std::string rev_body = "{\"manifest\":" + manifest_str + "}";
        LLCore::BufferArray::ptr_t buf3(new LLCore::BufferArray());
        buf3->append(rev_body.data(), rev_body.size());
        LLSD res3 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes/" + scene_id + "/revisions", buf3, options, makeHeaders("application/json"));
        LLCore::HttpStatus st3 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(res3);
        if (!st3) {
            if (callback) callback(false, "Create revision failed: " + st3.toString());
            return;
        }

        // 4. Publish scene (PATCH via X-HTTP-Method-Override)
        std::string pub_body = "{\"status\":\"published\"}";
        LLCore::BufferArray::ptr_t buf4(new LLCore::BufferArray());
        buf4->append(pub_body.data(), pub_body.size());
        auto pub_headers = makeHeaders("application/json");
        pub_headers->append("X-HTTP-Method-Override", "PATCH");
        adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes/" + scene_id, buf4, options, pub_headers);

        if (callback) callback(true, "Saved & Published: " + scene_id);
    });
}

} // namespace hybridworld::inrealm
