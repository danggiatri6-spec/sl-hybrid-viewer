#include "llviewerprecompiledheaders.h"
#include "inrealm_scene_builder.h"
#include "inrealm_water_renderer.h"

#include "llcorehttputil.h"
#include "llcoros.h"
#include "llenvironment.h"
#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llviewertexture.h"

#define TINYGLTF_IMPLEMENTATION
#define TINYGLTF_NO_STB_IMAGE_WRITE
#include "tiny_gltf.h"

#include <boost/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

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
    std::mutex pending_mtx;
    std::unordered_map<std::string, tinygltf::Model> pending_models;
    std::unordered_map<std::string, GlbModelGpu> gpu_models;
};

GlbRenderState& glbState() {
    static GlbRenderState st;
    return st;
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
out vec3 v_world_pos;

void main() {
    v_nor = normalize(mat3(u_model) * a_nor);
    v_uv = a_uv;
    v_world_pos = (u_model * vec4(a_pos, 1.0)).xyz;
    gl_Position = u_mvp * vec4(a_pos, 1.0);
}
)GLSL";

const char* kGlbFS = R"GLSL(
#version 330 core
in vec3 v_nor;
in vec2 v_uv;
in vec3 v_world_pos;

uniform vec4 u_base_color;
uniform int u_has_tex;
uniform sampler2D u_tex;
uniform vec3 u_sun_dir;

out vec4 FragColor;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

