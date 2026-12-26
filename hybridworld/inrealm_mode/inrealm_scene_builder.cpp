/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../indra/newview/llviewerprecompiledheaders.h"
#include "inrealm_scene_builder.h"
#include "../../indra/newview/llinrealmcreatorgate.h"
#include "inrealm_scene_pack_policy.h"
#include "inrealm_asset_limits_policy.h"
#include "inrealm_local_scene_pack.h"

#include "llcorehttputil.h"
#include "llcoros.h"
#include "../../indra/newview/llenvironment.h"
#include "llgl.h"
#include "llrender.h"

// Reuse Firestorm's single TinyGLTF implementation in llgltfloader.cpp.
// Defining TINYGLTF_IMPLEMENTATION here would create duplicate implementation symbols.
#include "tinygltf/tiny_gltf.h"

#include <boost/json.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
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

static bool validateLoadedGlbModel(const tinygltf::Model& model, std::size_t glb_size, std::string& out_error)
{
    std::uint64_t primitive_count = 0;
    std::uint64_t position_vertices = 0;
    for (const auto& mesh : model.meshes)
    {
        primitive_count += mesh.primitives.size();
        for (const auto& prim : mesh.primitives)
        {
            auto it = prim.attributes.find("POSITION");
            if (it != prim.attributes.end() && it->second >= 0 && it->second < static_cast<int>(model.accessors.size()))
            {
                position_vertices += model.accessors[it->second].count;
            }
        }
    }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> image_dims;
    image_dims.reserve(model.images.size());
    for (const auto& img : model.images)
    {
        if (img.width > 0 && img.height > 0)
        {
            image_dims.emplace_back(static_cast<std::uint32_t>(img.width), static_cast<std::uint32_t>(img.height));
        }
    }
    return hybridworld::inrealm::policy::validateGlbModelLimits(
        glb_size, model.nodes.size(), model.meshes.size(), primitive_count, position_vertices, image_dims, out_error);
}

// Single bounded local-GLB entry used by every local import path: reject
// oversized files before parsing, then enforce node/vertex/texture limits
// so a malformed or hostile GLB cannot exhaust memory or GPU texture budget.
static bool loadLocalGlbBounded(const std::string& file_path, tinygltf::Model& model, std::string& out_error)
{
    std::error_code fs_ec;
    const auto fs_size = std::filesystem::file_size(file_path, fs_ec);
    if (fs_ec)
    {
        out_error = "Local GLB rejected: cannot read file size (" + fs_ec.message() + ")";
        return false;
    }
    if (fs_size > static_cast<std::uintmax_t>(hybridworld::inrealm::policy::kMaxGlbBytes))
    {
        out_error = "Local GLB rejected: file exceeds 128 MiB limit";
        return false;
    }
    tinygltf::TinyGLTF loader;
    std::string err, warn;
    if (!loader.LoadBinaryFromFile(&model, &err, &warn, file_path))
    {
        out_error = "Failed to load GLB: " + err;
        return false;
    }
    if (!validateLoadedGlbModel(model, static_cast<std::size_t>(fs_size), out_error))
    {
        out_error = "Local GLB limits rejected: " + out_error;
        return false;
    }
    return true;
}