void main() {
    vec4 col = u_base_color;
    if (u_has_tex != 0) {
        col *= texture(u_tex, v_uv);
    }
    // High-frequency world-space micro-detail so large terrains stay crisp up close
    float d1 = vnoise(v_world_pos.xy * 1.35) - 0.5;
    float d2 = vnoise(v_world_pos.xy * 5.80) - 0.5;
    float detail = d1 * 0.10 + d2 * 0.06;
    vec3 n = normalize(v_nor + vec3(d1 * 0.08, d2 * 0.08, 0.0));
    float ndl = max(dot(n, normalize(u_sun_dir)), 0.0);
    // Balanced lighting so pre-baked Cycles shadows & AO remain rich without crushing
    vec3 lit = col.rgb * (0.68 + 0.38 * ndl) * (1.0 + detail);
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
    GlbModelGpu gpu;
    gpu.bbox_min[0] = gpu.bbox_min[1] = gpu.bbox_min[2] = 1e9f;
    gpu.bbox_max[0] = gpu.bbox_max[1] = gpu.bbox_max[2] = -1e9f;

    GLint prev_vao = 0, prev_array_buf = 0, prev_elem_buf = 0, prev_active = 0, prev_tex = 0, prev_unpack = 4;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prev_unpack);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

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

    // Batch primitives by (tex_id, base_color) so instanced GLBs (e.g. 500+ trees) render in ~3 draw calls instead of 1000+
    struct BatchedBucket {
        GLuint tex_id = 0;
        float base_color[4] = {0.8f, 0.8f, 0.8f, 1.0f};
        std::vector<GlbVertex> verts;
        std::vector<uint32_t> indices;
    };
    std::vector<BatchedBucket> buckets;
    auto findOrCreateBucket = [&](GLuint tex_id, const float bc[4]) -> BatchedBucket& {
        for (auto& b : buckets) {
            if (b.tex_id == tex_id &&
                std::abs(b.base_color[0] - bc[0]) < 1e-3f &&
                std::abs(b.base_color[1] - bc[1]) < 1e-3f &&
                std::abs(b.base_color[2] - bc[2]) < 1e-3f &&
                std::abs(b.base_color[3] - bc[3]) < 1e-3f) {
                return b;
            }
        }
        BatchedBucket nb;
        nb.tex_id = tex_id;
        for (int c = 0; c < 4; ++c) nb.base_color[c] = bc[c];
        buckets.push_back(std::move(nb));
        return buckets.back();
    };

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

            float bc[4] = {0.8f, 0.8f, 0.8f, 1.0f};
            GLuint tex_id = 0;
            if (prim.material >= 0 && prim.material < static_cast<int>(model.materials.size())) {
                const auto& m = model.materials[prim.material];
                const auto& bcf = m.pbrMetallicRoughness.baseColorFactor;
                if (bcf.size() == 4) {
                    for (int c = 0; c < 4; ++c) bc[c] = static_cast<float>(bcf[c]);
                }
                int t_idx = m.pbrMetallicRoughness.baseColorTexture.index;
                if (t_idx >= 0 && t_idx < static_cast<int>(tex_ids.size())) {
                    tex_id = tex_ids[t_idx];
                }
            }

            BatchedBucket& bucket = findOrCreateBucket(tex_id, bc);
            uint32_t base_vtx = static_cast<uint32_t>(bucket.verts.size());
            bucket.verts.resize(base_vtx + pos_acc.count);

            for (size_t i = 0; i < pos_acc.count; ++i) {
                const float* p = reinterpret_cast<const float*>(pos_ptr + i * pos_stride);
                float wx = node_mat[0] * p[0] + node_mat[4] * p[1] + node_mat[8] * p[2] + node_mat[12];
                float wy = node_mat[1] * p[0] + node_mat[5] * p[1] + node_mat[9] * p[2] + node_mat[13];
                float wz = node_mat[2] * p[0] + node_mat[6] * p[1] + node_mat[10] * p[2] + node_mat[14];
                float sx = wx;
                float sy = -wz;
                float sz = wy;

                GlbVertex& v = bucket.verts[base_vtx + i];
                v.pos[0] = sx;
                v.pos[1] = sy;
                v.pos[2] = sz;
                gpu.bbox_min[0] = std::min(gpu.bbox_min[0], sx);
                gpu.bbox_min[1] = std::min(gpu.bbox_min[1], sy);
                gpu.bbox_min[2] = std::min(gpu.bbox_min[2], sz);
                gpu.bbox_max[0] = std::max(gpu.bbox_max[0], sx);
                gpu.bbox_max[1] = std::max(gpu.bbox_max[1], sy);
                gpu.bbox_max[2] = std::max(gpu.bbox_max[2], sz);

                if (nor_ptr) {
                    const float* n = reinterpret_cast<const float*>(nor_ptr + i * nor_stride);
                    float nwx = node_mat[0] * n[0] + node_mat[4] * n[1] + node_mat[8] * n[2];
                    float nwy = node_mat[1] * n[0] + node_mat[5] * n[1] + node_mat[9] * n[2];
                    float nwz = node_mat[2] * n[0] + node_mat[6] * n[1] + node_mat[10] * n[2];
                    float len = std::sqrt(nwx * nwx + nwy * nwy + nwz * nwz);
                    if (len > 1e-5f) { nwx /= len; nwy /= len; nwz /= len; }
                    v.nor[0] = nwx;
                    v.nor[1] = -nwz;
                    v.nor[2] = nwy;
                } else {
                    v.nor[0] = 0.0f;
                    v.nor[1] = 0.0f;
                    v.nor[2] = 1.0f;
                }

                if (uv_ptr) {
                    const float* u = reinterpret_cast<const float*>(uv_ptr + i * uv_stride);
                    v.uv[0] = u[0];
                    v.uv[1] = u[1];
                } else {
                    v.uv[0] = 0.0f;
                    v.uv[1] = 0.0f;
                }
            }

            if (prim.indices >= 0) {
                const auto& acc = model.accessors[prim.indices];
                const auto& bv = model.bufferViews[acc.bufferView];
                const uint8_t* ptr = model.buffers[bv.buffer].data.data() + bv.byteOffset + acc.byteOffset;
                size_t old_sz = bucket.indices.size();
                bucket.indices.resize(old_sz + acc.count);
                for (size_t i = 0; i < acc.count; ++i) {
                    uint32_t idx_val = 0;
                    if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) {
                        idx_val = reinterpret_cast<const uint32_t*>(ptr)[i];
                    } else if (acc.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
                        idx_val = reinterpret_cast<const uint16_t*>(ptr)[i];
                    } else {
                        idx_val = ptr[i];
                    }
                    bucket.indices[old_sz + i] = base_vtx + idx_val;
                }
            } else {
                size_t old_sz = bucket.indices.size();
                bucket.indices.resize(old_sz + pos_acc.count);
                for (size_t i = 0; i < pos_acc.count; ++i) {
                    bucket.indices[old_sz + i] = base_vtx + static_cast<uint32_t>(i);
                }
            }
        }
    };

    auto buildNodeMatrix = [](const tinygltf::Node& node, float out[16]) {
        if (node.matrix.size() == 16) {
            for (int i = 0; i < 16; ++i) out[i] = static_cast<float>(node.matrix[i]);
            return;
        }
        float sx = (node.scale.size() == 3) ? static_cast<float>(node.scale[0]) : 1.0f;
        float sy = (node.scale.size() == 3) ? static_cast<float>(node.scale[1]) : 1.0f;
        float sz = (node.scale.size() == 3) ? static_cast<float>(node.scale[2]) : 1.0f;
        float qx = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[0]) : 0.0f;
        float qy = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[1]) : 0.0f;
        float qz = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[2]) : 0.0f;
        float qw = (node.rotation.size() == 4) ? static_cast<float>(node.rotation[3]) : 1.0f;
        float tx = (node.translation.size() == 3) ? static_cast<float>(node.translation[0]) : 0.0f;
        float ty = (node.translation.size() == 3) ? static_cast<float>(node.translation[1]) : 0.0f;
        float tz = (node.translation.size() == 3) ? static_cast<float>(node.translation[2]) : 0.0f;

        std::memset(out, 0, sizeof(float) * 16);
        out[0] = (1.0f - 2.0f * (qy * qy + qz * qz)) * sx;
        out[1] = (2.0f * (qx * qy + qz * qw)) * sx;
        out[2] = (2.0f * (qx * qz - qy * qw)) * sx;
        out[4] = (2.0f * (qx * qy - qz * qw)) * sy;
        out[5] = (1.0f - 2.0f * (qx * qx + qz * qz)) * sy;
        out[6] = (2.0f * (qy * qz + qx * qw)) * sy;
        out[8] = (2.0f * (qx * qz + qy * qw)) * sz;
        out[9] = (2.0f * (qy * qz - qx * qw)) * sz;
        out[10] = (1.0f - 2.0f * (qx * qx + qy * qy)) * sz;
        out[12] = tx;
        out[13] = ty;
        out[14] = tz;
        out[15] = 1.0f;
    };

    float identity[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    for (const auto& node : model.nodes) {
        if (node.mesh >= 0 && node.mesh < static_cast<int>(model.meshes.size())) {
            float node_mat[16];
            buildNodeMatrix(node, node_mat);
            processMesh(model.meshes[node.mesh], node_mat);
        }
    }
    if (buckets.empty()) {
        for (const auto& mesh : model.meshes) {
            processMesh(mesh, identity);
        }
    }

    for (const auto& b : buckets) {
        if (b.verts.empty() || b.indices.empty()) continue;
        GlbPrimitiveGpu gp;
        gp.tex_id = b.tex_id;
        for (int c = 0; c < 4; ++c) gp.base_color[c] = b.base_color[c];
        glGenVertexArrays(1, &gp.vao);
        glGenBuffers(1, &gp.vbo);
        glGenBuffers(1, &gp.ebo);
        glBindVertexArray(gp.vao);
        glBindBuffer(GL_ARRAY_BUFFER, gp.vbo);
        glBufferData(GL_ARRAY_BUFFER, b.verts.size() * sizeof(GlbVertex), b.verts.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gp.ebo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, b.indices.size() * sizeof(uint32_t), b.indices.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, pos));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, nor));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlbVertex), (void*)offsetof(GlbVertex, uv));
        gp.index_count = static_cast<GLsizei>(b.indices.size());
        gpu.primitives.push_back(gp);
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, prev_unpack);
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
    glActiveTexture(static_cast<GLenum>(prev_active));
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));

    if (gpu.bbox_min[0] > gpu.bbox_max[0]) {
        gpu.bbox_min[0] = gpu.bbox_min[1] = gpu.bbox_min[2] = -0.5f;
        gpu.bbox_max[0] = gpu.bbox_max[1] = gpu.bbox_max[2] = 0.5f;
    }
    st.gpu_models[key] = std::move(gpu);
}

} // namespace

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
    tinygltf::TinyGLTF loader;
    tinygltf::Model model;
    std::string err, warn;
    if (!loader.LoadBinaryFromMemory(&model, &err, &warn, glb_bytes.data(), static_cast<unsigned int>(glb_bytes.size()))) {
        out_error = "GLB parse failed: " + err;
        return false;
    }

    const std::string key = "cloud:" + id + ":" + cloud_asset_path;
    {
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_models[key] = std::move(model);
    }

    float yaw_rad = std::atan2(
        2.0f * (quat_xyzw[3] * quat_xyzw[2] + quat_xyzw[0] * quat_xyzw[1]),
        1.0f - 2.0f * (quat_xyzw[1] * quat_xyzw[1] + quat_xyzw[2] * quat_xyzw[2])
    );

    std::lock_guard<std::mutex> lk(mtx_);
    items_.erase(
        std::remove_if(items_.begin(), items_.end(), [&](const SceneBuilderItem& existing) {
            return existing.id == id && !existing.cloud_asset_path.empty() && existing.local_glb_path.empty();
        }),
        items_.end()
    );
    SceneBuilderItem item;
    item.id = id;
    item.name = name.empty() ? id : name;
    item.kind = "glb";
    item.cloud_asset_path = cloud_asset_path;
    item.position = pos;
    item.rotation_deg = {0.0f, 0.0f, yaw_rad * (180.0f / 3.1415926535f)};
    item.scale = scl;
    item.model_key = key;
    items_.push_back(std::move(item));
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
    if (items_.empty()) {
        setGlbHeightmapForWater(0, 0.0f, 0.0f, 1.0f);
    }
}

void InRealmSceneBuilder::setCurrentCloudScene(const std::string& scene_id, const std::string& water_asset_path) {
    std::lock_guard<std::mutex> lk(mtx_);
    current_scene_id_ = scene_id;
    current_water_path_ = water_asset_path;
}

std::string InRealmSceneBuilder::currentCloudSceneId() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return current_scene_id_;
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
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_models[key] = std::move(model);
    }

    std::lock_guard<std::mutex> lk(mtx_);
    SceneBuilderItem item;
    item.id = "obj_" + std::to_string(next_id_++);
    item.name = std::filesystem::path(file_path).stem().string();
    item.kind = "glb";
    item.local_glb_path = file_path;
    const float dx = world_pos[0] - anchor_pos_[0];
    const float dy = world_pos[1] - anchor_pos_[1];
    const float dz = world_pos[2] - anchor_pos_[2];
    const float c = std::cos(-world_yaw_rad_);
    const float s = std::sin(-world_yaw_rad_);
    item.position = {dx * c - dy * s, dx * s + dy * c, dz};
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
    {
        auto& st = glbState();
        std::lock_guard<std::mutex> plk(st.pending_mtx);
        st.pending_models[key] = std::move(model);
    }

    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        out_error = "No item selected";
        return false;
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

} // namespace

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
    const std::string prefix = src.kind.empty() ? "obj" : src.kind;
    copy.id = prefix + "_" + std::to_string(next_id_++);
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
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        return siblings;
    }
    const std::string key = siblingGroupKey(items_[selected_index_]);
    for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
        if (siblingGroupKey(items_[i]) == key) {
            siblings.push_back(i);
        }
    }
    return siblings;
}

bool InRealmSceneBuilder::isSelectedCopyable() const {
    std::lock_guard<std::mutex> lk(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        return false;
    }
    return items_[selected_index_].allow_copy;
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
    const float dx = world_pos[0] - anchor_pos_[0];
    const float dy = world_pos[1] - anchor_pos_[1];
    const float dz = world_pos[2] - anchor_pos_[2];
    const float c = std::cos(-world_yaw_rad_);
    const float s = std::sin(-world_yaw_rad_);
    items_[selected_index_].position = {dx * c - dy * s, dx * s + dy * c, dz};
}

void InRealmSceneBuilder::setWorldYawRad(float yaw_rad) {
    std::lock_guard<std::mutex> lk(mtx_);
    world_yaw_rad_ = yaw_rad;
}

float InRealmSceneBuilder::worldYawRad() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return world_yaw_rad_;
}

void InRealmSceneBuilder::moveSceneAnchor(float dx, float dy, float dz) {
    std::lock_guard<std::mutex> lk(mtx_);
    anchor_pos_[0] += dx;
    anchor_pos_[1] += dy;
    anchor_pos_[2] += dz;
}

void InRealmSceneBuilder::rotateSceneYaw(float delta_deg) {
    std::lock_guard<std::mutex> lk(mtx_);
    world_yaw_rad_ += delta_deg * (3.14159265358979323846f / 180.0f);
}

std::vector<SceneBuilderItem> InRealmSceneBuilder::itemsSnapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return items_;
}

struct GlbHeightmapState {
    static constexpr int kSize = 1024;
    static constexpr float kHalfExtent = 256.0f; // 512m x 512m coverage (0.5m/texel)
    GLuint fbo = 0;
    GLuint height_tex = 0;
    GLuint depth_rb = 0;
    GLuint prog = 0;
    GLint u_model = -1;
    GLint u_bounds = -1;
    GLint u_z_range = -1;
    bool attempted = false;
    uint64_t baked_hash = 0;
};

GlbHeightmapState& glbHeightmapState() {
    static GlbHeightmapState hm;
    return hm;
}

const char* kGlbHeightVS = R"GLSL(
#version 330 core
layout(location = 0) in vec3 a_pos;
uniform mat4 u_model;
uniform vec3 u_bounds;  // xy = center_xy, z = half_extent
uniform vec2 u_z_range; // x = z_bot, y = z_top
out float v_world_z;
void main() {
    vec4 wp = u_model * vec4(a_pos, 1.0);
    v_world_z = wp.z;
    vec2 ndc_xy = (wp.xy - u_bounds.xy) / max(u_bounds.z, 1.0);
    // Higher world Z -> smaller depth so GL_LESS keeps the top-most GLB surface
    float t = clamp((u_z_range.y - wp.z) / max(u_z_range.y - u_z_range.x, 1.0), 0.0, 1.0);
    float ndc_z = t * 2.0 - 1.0;
    gl_Position = vec4(ndc_xy, ndc_z, 1.0);
}
)GLSL";

const char* kGlbHeightFS = R"GLSL(
#version 330 core
in float v_world_z;
out float frag_height;
void main() {
    frag_height = v_world_z;
}
)GLSL";