// CPU-side model bounds mirroring uploadPendingModelToGpu: node translation +
// glTF Y-up (x, y, z) -> SL Z-up (x, -z, y). Prefers the accessor min/max
// metadata and falls back to bounds-checked buffer reads. Returns false when
// the model has no usable POSITION data (caller uses the default box).
static bool computeModelBBoxFromCpu(const tinygltf::Model& model, float out_min[3], float out_max[3])
{
    bool has_any = false;
    bool any_primitive_processed = false;
    float bmin[3] = {1e9f, 1e9f, 1e9f};
    float bmax[3] = {-1e9f, -1e9f, -1e9f};

    auto include_local_box = [&](const float lmin[3], const float lmax[3], const float t[3]) {
        for (int cx = 0; cx < 2; ++cx)
        for (int cy = 0; cy < 2; ++cy)
        for (int cz = 0; cz < 2; ++cz)
        {
            const float wx = (cx ? lmax[0] : lmin[0]) + t[0];
            const float wy = (cy ? lmax[1] : lmin[1]) + t[1];
            const float wz = (cz ? lmax[2] : lmin[2]) + t[2];
            const float sx = wx;
            const float sy = -wz;
            const float sz = wy;
            if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sz)) continue;
            bmin[0] = std::min(bmin[0], sx); bmax[0] = std::max(bmax[0], sx);
            bmin[1] = std::min(bmin[1], sy); bmax[1] = std::max(bmax[1], sy);
            bmin[2] = std::min(bmin[2], sz); bmax[2] = std::max(bmax[2], sz);
            has_any = true;
        }
    };

    auto accumulate_mesh = [&](const tinygltf::Mesh& mesh, const float t[3]) {
        for (const auto& prim : mesh.primitives)
        {
            if (prim.mode != TINYGLTF_MODE_TRIANGLES && prim.mode != -1) continue;
            auto pos_it = prim.attributes.find("POSITION");
            if (pos_it == prim.attributes.end()) continue;
            const int acc_idx = pos_it->second;
            if (acc_idx < 0 || acc_idx >= static_cast<int>(model.accessors.size())) continue;
            const auto& acc = model.accessors[acc_idx];
            if (acc.count <= 0) continue;

            float lmin[3] = {0.0f, 0.0f, 0.0f};
            float lmax[3] = {0.0f, 0.0f, 0.0f};
            bool got = false;
            if (acc.minValues.size() >= 3 && acc.maxValues.size() >= 3)
            {
                for (int k = 0; k < 3; ++k)
                {
                    lmin[k] = static_cast<float>(acc.minValues[k]);
                    lmax[k] = static_cast<float>(acc.maxValues[k]);
                }
                got = std::isfinite(lmin[0]) && std::isfinite(lmin[1]) && std::isfinite(lmin[2])
                   && std::isfinite(lmax[0]) && std::isfinite(lmax[1]) && std::isfinite(lmax[2])
                   && lmax[0] >= lmin[0] && lmax[1] >= lmin[1] && lmax[2] >= lmin[2];
            }
            if (!got
                && acc.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT
                && acc.type == TINYGLTF_TYPE_VEC3
                && acc.bufferView >= 0 && acc.bufferView < static_cast<int>(model.bufferViews.size()))
            {
                const auto& bv = model.bufferViews[acc.bufferView];
                if (bv.buffer >= 0 && bv.buffer < static_cast<int>(model.buffers.size()))
                {
                    const auto& buf = model.buffers[bv.buffer];
                    const std::size_t stride = acc.ByteStride(bv) ? static_cast<std::size_t>(acc.ByteStride(bv)) : 12;
                    const std::size_t base = static_cast<std::size_t>(bv.byteOffset) + static_cast<std::size_t>(acc.byteOffset);
                    const std::size_t count = static_cast<std::size_t>(acc.count);
                    if (stride >= 12 && base <= buf.data.size()
                        && count <= (buf.data.size() - base) / stride
                        && (count - 1) * stride + base + 12 <= buf.data.size())
                    {
                        bool first = true;
                        for (std::size_t i = 0; i < count; ++i)
                        {
                            const float* v = reinterpret_cast<const float*>(buf.data.data() + base + i * stride);
                            if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
                            if (first)
                            {
                                lmin[0] = lmax[0] = v[0];
                                lmin[1] = lmax[1] = v[1];
                                lmin[2] = lmax[2] = v[2];
                                first = false;
                            }
                            else
                            {
                                for (int k = 0; k < 3; ++k)
                                {
                                    lmin[k] = std::min(lmin[k], v[k]);
                                    lmax[k] = std::max(lmax[k], v[k]);
                                }
                            }
                        }
                        got = !first;
                    }
                }
            }
            if (got)
            {
                any_primitive_processed = true;
                include_local_box(lmin, lmax, t);
            }
        }
    };

    for (const auto& node : model.nodes)
    {
        if (node.mesh < 0 || node.mesh >= static_cast<int>(model.meshes.size())) continue;
        float t[3] = {0.0f, 0.0f, 0.0f};
        if (node.translation.size() == 3)
        {
            t[0] = static_cast<float>(node.translation[0]);
            t[1] = static_cast<float>(node.translation[1]);
            t[2] = static_cast<float>(node.translation[2]);
        }
        accumulate_mesh(model.meshes[node.mesh], t);
    }
    if (!any_primitive_processed)
    {
        const float zero[3] = {0.0f, 0.0f, 0.0f};
        for (const auto& mesh : model.meshes)
        {
            accumulate_mesh(mesh, zero);
        }
    }
    if (!has_any)
    {
        out_min[0] = out_min[1] = out_min[2] = -0.5f;
        out_max[0] = out_max[1] = out_max[2] = 0.5f;
        return false;
    }
    for (int k = 0; k < 3; ++k)
    {
        out_min[k] = bmin[k];
        out_max[k] = bmax[k];
    }
    return true;
}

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
        if (!policy::validateDownloadSize(glb_bytes.size(), policy::kMaxGlbBytes, out_error))
        {
            out_error = "Cloud GLB rejected: " + out_error;
            return false;
        }
        tinygltf::TinyGLTF loader;
        tinygltf::Model model;
        std::string err, warn;
        if (!loader.LoadBinaryFromMemory(&model, &err, &warn, glb_bytes.data(), static_cast<unsigned int>(glb_bytes.size()))) {
            out_error = "GLB parse failed: " + err;
            return false;
        }
        if (!validateLoadedGlbModel(model, glb_bytes.size(), out_error))
        {
            out_error = "Cloud GLB limits rejected: " + out_error;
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
    tinygltf::Model model;
    if (!loadLocalGlbBounded(file_path, model, out_error)) {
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
    tinygltf::Model model;
    if (!loadLocalGlbBounded(file_path, model, out_error)) {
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

bool InRealmSceneBuilder::computeWorldBounds(std::array<float, 3>& out_min, std::array<float, 3>& out_max) const {
    std::vector<SceneBuilderItem> items;
    std::array<float, 3> anchor;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        items = items_;
        anchor = anchor_pos_;
    }
    if (items.empty()) return false;

    bool any = false;
    float wmin[3] = {1e9f, 1e9f, 1e9f};
    float wmax[3] = {-1e9f, -1e9f, -1e9f};

    auto& st = glbState();
    std::lock_guard<std::mutex> model_lock(st.model_mtx);
    for (const auto& item : items)
    {
        // Placeholder marker box (matches renderAll's placeholder bounds).
        float lmin[3] = {-0.5f, -0.5f, 0.0f};
        float lmax[3] = {0.5f, 0.5f, 1.0f};
        if (!item.model_key.empty())
        {
            auto git = st.gpu_models.find(item.model_key);
            if (git != st.gpu_models.end())
            {
                for (int k = 0; k < 3; ++k)
                {
                    lmin[k] = git->second.bbox_min[k];
                    lmax[k] = git->second.bbox_max[k];
                }
            }
            else
            {
                auto pit = st.pending_models.find(item.model_key);
                if (pit != st.pending_models.end())
                {
                    float pbmin[3];
                    float pbmax[3];
                    computeModelBBoxFromCpu(pit->second, pbmin, pbmax);
                    for (int k = 0; k < 3; ++k)
                    {
                        lmin[k] = pbmin[k];
                        lmax[k] = pbmax[k];
                    }
                }
            }
        }

        // Same transform convention as buildTransformMatrix: T * Rz(yaw) * S.
        const float yaw_rad = item.rotation_deg[2] * (3.1415926535f / 180.0f);
        const float cy = std::cos(yaw_rad);
        const float sy = std::sin(yaw_rad);
        for (int ix = 0; ix < 2; ++ix)
        for (int iy = 0; iy < 2; ++iy)
        for (int iz = 0; iz < 2; ++iz)
        {
            const float lx = (ix ? lmax[0] : lmin[0]) * item.scale[0];
            const float ly = (iy ? lmax[1] : lmin[1]) * item.scale[1];
            const float lz = (iz ? lmax[2] : lmin[2]) * item.scale[2];
            const float wx = anchor[0] + item.position[0] + cy * lx - sy * ly;
            const float wy = anchor[1] + item.position[1] + sy * lx + cy * ly;
            const float wz = anchor[2] + item.position[2] + lz;
            if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz)) continue;
            wmin[0] = std::min(wmin[0], wx); wmax[0] = std::max(wmax[0], wx);
            wmin[1] = std::min(wmin[1], wy); wmax[1] = std::max(wmax[1], wy);
            wmin[2] = std::min(wmin[2], wz); wmax[2] = std::max(wmax[2], wz);
            any = true;
        }
    }
    if (!any) return false;
    for (int k = 0; k < 3; ++k)
    {
        out_min[k] = wmin[k];
        out_max[k] = wmax[k];
    }
    return true;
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
    using namespace scene_pack;
    auto items = itemsSnapshot();
    std::string clean_title = truncateUtf8Codepoints(title, 160);
    if (isAllWhitespace(clean_title)) clean_title = "Untitled Scene";

    boost::json::object root;
    root["format"] = "inrealm-scene-pack";
    root["formatVersion"] = 1;

    boost::json::object sc;
    sc["id"] = scene_id.empty() ? "local_draft" : scene_id;
    sc["title"] = clean_title;
    root["scene"] = sc;

    boost::json::array models_arr;
    for (const auto& item : items) {
        std::string asset_path;
        if (!item.local_glb_path.empty()) {
            asset_path = modelAssetPathForLocalPath(item.local_glb_path);
        } else if (!item.cloud_asset_path.empty()) {
            asset_path = item.cloud_asset_path;
        } else {
            // Placeholders without a model asset are not valid Scene Pack models;
            // saveAndSubmitForReviewAsync rejects them before creating a scene.
            continue;
        }
        if (!isValidModelAssetPath(asset_path)) continue;

        std::string clean_name = truncateUtf8Codepoints(item.name.empty() ? item.id : item.name, 160);
        if (isAllWhitespace(clean_name)) clean_name = item.id;
        std::string model_id = item.id.empty() ? "obj" : item.id;

        boost::json::object m;
        m["id"] = model_id;
        m["name"] = clean_name;
        m["asset"] = asset_path;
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
    out_error.clear();
    if (!inrealm_gate::isCreatorModeActive())
    {
        out_error = "Full Mode is required to export a local scene layout.";
        return false;
    }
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

// SHA-256 hex digest of raw bytes (OpenSSL EVP), used to confirm uploaded GLB
// digests echoed by the backend before a revision is created.
static std::string sha256HexOfBytes(const std::vector<char>& data, bool& out_ok)
{
    out_ok = false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx)
    {
        return std::string();
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    const bool fine =
        EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1 &&
        (data.empty() || EVP_DigestUpdate(ctx, data.data(), data.size()) == 1) &&
        EVP_DigestFinal_ex(ctx, digest, &digest_len) == 1 &&
        digest_len == 32;
    EVP_MD_CTX_free(ctx);
    if (!fine)
    {
        return std::string();
    }
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (unsigned int i = 0; i < digest_len; ++i)
    {
        out.push_back(kHex[digest[i] >> 4]);
        out.push_back(kHex[digest[i] & 0x0F]);
    }
    out_ok = true;
    return out;
}

std::string InRealmSceneBuilder::localPackSceneIdForTitle(const std::string& title)
{
    std::string base;
    bool last_underscore = false;
    const size_t max_base = 64 - 6; // "local_" prefix
    for (unsigned char c : title)
    {
        char out = 0;
        if (c >= 'a' && c <= 'z') out = static_cast<char>(c);
        else if (c >= 'A' && c <= 'Z') out = static_cast<char>(c - 'A' + 'a');
        else if ((c >= '0' && c <= '9') || c == '_' || c == '-') out = static_cast<char>(c);
        else out = '_';
        if (out == '_')
        {
            if (base.empty() || last_underscore) continue;
            last_underscore = true;
        }
        else
        {
            last_underscore = false;
        }
        base.push_back(out);
        if (base.size() >= max_base) break;
    }
    while (!base.empty() && base.back() == '_') base.pop_back();
    if (base.empty()) base = "scene";
    return "local_" + base;
}

bool InRealmSceneBuilder::exportLocalPack(const std::string& title, const std::string& out_path, std::string& out_error) const
{
    using namespace scene_pack;
    out_error.clear();
    if (!inrealm_gate::isCreatorModeActive())
    {
        out_error = "Full Mode is required to export a local scene pack.";
        return false;
    }
    if (out_path.empty())
    {
        out_error = "export path is empty";
        return false;
    }
    auto items = itemsSnapshot();
    if (items.empty())
    {
        out_error = "Cannot export an empty scene. Add at least one GLB model first.";
        return false;
    }

    std::string clean_title = truncateUtf8Codepoints(title, 160);
    while (!clean_title.empty() && (clean_title.front() == ' ' || clean_title.front() == '\t')) clean_title.erase(clean_title.begin());
    while (!clean_title.empty() && (clean_title.back() == ' ' || clean_title.back() == '\t')) clean_title.pop_back();
    if (isAllWhitespace(clean_title)) clean_title = "Untitled Scene";
    const std::string scene_id = localPackSceneIdForTitle(clean_title);

    // Every item must have a readable local GLB; cloud-only or placeholder items
    // cannot be bundled into an offline pack.
    std::map<std::string, std::string> local_path_by_asset;
    for (const auto& item : items)
    {
        if (item.local_glb_path.empty())
        {
            if (item.cloud_asset_path.empty())
            {
                out_error = "Item " + item.id + " (" + item.kind + ") is a placeholder without a GLB asset and cannot be exported.";
            }
            else
            {
                out_error = "Item " + item.id + " only has cloud asset " + item.cloud_asset_path + " without a local GLB source; attach a local GLB before exporting.";
            }
            return false;
        }
        const std::string asset_rel = modelAssetPathForLocalPath(item.local_glb_path);
        if (!isValidModelAssetPath(asset_rel))
        {
            out_error = "Item " + item.id + " has an unsupported local GLB file name (cannot map to assets/models/*.glb).";
            return false;
        }
        if (!local_path_by_asset.count(asset_rel))
        {
            std::ifstream probe(item.local_glb_path, std::ios::binary);
            if (!probe.good())
            {
                out_error = "Local GLB file is not readable: " + item.local_glb_path;
                return false;
            }
            local_path_by_asset[asset_rel] = item.local_glb_path;
        }
    }

    const std::string manifest_json = buildManifestJson(scene_id, clean_title);
    std::vector<local_pack::LocalPackFile> files;
    files.reserve(local_path_by_asset.size());
    for (const auto& kv : local_path_by_asset)
    {
        std::ifstream ifs(kv.second, std::ios::binary);
        if (!ifs)
        {
            out_error = "Local GLB file is not readable: " + kv.second;
            return false;
        }
        local_pack::LocalPackFile f;
        f.path = kv.first;
        f.data.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
        if (!ifs.good() && !ifs.eof())
        {
            out_error = "Failed to read local GLB: " + kv.second;
            return false;
        }
        files.push_back(std::move(f));
    }
    return local_pack::writePackFile(out_path, manifest_json, files, out_error);
}

void InRealmSceneBuilder::saveAndSubmitForReviewAsync(
    const std::string& cloud_api_base,
    const std::string& api_key,
    const std::string& title,
    std::function<void(bool, const std::string&)> callback)
{
    using namespace scene_pack;
    auto fail_early = [&](const std::string& msg) {
        if (callback) callback(false, msg);
    };
    if (!inrealm_gate::isCreatorModeActive())
    {
        fail_early("Review submission requires Full Mode (Player Mode is read-only).");
        return;
    }
    const std::string api_base = normalizeApiBase(cloud_api_base);
    auto items = itemsSnapshot();

    // Cloud submit for review needs an explicit API base and a provisioned per-owner API key
    // (POST /api/v1/admin/owners). No shared/development key exists.
    if (api_base.empty()) {
        fail_early("Review submission failed: InRealmCloudApiBase is not configured.");
        return;
    }
    if (api_key.empty()) {
        fail_early("Review submission failed: InRealmOwnerApiKey is empty. Provision an owner credential (POST /api/v1/admin/owners) and paste the api_key into session setting InRealmOwnerApiKey.");
        return;
    }
    if (items.empty()) {
        fail_early("Review submission failed: cannot submit for review an empty scene. Add at least one GLB model first.");
        return;
    }

    // Validate all model sources locally before creating an orphan draft on the server.
    std::unordered_map<std::string, bool> local_paths;
    for (const auto& item : items) {
        if (!item.local_glb_path.empty()) {
            const std::string rel_check = modelAssetPathForLocalPath(item.local_glb_path);
            if (!isValidModelAssetPath(rel_check)) {
                fail_early("Review submission failed: item " + item.id + " has an unsupported local GLB file name (cannot map to assets/models/*.glb).");
                return;
            }
            if (!local_paths.count(item.local_glb_path)) {
                std::ifstream probe(item.local_glb_path, std::ios::binary);
                if (!probe.good()) {
                    fail_early("Review submission failed: local GLB file is not readable: " + item.local_glb_path);
                    return;
                }
                local_paths[item.local_glb_path] = true;
            }
        } else if (!item.cloud_asset_path.empty()) {
            fail_early("Review submission failed: item " + item.id + " uses cloud asset " + item.cloud_asset_path +
                       " without a local GLB source; attach a local GLB before submitting for review a new scene.");
            return;
        } else {
            fail_early("Review submission failed: placeholder item " + item.id + " (" + item.kind + ") has no GLB asset and cannot be submitted for review to Scene Pack v1.");
            return;
        }
    }

    std::string clean_title = truncateUtf8Codepoints(title, 160);
    while (!clean_title.empty() && (clean_title.front() == ' ' || clean_title.front() == '\t')) clean_title.erase(clean_title.begin());
    while (!clean_title.empty() && (clean_title.back() == ' ' || clean_title.back() == '\t')) clean_title.pop_back();
    if (isAllWhitespace(clean_title)) clean_title = "Untitled Scene";
    const size_t expected_model_count = items.size();

    LLCoros::instance().launch("InRealmSaveAsSceneCoro",
        [api_base, api_key, clean_title, local_paths, expected_model_count, callback]() {
        LLCoreHttpUtil::HttpCoroutineAdapter::ptr_t adapter =
            std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>("InRealmSceneBuilderSave", LLCore::HttpRequest::DEFAULT_POLICY_ID);

        auto makeHeaders = [&](const std::string& ct) {
            LLCore::HttpHeaders::ptr_t h = std::make_shared<LLCore::HttpHeaders>();
            h->append("Content-Type", ct);
            h->append("Accept", "application/json");
            h->append("X-API-Key", api_key);
            return h;
        };
        auto makeOptions = []() {
            LLCore::HttpOptions::ptr_t opt = std::make_shared<LLCore::HttpOptions>();
            opt->setFollowRedirects(false);
            opt->setTimeout(120);
            opt->setTransferTimeout(180);
            return opt;
        };
        auto rawBodyString = [](const LLSD& res) -> std::string {
            const std::string rk = LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_RAW;
            if (!res.isMap() || !res.has(rk) || !res[rk].isBinary()) return "";
            const LLSD::Binary& bin = res[rk].asBinary();
            return std::string(reinterpret_cast<const char*>(bin.data()), bin.size());
        };
        auto extractErrorDetail = [&](const std::string& body) -> std::string {
            std::string trimmed = body;
            while (!trimmed.empty() && (trimmed.back() == '\n' || trimmed.back() == '\r' || trimmed.back() == ' ')) trimmed.pop_back();
            if (trimmed.empty()) return "";
            try {
                boost::json::value v = boost::json::parse(trimmed);
                if (v.is_object()) {
                    const boost::json::object& o = v.as_object();
                    if (const auto* d = o.if_contains("detail")) {
                        if (d->is_string()) {
                            auto s = d->as_string();
                            return std::string(s.c_str(), s.size());
                        }
                        return boost::json::serialize(*d);
                    }
                }
            } catch (...) {}
            if (trimmed.size() > 300) trimmed = trimmed.substr(0, 300) + "...";
            return trimmed;
        };
        auto describeHttpFailure = [&](const LLSD& res) -> std::string {
            const std::string hk = LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS;
            std::string status_text = "no HTTP status";
            if (res.isMap() && res.has(hk) && res[hk].isMap()) {
                LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(res[hk]);
                status_text = st.toString();
            }
            std::string body;
            if (res.isMap() && res.has(hk) && res[hk].isMap() && res[hk].has("error_body")) {
                body = res[hk]["error_body"].asString();
            }
            if (body.empty()) body = rawBodyString(res);
            const std::string detail = extractErrorDetail(body);
            return detail.empty() ? status_text : (status_text + ": " + detail);
        };
        auto httpOk = [](const LLSD& res) -> bool {
            const std::string hk = LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS;
            if (!res.isMap() || !res.has(hk) || !res[hk].isMap()) return false;
            LLCore::HttpStatus st = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(res[hk]);
            if (!st) return false;
            return res[hk].has(LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_SUCCESS) &&
                   res[hk][LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS_SUCCESS].asBoolean();
        };
        auto toBuffer = [](const std::string& text) {
            LLCore::BufferArray::ptr_t buf(new LLCore::BufferArray());
            if (!text.empty()) buf->append(text.data(), text.size());
            return buf;
        };
        auto parseObject = [](const std::string& body, boost::json::object& out) -> bool {
            try {
                boost::json::value v = boost::json::parse(body);
                if (!v.is_object()) return false;
                out = v.as_object();
                return true;
            } catch (...) {
                return false;
            }
        };
        auto jstr = [](const boost::json::object& o, const char* key) -> std::string {
            const auto* v = o.if_contains(key);
            if (!v || !v->is_string()) return std::string();
            auto s = v->as_string();
            return std::string(s.c_str(), s.size());
        };
        auto jint = [](const boost::json::object& o, const char* key, long long def) -> long long {
            const auto* v = o.if_contains(key);
            if (!v) return def;
            if (v->is_int64()) return v->as_int64();
            if (v->is_uint64()) return static_cast<long long>(v->as_uint64());
            return def;
        };
        auto failStep = [&](const std::string& label, const LLSD& res) {
            if (callback) callback(false, label + " failed: " + describeHttpFailure(res));
        };
        auto failMsg = [&](const std::string& msg) {
            if (callback) callback(false, msg);
        };

        // 1. POST /api/v1/scenes — create the draft (provisioned Owner API key required).
        boost::json::object create_body;
        create_body["title"] = clean_title;
        create_body["visibility"] = "unlisted";
        LLSD res1 = adapter->postRawAndSuspend(
            std::make_shared<LLCore::HttpRequest>(),
            api_base + "/api/v1/scenes",
            toBuffer(boost::json::serialize(create_body)),
            makeOptions(),
            makeHeaders("application/json"));
        if (!httpOk(res1)) {
            failStep("Create scene", res1);
            return;
        }
        std::string scene_id;
        {
            boost::json::object o1;
            if (parseObject(rawBodyString(res1), o1)) scene_id = jstr(o1, "id");
        }
        if (scene_id.empty()) {
            failMsg("Create scene failed: response did not contain a valid scene id (" + extractErrorDetail(rawBodyString(res1)) + ")");
            return;
        }

        // 2. Real HTTP PATCH /api/v1/scenes/{id} — sync scene metadata (title / visibility).
        //    Uses requestPatch with a verbatim JSON body (no method-override headers).
        boost::json::object patch_body;
        patch_body["title"] = clean_title;
        patch_body["visibility"] = "unlisted";
        LLSD res_patch = adapter->patchRawAndSuspend(
            std::make_shared<LLCore::HttpRequest>(),
            api_base + "/api/v1/scenes/" + scene_id,
            toBuffer(boost::json::serialize(patch_body)),
            makeOptions(),
            makeHeaders("application/json"));
        if (!httpOk(res_patch)) {
            failStep("Update scene metadata (PATCH)", res_patch);
            return;
        }
        {
            boost::json::object op;
            if (!parseObject(rawBodyString(res_patch), op) || jstr(op, "id") != scene_id || jstr(op, "title") != clean_title) {
                failMsg("Update scene metadata (PATCH) failed: server did not confirm id/title for " + scene_id);
                return;
            }
        }

        // 3. Upload each unique local GLB via raw multipart POST and confirm the server digest.
        for (const auto& kv : local_paths) {
            const std::string& local_path = kv.first;
            const std::string asset_rel = modelAssetPathForLocalPath(local_path);
            const std::string fname = safeModelFileName(local_path);

            std::ifstream ifs(local_path, std::ios::binary);
            if (!ifs) {
                failMsg("Upload " + fname + " failed: local GLB file became unreadable during upload (" + local_path + ")");
                return;
            }
            std::vector<char> bytes((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
            bool hash_ok = false;
            const std::string local_sha256 = sha256HexOfBytes(bytes, hash_ok);
            if (!hash_ok) {
                failMsg("Upload " + fname + " failed: could not compute local SHA-256 digest.");
                return;
            }

            const std::string boundary = "----InRealmBoundary7MA4YWxkTrZu0gW";
            const std::string head = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + fname + "\"\r\nContent-Type: model/gltf-binary\r\n\r\n";
            const std::string tail = "\r\n--" + boundary + "--\r\n";

            LLCore::BufferArray::ptr_t mp(new LLCore::BufferArray());
            mp->append(head.data(), head.size());
            if (!bytes.empty()) mp->append(bytes.data(), bytes.size());
            mp->append(tail.data(), tail.size());

            LLSD res_up = adapter->postRawAndSuspend(
                std::make_shared<LLCore::HttpRequest>(),
                api_base + "/api/v1/scenes/" + scene_id + "/assets/" + asset_rel,
                mp,
                makeOptions(),
                makeHeaders("multipart/form-data; boundary=" + boundary));
            if (!httpOk(res_up)) {
                failStep("Upload " + fname, res_up);
                return;
            }
            {
                boost::json::object ou;
                const bool parsed_ok = parseObject(rawBodyString(res_up), ou);
                const std::string server_sha = parsed_ok ? jstr(ou, "sha256") : std::string();
                const std::string server_path = parsed_ok ? jstr(ou, "asset_path") : std::string();
                if (!parsed_ok || server_sha.empty() || server_path != asset_rel) {
                    failMsg("Upload " + fname + " failed: server response is missing asset confirmation.");
                    return;
                }
                if (server_sha != local_sha256) {
                    failMsg("Upload " + fname + " failed: SHA-256 mismatch (local " + local_sha256.substr(0, 12) +
                            "..., server " + server_sha.substr(0, 12) + "...).");
                    return;
                }
            }
        }

        // 4. POST /api/v1/scenes/{id}/revisions with the schema-clean manifest.
        const std::string manifest_str = buildManifestJson(scene_id, clean_title);
        boost::json::value manifest_val;
        try {
            manifest_val = boost::json::parse(manifest_str);
        } catch (const std::exception& e) {
            failMsg(std::string("Create scene revision failed: internal manifest JSON error: ") + e.what());
            return;
        }
        if (!manifest_val.is_object()) {
            failMsg("Create scene revision failed: internal manifest JSON is not an object.");
            return;
        }
        boost::json::object rev_obj;
        rev_obj["manifest"] = std::move(manifest_val);
        LLSD res3 = adapter->postRawAndSuspend(
            std::make_shared<LLCore::HttpRequest>(),
            api_base + "/api/v1/scenes/" + scene_id + "/revisions",
            toBuffer(boost::json::serialize(rev_obj)),
            makeOptions(),
            makeHeaders("application/json"));
        if (!httpOk(res3)) {
            failStep("Create scene revision", res3);
            return;
        }
        long long revision_number = 0;
        {
            boost::json::object orv;
            if (parseObject(rawBodyString(res3), orv)) {
                revision_number = jint(orv, "revision_number", 0);
                const std::string rev_scene = jstr(orv, "scene_id");
                if (!rev_scene.empty() && rev_scene != scene_id) {
                    failMsg("Create scene revision failed: response belongs to scene " + rev_scene + ", expected " + scene_id);
                    return;
                }
            }
        }
        if (revision_number < 1) {
            failMsg("Create scene revision failed: response did not contain a valid revision_number.");
            return;
        }

        // 5. Submit for review the saved revision: explicit POST action route (no PATCH override).
        LLSD res4 = adapter->postRawAndSuspend(
            std::make_shared<LLCore::HttpRequest>(),
            api_base + "/api/v1/scenes/" + scene_id + "/submit-review",
            toBuffer("{}"),
            makeOptions(),
            makeHeaders("application/json"));
        if (!httpOk(res4)) {
            failStep("Submit for review scene", res4);
            return;
        }
        {
            boost::json::object opub;
            if (!parseObject(rawBodyString(res4), opub)) {
                failMsg("Submit for review scene failed: response was not a JSON scene object.");
                return;
            }
            const std::string st = jstr(opub, "status");
            const long long cur_rev = jint(opub, "current_revision", -1);
            if (st != "pending_review" || cur_rev != revision_number || jstr(opub, "id") != scene_id) {
                failMsg("Submit for review scene failed: server replied status='" + st + "', current_revision=" +
                        std::to_string(cur_rev) + " (expected status='pending_review', current_revision=" +
                        std::to_string(revision_number) + ").");
                return;
            }
        }

        // 6. Confirm the server actually persisted the pending-review state: GET the scene.
        LLSD res_get = adapter->getRawAndSuspend(
            std::make_shared<LLCore::HttpRequest>(),
            api_base + "/api/v1/scenes/" + scene_id,
            makeOptions(),
            makeHeaders("application/json"));
        if (!httpOk(res_get)) {
            failStep("Verify saved scene (GET)", res_get);
            return;
        }
        {
            boost::json::object og;
            if (!parseObject(rawBodyString(res_get), og)) {
                failMsg("Verify saved scene failed: GET response was not a JSON scene object.");
                return;
            }
            const std::string st = jstr(og, "status");
            const long long cur_rev = jint(og, "current_revision", -1);
            const std::string saved_title = jstr(og, "title");
            if (jstr(og, "id") != scene_id || st != "pending_review" || cur_rev != revision_number) {
                failMsg("Verify saved scene failed: server reports status='" + st + "', current_revision=" +
                        std::to_string(cur_rev) + " (expected pending_review / " + std::to_string(revision_number) + ").");
                return;
            }
            if (saved_title != clean_title) {
                failMsg("Verify saved scene failed: server title '" + saved_title + "' does not match '" + clean_title + "'.");
                return;
            }
        }

        // 7. Confirm the submitted revision content is persisted: GET the revision and
        //    compare its manifest model count with what this scene contains.
        LLSD res_rev = adapter->getRawAndSuspend(
            std::make_shared<LLCore::HttpRequest>(),
            api_base + "/api/v1/scenes/" + scene_id + "/revisions/" + std::to_string(revision_number),
            makeOptions(),
            makeHeaders("application/json"));
        if (!httpOk(res_rev)) {
            failStep("Verify saved revision (GET)", res_rev);
            return;
        }
        {
            boost::json::object orv;
            if (!parseObject(rawBodyString(res_rev), orv)) {
                failMsg("Verify saved revision failed: GET response was not a JSON revision object.");
                return;
            }
            if (jint(orv, "revision_number", -1) != revision_number || jstr(orv, "scene_id") != scene_id) {
                failMsg("Verify saved revision failed: server returned a different revision/scene.");
                return;
            }
            size_t server_models = 0;
            bool manifest_ok = false;
            const auto* mv = orv.if_contains("manifest");
            if (mv && mv->is_object()) {
                const boost::json::object& mo = mv->as_object();
                const std::string fmt = jstr(mo, "format");
                const long long ver = jint(mo, "formatVersion", 0);
                const auto* cv = mo.if_contains("content");
                const auto* models_v = (cv && cv->is_object()) ? cv->as_object().if_contains("models") : nullptr;
                if (fmt == "inrealm-scene-pack" && ver == 1 && models_v && models_v->is_array()) {
                    server_models = models_v->as_array().size();
                    manifest_ok = true;
                }
            }
            if (!manifest_ok || server_models != expected_model_count) {
                failMsg("Verify saved revision failed: server manifest does not match (models=" +
                        std::to_string(server_models) + ", expected " + std::to_string(expected_model_count) + ").");
                return;
            }
        }

        if (callback) {
            callback(true, "Submitted for InRealm admin review: " + scene_id + " (revision " + std::to_string(revision_number) +
                           ", " + std::to_string(expected_model_count) + " model" +
                           (expected_model_count == 1 ? "" : "s") + " verified on server; not live until an InRealm admin approves it)");
        }
    });
}

} // namespace hybridworld::inrealm