bool ensureGlbHeightmapResources() {
    auto& hm = glbHeightmapState();
    if (hm.prog && hm.fbo && hm.height_tex) return true;
    if (hm.attempted) return false;
    hm.attempted = true;

    GLuint vs = compileStage(GL_VERTEX_SHADER, kGlbHeightVS);
    GLuint fs = compileStage(GL_FRAGMENT_SHADER, kGlbHeightFS);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "a_pos");
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(prog);
        return false;
    }
    hm.prog = prog;
    hm.u_model = glGetUniformLocation(prog, "u_model");
    hm.u_bounds = glGetUniformLocation(prog, "u_bounds");
    hm.u_z_range = glGetUniformLocation(prog, "u_z_range");

    GLint prev_fbo = 0, prev_tex = 0, prev_rb = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &prev_rb);

    glGenTextures(1, &hm.height_tex);
    glBindTexture(GL_TEXTURE_2D, hm.height_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, GlbHeightmapState::kSize, GlbHeightmapState::kSize, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenRenderbuffers(1, &hm.depth_rb);
    glBindRenderbuffer(GL_RENDERBUFFER, hm.depth_rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, GlbHeightmapState::kSize, GlbHeightmapState::kSize);

    glGenFramebuffers(1, &hm.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, hm.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hm.height_tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, hm.depth_rb);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(prev_rb));
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        LL_WARNS("InRealm") << "GLB heightmap FBO incomplete: " << status << LL_ENDL;
        return false;
    }
    return true;
}

uint64_t computeGlbSceneHash(
    const std::vector<SceneBuilderItem>& items,
    const std::array<float, 3>& anchor,
    float world_yaw_rad,
    size_t loaded_model_count)
{
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    auto mixf = [&](float f) {
        uint32_t bits = 0;
        std::memcpy(&bits, &f, sizeof(bits));
        mix(bits);
    };
    mix(static_cast<uint64_t>(items.size()));
    mix(static_cast<uint64_t>(loaded_model_count));
    mixf(anchor[0]); mixf(anchor[1]); mixf(anchor[2]);
    mixf(world_yaw_rad);
    for (const auto& it : items) {
        for (char c : it.model_key) mix(static_cast<uint8_t>(c));
        mixf(it.position[0]); mixf(it.position[1]); mixf(it.position[2]);
        mixf(it.rotation_deg[0]); mixf(it.rotation_deg[1]); mixf(it.rotation_deg[2]);
        mixf(it.scale[0]); mixf(it.scale[1]); mixf(it.scale[2]);
    }
    return h ? h : 1ULL;
}

void bakeGlbHeightmapIfNeeded(
    const std::vector<SceneBuilderItem>& items,
    const std::array<float, 3>& anchor,
    float world_yaw_rad)
{
    auto& st = glbState();
    size_t ready_count = 0;
    for (const auto& item : items) {
        if (!item.model_key.empty() && st.gpu_models.find(item.model_key) != st.gpu_models.end()) {
            ++ready_count;
        }
    }
    if (ready_count == 0) {
        setGlbHeightmapForWater(0, 0.0f, 0.0f, 1.0f);
        return;
    }
    if (!ensureGlbHeightmapResources()) {
        return;
    }
    auto& hm = glbHeightmapState();
    const uint64_t scene_hash = computeGlbSceneHash(items, anchor, world_yaw_rad, ready_count);
    if (scene_hash == hm.baked_hash) {
        setGlbHeightmapForWater(hm.height_tex, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
        return;
    }

    GLint prev_fbo = 0, prev_prog = 0, prev_vao = 0;
    GLint prev_vp[4] = {0, 0, 0, 0};
    GLfloat prev_clear[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean prev_cull = glIsEnabled(GL_CULL_FACE);
    GLboolean prev_blend = glIsEnabled(GL_BLEND);
    GLboolean prev_depth_mask = GL_TRUE;
    GLint prev_depth_func = GL_LESS;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_VIEWPORT, prev_vp);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, prev_clear);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_depth_mask);
    glGetIntegerv(GL_DEPTH_FUNC, &prev_depth_func);

    glBindFramebuffer(GL_FRAMEBUFFER, hm.fbo);
    glViewport(0, 0, GlbHeightmapState::kSize, GlbHeightmapState::kSize);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDepthFunc(GL_LESS);
    glClearColor(-100000.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glUseProgram(hm.prog);
    glUniform3f(hm.u_bounds, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
    glUniform2f(hm.u_z_range, anchor[2] - 200.0f, anchor[2] + 500.0f);

    const float cos_wy = std::cos(world_yaw_rad);
    const float sin_wy = std::sin(world_yaw_rad);
    const float world_yaw_deg = world_yaw_rad * (180.0f / 3.14159265358979323846f);

    for (const auto& item : items) {
        if (item.model_key.empty()) continue;
        auto it = st.gpu_models.find(item.model_key);
        if (it == st.gpu_models.end()) continue;
        std::array<float, 3> wpos = {
            anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy),
            anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy),
            anchor[2] + item.position[2]
        };
        std::array<float, 3> wrot = {
            item.rotation_deg[0],
            item.rotation_deg[1],
            item.rotation_deg[2] + world_yaw_deg
        };
        float model_mat[16];
        buildTransformMatrix(wpos, wrot, item.scale, model_mat);
        glUniformMatrix4fv(hm.u_model, 1, GL_FALSE, model_mat);
        for (const auto& gp : it->second.primitives) {
            glBindVertexArray(gp.vao);
            glDrawElements(GL_TRIANGLES, gp.index_count, GL_UNSIGNED_INT, nullptr);
        }
    }

    glClearColor(prev_clear[0], prev_clear[1], prev_clear[2], prev_clear[3]);
    glDepthMask(prev_depth_mask);
    glDepthFunc(static_cast<GLenum>(prev_depth_func));
    if (!prev_depth) glDisable(GL_DEPTH_TEST);
    if (prev_cull) glEnable(GL_CULL_FACE);
    if (prev_blend) glEnable(GL_BLEND);
    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glUseProgram(static_cast<GLuint>(prev_prog));
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo));
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);

    hm.baked_hash = scene_hash;
    setGlbHeightmapForWater(hm.height_tex, anchor[0], anchor[1], GlbHeightmapState::kHalfExtent);
}

void InRealmSceneBuilder::renderAll(const std::array<float, 3>& camera_pos) {
    std::vector<SceneBuilderItem> items;
    std::array<float, 3> anchor;
    float world_yaw_rad = 0.0f;
    int sel = -1;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (items_.empty()) {
            setGlbHeightmapForWater(0, 0.0f, 0.0f, 1.0f);
            return;
        }
        items = items_;
        anchor = anchor_pos_;
        world_yaw_rad = world_yaw_rad_;
        sel = selected_index_;
    }
    const float cos_wy = std::cos(world_yaw_rad);
    const float sin_wy = std::sin(world_yaw_rad);
    const float world_yaw_deg = world_yaw_rad * (180.0f / 3.14159265358979323846f);

    auto& st = glbState();
    {
        std::unordered_map<std::string, tinygltf::Model> to_upload;
        {
            std::lock_guard<std::mutex> plk(st.pending_mtx);
            if (!st.pending_models.empty()) {
                to_upload.swap(st.pending_models);
            }
        }
        for (const auto& [k, mdl] : to_upload) {
            uploadPendingModelToGpu(k, mdl);
        }
    }
    bakeGlbHeightmapIfNeeded(items, anchor, world_yaw_rad);

    float mv[16], proj[16], vp[16];
    for (int i = 0; i < 16; ++i) {
        mv[i] = static_cast<float>(gGLModelView[i]);
        proj[i] = static_cast<float>(gGLProjection[i]);
    }
    mat4Mul(proj, mv, vp);

    if (ensureGlbShader()) {
        gGL.flush();
        GLint prev_prog = 0;
        GLint prev_vao = 0;
        GLint prev_array_buf = 0;
        GLint prev_elem_buf = 0;
        GLint prev_active = 0;
        GLint prev_tex = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_elem_buf);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);

        LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LEQUAL);
        gGL.setColorMask(true, false);

        glUseProgram(st.program);
        glUniform3f(st.u_sun_dir, 0.45f, 0.35f, 0.82f);

        for (size_t idx = 0; idx < items.size(); ++idx) {
            const auto& item = items[idx];
            if (item.model_key.empty()) continue;
            auto it = st.gpu_models.find(item.model_key);
            if (it == st.gpu_models.end()) continue;

            std::array<float, 3> wpos = {
                anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy),
                anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy),
                anchor[2] + item.position[2]
            };
            std::array<float, 3> wrot = {
                item.rotation_deg[0],
                item.rotation_deg[1],
                item.rotation_deg[2] + world_yaw_deg
            };
            float model_mat[16], mvp[16];
            buildTransformMatrix(wpos, wrot, item.scale, model_mat);
            mat4Mul(vp, model_mat, mvp);

            glUniformMatrix4fv(st.u_mvp, 1, GL_FALSE, mvp);
            glUniformMatrix4fv(st.u_model, 1, GL_FALSE, model_mat);

            for (const auto& gp : it->second.primitives) {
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
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(prev_tex));
        glActiveTexture(static_cast<GLenum>(prev_active));
        glBindVertexArray(static_cast<GLuint>(prev_vao));
        glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_array_buf));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_elem_buf));
        glUseProgram(static_cast<GLuint>(prev_prog));
        gGL.setColorMask(true, true);
    }

    bool any_boxes = false;
    for (size_t idx = 0; idx < items.size(); ++idx) {
        if (static_cast<int>(idx) == sel || items[idx].model_key.empty()) {
            any_boxes = true;
            break;
        }
    }
    if (!any_boxes) return;

    gGL.setColorMask(true, false);
    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull()) {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep, true);
    }

    // Draw placeholder markers + selection highlight box using immediate gGL lines
    for (size_t idx = 0; idx < items.size(); ++idx) {
        const auto& item = items[idx];
        const bool is_sel = (static_cast<int>(idx) == sel);
        const bool is_placeholder = item.model_key.empty();
        if (!is_sel && !is_placeholder) continue;

        float cx = anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
        float cy = anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
        float cz = anchor[2] + item.position[2];

        float bmin[3] = {-0.6f, -0.6f, 0.0f};
        float bmax[3] = {0.6f, 0.6f, 1.8f};
        if (!is_placeholder) {
            auto it = st.gpu_models.find(item.model_key);
            if (it != st.gpu_models.end()) {
                for (int k = 0; k < 3; ++k) {
                    bmin[k] = it->second.bbox_min[k] * item.scale[k];
                    bmax[k] = it->second.bbox_max[k] * item.scale[k];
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
    gGL.flush();

    // Draw 3D X/Y/Z translation gizmo on selected item when Edit/Gizmo is active
    if (gizmo_visible_ && sel >= 0 && sel < static_cast<int>(items.size())) {
        const auto& item = items[sel];
        float cx = anchor[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
        float cy = anchor[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
        float cz = anchor[2] + item.position[2];
        float bmin_z = 0.0f, bmax_z = 1.8f;
        if (!item.model_key.empty()) {
            auto it = st.gpu_models.find(item.model_key);
            if (it != st.gpu_models.end()) {
                bmin_z = it->second.bbox_min[2] * item.scale[2];
                bmax_z = it->second.bbox_max[2] * item.scale[2];
            }
        }
        cz += 0.5f * (bmin_z + bmax_z);
        const float dx = camera_pos[0] - cx;
        const float dy = camera_pos[1] - cy;
        const float dz = camera_pos[2] - cz;
        const float cam_dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float L = std::clamp(cam_dist * 0.14f, 0.8f, 6.0f);
        const float head = L * 0.18f;
        const float side = L * 0.07f;

        GLboolean prev_depth = glIsEnabled(GL_DEPTH_TEST);
        glDisable(GL_DEPTH_TEST);

        gGL.begin(LLRender::LINES);
        if (gizmo_mode_ == GizmoMode::Rotate) {
            // 3D Rotation rings: Red = X (YZ plane), Green = Y (XZ plane), Blue = Z (XY plane)
            const float R = L * 0.85f;
            constexpr int kSegs = 36;
            const float kTwoPi = 6.28318530718f;
            for (int axis = 0; axis < 3; ++axis) {
                if (active_gizmo_axis_ == axis) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
                else if (axis == 0) gGL.color4f(1.0f, 0.18f, 0.18f, 1.0f);
                else if (axis == 1) gGL.color4f(0.18f, 1.0f, 0.25f, 1.0f);
                else gGL.color4f(0.22f, 0.55f, 1.0f, 1.0f);
                for (int s = 0; s < kSegs; ++s) {
                    const float a0 = kTwoPi * s / kSegs;
                    const float a1 = kTwoPi * (s + 1) / kSegs;
                    const float c0 = std::cos(a0) * R, s0 = std::sin(a0) * R;
                    const float c1 = std::cos(a1) * R, s1 = std::sin(a1) * R;
                    if (axis == 0) {
                        gGL.vertex3f(cx, cy + c0, cz + s0); gGL.vertex3f(cx, cy + c1, cz + s1);
                    } else if (axis == 1) {
                        gGL.vertex3f(cx + c0, cy, cz + s0); gGL.vertex3f(cx + c1, cy, cz + s1);
                    } else {
                        gGL.vertex3f(cx + c0, cy + s0, cz); gGL.vertex3f(cx + c1, cy + s1, cz);
                    }
                }
            }
        } else if (gizmo_mode_ == GizmoMode::Scale) {
            // 3D Scale handles: X/Y/Z bars with wireframe cube tips
            const float cs = L * 0.11f;
            auto drawCube = [&](float x, float y, float z) {
                gGL.vertex3f(x-cs,y-cs,z-cs); gGL.vertex3f(x+cs,y-cs,z-cs);
                gGL.vertex3f(x+cs,y-cs,z-cs); gGL.vertex3f(x+cs,y+cs,z-cs);
                gGL.vertex3f(x+cs,y+cs,z-cs); gGL.vertex3f(x-cs,y+cs,z-cs);
                gGL.vertex3f(x-cs,y+cs,z-cs); gGL.vertex3f(x-cs,y-cs,z-cs);
                gGL.vertex3f(x-cs,y-cs,z+cs); gGL.vertex3f(x+cs,y-cs,z+cs);
                gGL.vertex3f(x+cs,y-cs,z+cs); gGL.vertex3f(x+cs,y+cs,z+cs);
                gGL.vertex3f(x+cs,y+cs,z+cs); gGL.vertex3f(x-cs,y+cs,z+cs);
                gGL.vertex3f(x-cs,y+cs,z+cs); gGL.vertex3f(x-cs,y-cs,z+cs);
                gGL.vertex3f(x-cs,y-cs,z-cs); gGL.vertex3f(x-cs,y-cs,z+cs);
                gGL.vertex3f(x+cs,y-cs,z-cs); gGL.vertex3f(x+cs,y-cs,z+cs);
                gGL.vertex3f(x+cs,y+cs,z-cs); gGL.vertex3f(x+cs,y+cs,z+cs);
                gGL.vertex3f(x-cs,y+cs,z-cs); gGL.vertex3f(x-cs,y+cs,z+cs);
            };
            if (active_gizmo_axis_ == 0) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(1.0f, 0.18f, 0.18f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx + L, cy, cz);
            drawCube(cx + L, cy, cz);

            if (active_gizmo_axis_ == 1) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.18f, 1.0f, 0.25f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy + L, cz);
            drawCube(cx, cy + L, cz);

            if (active_gizmo_axis_ == 2) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.22f, 0.55f, 1.0f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy, cz + L);
            drawCube(cx, cy, cz + L);
        } else {
            // Move mode: X/Y/Z arrows
            if (active_gizmo_axis_ == 0) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(1.0f, 0.18f, 0.18f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx + L, cy, cz);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy + side, cz);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy - side, cz);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy, cz + side);
            gGL.vertex3f(cx + L, cy, cz); gGL.vertex3f(cx + L - head, cy, cz - side);

            if (active_gizmo_axis_ == 1) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.18f, 1.0f, 0.25f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy + L, cz);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx + side, cy + L - head, cz);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx - side, cy + L - head, cz);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx, cy + L - head, cz + side);
            gGL.vertex3f(cx, cy + L, cz); gGL.vertex3f(cx, cy + L - head, cz - side);

            if (active_gizmo_axis_ == 2) gGL.color4f(1.0f, 1.0f, 0.1f, 1.0f);
            else gGL.color4f(0.22f, 0.55f, 1.0f, 1.0f);
            gGL.vertex3f(cx, cy, cz); gGL.vertex3f(cx, cy, cz + L);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx + side, cy, cz + L - head);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx - side, cy, cz + L - head);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx, cy + side, cz + L - head);
            gGL.vertex3f(cx, cy, cz + L); gGL.vertex3f(cx, cy - side, cz + L - head);
        }
        gGL.end();
        gGL.flush();

        if (prev_depth) glEnable(GL_DEPTH_TEST);
    }

    gUIProgram.unbind();
    gGL.setColorMask(true, true);
}

void InRealmSceneBuilder::setGizmoVisible(bool visible) {
    std::lock_guard<std::mutex> lock(mtx_);
    gizmo_visible_ = visible;
    if (!visible) active_gizmo_axis_ = -1;
}

bool InRealmSceneBuilder::isGizmoVisible() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return gizmo_visible_;
}

void InRealmSceneBuilder::setGizmoMode(GizmoMode mode) {
    std::lock_guard<std::mutex> lock(mtx_);
    gizmo_mode_ = mode;
}

InRealmSceneBuilder::GizmoMode InRealmSceneBuilder::gizmoMode() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return gizmo_mode_;
}

void InRealmSceneBuilder::setActiveGizmoAxis(int axis) {
    std::lock_guard<std::mutex> lock(mtx_);
    active_gizmo_axis_ = axis;
}

int InRealmSceneBuilder::activeGizmoAxis() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return active_gizmo_axis_;
}

std::array<float, 3> InRealmSceneBuilder::selectedWorldCenter() const {
    std::lock_guard<std::mutex> lock(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) {
        return anchor_pos_;
    }
    const auto& item = items_[selected_index_];
    const float cos_wy = std::cos(world_yaw_rad_);
    const float sin_wy = std::sin(world_yaw_rad_);
    float cx = anchor_pos_[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
    float cy = anchor_pos_[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
    float cz = anchor_pos_[2] + item.position[2];
    auto& st = glbState();
    auto it = st.gpu_models.find(item.model_key);
    if (it != st.gpu_models.end()) {
        cz += 0.5f * (it->second.bbox_min[2] + it->second.bbox_max[2]) * item.scale[2];
    } else {
        cz += 0.9f;
    }
    return {cx, cy, cz};
}

int InRealmSceneBuilder::pickItemByRay(
    const std::array<float, 3>& ray_origin,
    const std::array<float, 3>& ray_dir) const
{
    std::lock_guard<std::mutex> lock(mtx_);
    auto& st = glbState();

    const float cos_wy = std::cos(world_yaw_rad_);
    const float sin_wy = std::sin(world_yaw_rad_);
    int best_idx = -1;
    float best_t = 1e9f;

    for (size_t idx = 0; idx < items_.size(); ++idx) {
        const auto& item = items_[idx];
        float bmin[3] = {-0.6f, -0.6f, 0.0f};
        float bmax[3] = {0.6f, 0.6f, 1.8f};
        if (!item.model_key.empty()) {
            auto it = st.gpu_models.find(item.model_key);
            if (it != st.gpu_models.end()) {
                for (int k = 0; k < 3; ++k) {
                    bmin[k] = it->second.bbox_min[k] * item.scale[k];
                    bmax[k] = it->second.bbox_max[k] * item.scale[k];
                }
            }
        }
        // Item world center
        const float wx = anchor_pos_[0] + (item.position[0] * cos_wy - item.position[1] * sin_wy);
        const float wy = anchor_pos_[1] + (item.position[0] * sin_wy + item.position[1] * cos_wy);
        const float wz = anchor_pos_[2] + item.position[2];

        // Transform ray into item yaw-aligned local space
        const float total_yaw = world_yaw_rad_ + item.rotation_deg[2] * (3.14159265358979323846f / 180.0f);
        const float cy = std::cos(-total_yaw);
        const float sy = std::sin(-total_yaw);
        const float ox = ray_origin[0] - wx;
        const float oy = ray_origin[1] - wy;
        const float oz = ray_origin[2] - wz;
        const float lo[3] = {ox * cy - oy * sy, ox * sy + oy * cy, oz};
        const float ld[3] = {ray_dir[0] * cy - ray_dir[1] * sy, ray_dir[0] * sy + ray_dir[1] * cy, ray_dir[2]};

        float tmin = 0.0f;
        float tmax = best_t;
        bool hit = true;
        for (int k = 0; k < 3; ++k) {
            const float lo_b = std::min(bmin[k], bmax[k]);
            const float hi_b = std::max(bmin[k], bmax[k]);
            if (std::fabs(ld[k]) < 1e-6f) {
                if (lo[k] < lo_b || lo[k] > hi_b) { hit = false; break; }
            } else {
                float inv = 1.0f / ld[k];
                float t1 = (lo_b - lo[k]) * inv;
                float t2 = (hi_b - lo[k]) * inv;
                if (t1 > t2) std::swap(t1, t2);
                tmin = std::max(tmin, t1);
                tmax = std::min(tmax, t2);
                if (tmin > tmax) { hit = false; break; }
            }
        }
        if (hit && tmin >= 0.0f && tmin < best_t) {
            best_t = tmin;
            best_idx = static_cast<int>(idx);
        }
    }
    return best_idx;
}

static float rayToSegmentDistance(
    const std::array<float, 3>& ro,
    const std::array<float, 3>& rd,
    const std::array<float, 3>& p0,
    const std::array<float, 3>& p1)
{
    const float ux = rd[0], uy = rd[1], uz = rd[2];
    const float vx = p1[0] - p0[0], vy = p1[1] - p0[1], vz = p1[2] - p0[2];
    const float wx = ro[0] - p0[0], wy = ro[1] - p0[1], wz = ro[2] - p0[2];
    const float a = ux * ux + uy * uy + uz * uz;
    const float b = ux * vx + uy * vy + uz * vz;
    const float c = vx * vx + vy * vy + vz * vz;
    const float d = ux * wx + uy * wy + uz * wz;
    const float e = vx * wx + vy * wy + vz * wz;
    const float denom = a * c - b * b;
    float sN, sD = denom;
    float tN, tD = denom;
    if (denom < 1e-6f) {
        sN = 0.0f; sD = 1.0f;
        tN = e; tD = c;
    } else {
        sN = (b * e - c * d);
        tN = (a * e - b * d);
        if (sN < 0.0f) { sN = 0.0f; tN = e; tD = c; }
    }
    if (tN < 0.0f) {
        tN = 0.0f;
        if (-d < 0.0f) sN = 0.0f;
        else { sN = -d; sD = a; }
    } else if (tN > tD) {
        tN = tD;
        if ((-d + b) < 0.0f) sN = 0.0f;
        else { sN = (-d + b); sD = a; }
    }
    const float sc = (std::fabs(sN) < 1e-6f) ? 0.0f : sN / sD;
    const float tc = (std::fabs(tN) < 1e-6f) ? 0.0f : tN / tD;
    const float dx = wx + sc * ux - tc * vx;
    const float dy = wy + sc * uy - tc * vy;
    const float dz = wz + sc * uz - tc * vz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

int InRealmSceneBuilder::pickGizmoAxis(
    const std::array<float, 3>& ray_origin,
    const std::array<float, 3>& ray_dir,
    const std::array<float, 3>& camera_pos) const
{
    if (!isGizmoVisible()) return -1;
    const std::array<float, 3> c = selectedWorldCenter();
    const float dx = camera_pos[0] - c[0];
    const float dy = camera_pos[1] - c[1];
    const float dz = camera_pos[2] - c[2];
    const float cam_dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float L = std::clamp(cam_dist * 0.14f, 0.8f, 6.0f);
    const float thresh = L * 0.18f;

    int best_axis = -1;
    float best_d = thresh;
    for (int axis = 0; axis < 3; ++axis) {
        std::array<float, 3> p1 = c;
        p1[axis] += L;
        const float d = rayToSegmentDistance(ray_origin, ray_dir, c, p1);
        if (d < best_d) {
            best_d = d;
            best_axis = axis;
        }
    }
    return best_axis;
}

static float closestParamOnAxis(
    const std::array<float, 3>& ro,
    const std::array<float, 3>& rd,
    const std::array<float, 3>& c,
    int axis)
{
    std::array<float, 3> v{0.0f, 0.0f, 0.0f};
    v[axis] = 1.0f;
    const float ux = rd[0], uy = rd[1], uz = rd[2];
    const float vx = v[0], vy = v[1], vz = v[2];
    const float wx = ro[0] - c[0], wy = ro[1] - c[1], wz = ro[2] - c[2];
    const float a = ux * ux + uy * uy + uz * uz;
    const float b = ux * vx + uy * vy + uz * vz;
    const float e = vx * wx + vy * wy + vz * wz;
    const float d = ux * wx + uy * wy + uz * wz;
    const float denom = a - b * b;
    if (std::fabs(denom) < 1e-5f) return 0.0f;
    return (a * e - b * d) / denom;
}

void InRealmSceneBuilder::dragGizmoAxis(
    int axis,
    const std::array<float, 3>& prev_origin,
    const std::array<float, 3>& prev_dir,
    const std::array<float, 3>& cur_origin,
    const std::array<float, 3>& cur_dir)
{
    if (axis < 0 || axis > 2) return;
    const std::array<float, 3> c = selectedWorldCenter();
    const float t0 = closestParamOnAxis(prev_origin, prev_dir, c, axis);
    const float t1 = closestParamOnAxis(cur_origin, cur_dir, c, axis);
    const float delta = std::clamp(t1 - t0, -25.0f, 25.0f);
    if (std::fabs(delta) < 1e-5f) return;

    std::lock_guard<std::mutex> lock(mtx_);
    if (selected_index_ < 0 || selected_index_ >= static_cast<int>(items_.size())) return;
    if (gizmo_mode_ == GizmoMode::Rotate) {
        items_[selected_index_].rotation_deg[axis] = std::fmod(
            items_[selected_index_].rotation_deg[axis] + delta * 35.0f, 360.0f);
        return;
    }
    if (gizmo_mode_ == GizmoMode::Scale) {
        const float factor = std::clamp(1.0f + delta * 0.25f, 0.5f, 2.0f);
        for (int k = 0; k < 3; ++k) {
            items_[selected_index_].scale[k] = std::clamp(items_[selected_index_].scale[k] * factor, 0.05f, 50.0f);
        }
        return;
    }
    if (axis == 2) {
        items_[selected_index_].position[2] += delta;
    } else {
        const float wx = (axis == 0) ? delta : 0.0f;
        const float wy = (axis == 1) ? delta : 0.0f;
        const float c_y = std::cos(-world_yaw_rad_);
        const float s_y = std::sin(-world_yaw_rad_);
        items_[selected_index_].position[0] += wx * c_y - wy * s_y;
        items_[selected_index_].position[1] += wx * s_y + wy * c_y;
    }
}

std::string InRealmSceneBuilder::buildManifestJson(const std::string& scene_id, const std::string& title) const {
    auto items = itemsSnapshot();
    float yaw_deg = 0.0f;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        yaw_deg = world_yaw_rad_ * (180.0f / 3.14159265358979323846f);
    }
    boost::json::object root;
    root["format"] = "inrealm-scene-pack";
    root["formatVersion"] = 2;

    boost::json::object sc;
    sc["id"] = scene_id;
    sc["title"] = title;
    root["scene"] = sc;

    boost::json::object scene_root;
    scene_root["id"] = "scene_root";
    scene_root["pivot"] = boost::json::array{0.0, 0.0, 0.0};
    scene_root["rotationYawDegrees"] = yaw_deg;
    scene_root["alignment"] = "parcel_center";
    scene_root["elevationMode"] = "parcel_ground";
    root["root"] = scene_root;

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
        m["allowCopy"] = item.allow_copy;
        if (!item.owned_item_id.empty()) {
            m["ownedItemId"] = item.owned_item_id;
        }
        models_arr.push_back(m);
    }

    boost::json::object content;
    content["models"] = models_arr;
    root["content"] = content;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!current_water_path_.empty()) {
            root["water"] = current_water_path_;
        }
    }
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
    const std::string& gateway_token,
    const std::string& region_name,
    const std::string& title,
    std::function<void(bool, const std::string&)> callback)
{
    auto items = itemsSnapshot();
    const std::string source_scene_id = currentCloudSceneId();
    LLCoros::instance().launch("InRealmSaveAsSceneCoro", [this, cloud_api_base, api_key, gateway_token, region_name, title, items, source_scene_id, callback]() {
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

        // 1. Duplicate existing cloud scene (preserves all cloud GLBs + water.json), or create blank scene
        LLSD res1;
        if (!source_scene_id.empty()) {
            LLCore::BufferArray::ptr_t empty_buf(new LLCore::BufferArray());
            res1 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes/" + source_scene_id + "/duplicate", empty_buf, options, makeHeaders("application/json"));
        } else {
            boost::json::object create_body;
            create_body["title"] = title;
            create_body["visibility"] = "unlisted";
            std::string create_str = boost::json::serialize(create_body);
            LLCore::BufferArray::ptr_t buf1(new LLCore::BufferArray());
            buf1->append(create_str.data(), create_str.size());
            res1 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes", buf1, options, makeHeaders("application/json"));
        }
        LLCore::HttpStatus st1 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res1[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st1) {
            if (callback) callback(false, "Create/duplicate scene failed: " + st1.toString());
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
            LLCore::HttpStatus st_up = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                res_up[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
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
        LLCore::HttpStatus st3 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res3[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st3) {
            if (callback) callback(false, "Create revision failed: " + st3.toString());
            return;
        }

        // 4. Publish scene & set title via POST /api/v1/scenes/{id}/publish
        boost::json::object pub_obj;
        pub_obj["title"] = title;
        std::string pub_body = boost::json::serialize(pub_obj);
        LLCore::BufferArray::ptr_t buf4(new LLCore::BufferArray());
        buf4->append(pub_body.data(), pub_body.size());
        LLSD res4 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/scenes/" + scene_id + "/publish", buf4, options, makeHeaders("application/json"));
        LLCore::HttpStatus st4 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
            res4[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
        if (!st4) {
            if (callback) callback(false, "Publish failed: " + st4.toString());
            return;
        }

        // 5. Bind this newly saved scene to the current region so re-entering loads it!
        if (!gateway_token.empty() && !region_name.empty()) {
            boost::json::object act_obj;
            act_obj["region_name"] = region_name;
            act_obj["scene_id"] = scene_id;
            std::string act_body = boost::json::serialize(act_obj);
            LLCore::BufferArray::ptr_t buf5(new LLCore::BufferArray());
            buf5->append(act_body.data(), act_body.size());
            LLCore::HttpHeaders::ptr_t act_h = std::make_shared<LLCore::HttpHeaders>();
            act_h->append("Content-Type", "application/json");
            act_h->append("Accept", "application/json");
            act_h->append("X-InRealm-Gateway", gateway_token);
            LLSD res5 = adapter->postRawAndSuspend(req, cloud_api_base + "/api/v1/sl/activate-scene", buf5, options, act_h);
            LLCore::HttpStatus st5 = LLCoreHttpUtil::HttpCoroutineAdapter::getStatusFromLLSD(
                res5[LLCoreHttpUtil::HttpCoroutineAdapter::HTTP_RESULTS]);
            if (!st5) {
                if (callback) callback(false, "Published " + scene_id + " (bind failed: " + st5.toString() + ")");
                return;
            }
        }

        {
            std::lock_guard<std::mutex> lk(mtx_);
            current_scene_id_ = scene_id;
        }
        if (callback) callback(true, "Saved, Published & Bound: " + scene_id);
    });
}

} // namespace hybridworld::inrealm
