/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../indra/newview/llviewerprecompiledheaders.h"
#include "inrealm_terrain_renderer.h"

#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "../../indra/newview/llenvironment.h"
#include "llvertexbuffer.h"
#include "../../indra/newview/llviewertexture.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <unordered_map>

namespace hybridworld::inrealm {

BuiltTerrainMesh InRealmTerrainRenderer::buildTerrainMesh(const TerrainLayerSpec& spec) {
    BuiltTerrainMesh out;
    out.scene_id = spec.scene_id;
    out.grid_width = spec.grid_width;
    out.grid_height = spec.grid_height;

    if (spec.grid_width < 2 || spec.grid_height < 2 ||
        spec.normalized_heights.size() < static_cast<size_t>(spec.grid_width) * spec.grid_height) {
        return out;
    }

    const uint32_t W = spec.grid_width;
    const uint32_t H = spec.grid_height;
    const float dx = spec.size_meters[0] / static_cast<float>(W - 1);
    const float dy = spec.size_meters[1] / static_cast<float>(H - 1);
    const float min_h = spec.height_range_meters[0];
    const float span_h = spec.height_range_meters[1] - min_h;

    const float origin_x = spec.anchor_position[0] - spec.size_meters[0] * 0.5f;
    const float origin_y = spec.anchor_position[1] - spec.size_meters[1] * 0.5f;
    const float base_z = spec.anchor_position[2];

    auto localZ = [&](uint32_t gx, uint32_t gy) -> float {
        float norm = std::clamp(spec.normalized_heights[gy * W + gx], 0.0f, 1.0f);
        return min_h + norm * span_h;
    };

    out.vertices.resize(static_cast<size_t>(W) * H);

    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            uint32_t idx = y * W + x;
            float lz = localZ(x, y);

            uint32_t xm = (x > 0) ? x - 1 : x;
            uint32_t xp = (x + 1 < W) ? x + 1 : x;
            uint32_t ym = (y > 0) ? y - 1 : y;
            uint32_t yp = (y + 1 < H) ? y + 1 : y;

            float dzdx = (localZ(xp, y) - localZ(xm, y)) / (static_cast<float>(xp - xm) * dx);
            float dzdy = (localZ(x, yp) - localZ(x, ym)) / (static_cast<float>(yp - ym) * dy);

            float nx = -dzdx;
            float ny = -dzdy;
            float nz = 1.0f;
            float inv_len = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
            nx *= inv_len;
            ny *= inv_len;
            nz *= inv_len;

            TerrainVertex v;
            v.position = {
                origin_x + static_cast<float>(x) * dx,
                origin_y + static_cast<float>(y) * dy,
                base_z + lz
            };
            v.normal = {nx, ny, nz};
            v.uv = {
                static_cast<float>(x) * dx,
                static_cast<float>(y) * dy
            };

            if (spec.splat_weights.size() == out.vertices.size()) {
                v.material_weights = spec.splat_weights[idx];
            } else {
                float norm_h = std::clamp(spec.normalized_heights[idx], 0.0f, 1.0f);
                float slope = 1.0f - std::clamp(nz, 0.0f, 1.0f);

                float rock_w = std::clamp(std::max(0.0f, slope - 0.18f) * 4.5f + std::max(0.0f, norm_h - 0.72f) * 2.5f, 0.0f, 1.0f);
                float sand_w = std::clamp((0.24f - norm_h) * 5.0f, 0.0f, 1.0f) * (1.0f - rock_w);
                float grass_w = std::max(0.0f, 1.0f - rock_w - sand_w);

                float sum = sand_w + grass_w + rock_w;
                if (sum > 1e-5f) {
                    v.material_weights = {sand_w / sum, grass_w / sum, rock_w / sum};
                } else {
                    v.material_weights = {0.0f, 1.0f, 0.0f};
                }
            }

            out.vertices[idx] = v;
        }
    }

    out.indices.reserve(static_cast<size_t>(W - 1) * (H - 1) * 6);
    for (uint32_t y = 0; y + 1 < H; ++y) {
        for (uint32_t x = 0; x + 1 < W; ++x) {
            uint32_t i0 = y * W + x;
            uint32_t i1 = i0 + 1;
            uint32_t i2 = (y + 1) * W + x;
            uint32_t i3 = i2 + 1;
            out.indices.push_back(i0);
            out.indices.push_back(i1);
            out.indices.push_back(i2);
            out.indices.push_back(i1);
            out.indices.push_back(i3);
            out.indices.push_back(i2);
        }
    }

    return out;
}

namespace {

const char* kTerrainVertexShader = R"GLSL(
#version 330 core

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec3 a_weights;

uniform mat4 u_modelview;
uniform mat4 u_projection;

out vec3 v_world_pos;
out vec3 v_normal;
out vec2 v_uv;
out vec3 v_weights;

void main()
{
    v_world_pos = a_pos;
    v_normal = normalize(a_normal);
    v_uv = a_uv;
    v_weights = a_weights;
    gl_Position = u_projection * u_modelview * vec4(a_pos, 1.0);
}
)GLSL";

const char* kTerrainFragmentShader = R"GLSL(
#version 330 core

in vec3 v_world_pos;
in vec3 v_normal;
in vec2 v_uv;
in vec3 v_weights;

uniform vec3 u_sun_dir;
uniform vec3 u_sun_color;
uniform vec3 u_ambient_color;
uniform int u_biome_mode;

out vec4 frag_color;

float hash21(vec2 p) {
    p = fract(p * vec2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return fract(p.x * p.y);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(
        mix(hash21(i), hash21(i + vec2(1.0, 0.0)), u.x),
        mix(hash21(i + vec2(0.0, 1.0)), hash21(i + vec2(1.0, 1.0)), u.x),
        u.y
    );
}

float fbm(vec2 p) {
    float v = 0.0;
    float a = 0.5;
    mat2 rot = mat2(0.8, 0.6, -0.6, 0.8);
    for (int i = 0; i < 4; ++i) {
        v += a * vnoise(p);
        p = rot * p * 2.04 + vec2(13.7, 29.1);
        a *= 0.5;
    }
    return v;
}

void main()
{
    vec2 wp = v_world_pos.xy;
    vec3 w = max(v_weights, vec3(0.0));
    float wsum = max(w.x + w.y + w.z, 1e-4);
    w /= wsum;

    // 1. Procedural Sand (fine quartz grain + gentle wind ripples)
    float sand_ripple = sin(wp.x * 2.4 + wp.y * 1.1 + fbm(wp * 0.65) * 3.5) * 0.5 + 0.5;
    float sand_grain  = vnoise(wp * 18.0);
    vec3 sand_base = mix(vec3(0.68, 0.56, 0.34), vec3(0.82, 0.70, 0.46), sand_ripple * 0.65 + sand_grain * 0.35);

    // 2. Procedural Lush Grass (multi-scale foliage patches + micro blades)
    float grass_macro = fbm(wp * 0.18);
    float grass_blade = vnoise(wp * 11.0);
    float grass_micro = vnoise(wp * 24.0);
    vec3 grass_a = vec3(0.08, 0.24, 0.05);
    vec3 grass_b = vec3(0.16, 0.38, 0.09);
    vec3 grass_base = mix(grass_a, grass_b, grass_macro * 0.7 + grass_blade * 0.3);
    grass_base *= (0.86 + 0.26 * grass_micro);

    // 3. Procedural Volcanic Rock (strata + sharp ridge cracks)
    float rock_macro = fbm(wp * 0.32);
    float rock_crack = abs(vnoise(wp * 2.4) * 2.0 - 1.0);
    float rock_speck = vnoise(wp * 15.0);
    vec3 rock_base = mix(vec3(0.11, 0.11, 0.12), vec3(0.24, 0.23, 0.21), rock_macro * 0.7 + rock_speck * 0.3);
    rock_base *= mix(0.65, 1.08, smoothstep(0.05, 0.45, rock_crack));

    vec3 albedo = sand_base * w.x + grass_base * w.y + rock_base * w.z;

    // Ground biome overrides (1=Grassland, 2=Desert, 3=Snowfield)
    float snow_sparkle = smoothstep(0.76, 0.96, vnoise(wp * 9.0) * vnoise(wp * 21.0));
    vec3 snow_base = mix(vec3(0.74, 0.82, 0.90), vec3(0.92, 0.95, 0.99), fbm(wp * 0.25) * 0.65 + 0.35) + vec3(0.18) * snow_sparkle;
    if (u_biome_mode == 1)      albedo = mix(grass_base, rock_base, w.z * 0.45);
    else if (u_biome_mode == 2) albedo = mix(sand_base, rock_base, w.z * 0.35);
    else if (u_biome_mode == 3) albedo = mix(snow_base, rock_base * 1.15, w.z * 0.30);

    // Micro-bump normal perturbation matching material grain
    float bump = (sand_ripple * 0.35 + sand_grain * 0.2) * w.x
               + (grass_blade * 0.45) * w.y
               + (rock_crack * 0.65 + rock_speck * 0.25) * w.z;
    vec3 N = normalize(v_normal + vec3(dFdx(bump) * 0.9, dFdy(bump) * 0.9, 0.0));
    vec3 L = normalize(u_sun_dir);

    float ndotl = max(dot(N, L), 0.0);
    float hemi = 0.72 + 0.28 * clamp(N.z, 0.0, 1.0);
    vec3 lit = albedo * (u_ambient_color * hemi + u_sun_color * ndotl);
    lit = clamp(lit, vec3(0.0), vec3(0.90));

    frag_color = vec4(lit, 1.0);
}
)GLSL";

struct TerrainGpuMesh {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei index_count = 0;
};

struct TerrainGlState {
    GLuint program = 0;
    bool attempted_init = false;
    GLint u_modelview = -1;
    GLint u_projection = -1;
    GLint u_sun_dir = -1;
    GLint u_sun_color = -1;
    GLint u_ambient_color = -1;
    GLint u_biome_mode = -1;
    int biome_mode = 0;
    std::unordered_map<std::string, TerrainGpuMesh> meshes;
    // GL names retired by non-render callbacks; deleted only on the render thread.
    std::vector<TerrainGpuMesh> pending_delete;
};

TerrainGlState& terrainGl() {
    static TerrainGlState st;
    return st;
}

GLuint compileTerrainStage(GLenum type, const char* src, const char* label) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = GL_FALSE;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(sh, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Terrain shader compile failed (" << label << "): " << log << LL_ENDL;
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

bool ensureTerrainProgram() {
    TerrainGlState& st = terrainGl();
    if (st.program != 0) return true;
    if (st.attempted_init) return false;
    st.attempted_init = true;

    GLuint vs = compileTerrainStage(GL_VERTEX_SHADER, kTerrainVertexShader, "VS");
    GLuint fs = compileTerrainStage(GL_FRAGMENT_SHADER, kTerrainFragmentShader, "FS");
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

    GLint linked = GL_FALSE;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[1024] = {};
        glGetProgramInfoLog(prog, sizeof(log) - 1, nullptr, log);
        LL_WARNS("InRealm") << "Terrain shader link failed: " << log << LL_ENDL;
        glDeleteProgram(prog);
        return false;
    }

    st.program = prog;
    st.u_modelview     = glGetUniformLocation(prog, "u_modelview");
    st.u_projection    = glGetUniformLocation(prog, "u_projection");
    st.u_sun_dir       = glGetUniformLocation(prog, "u_sun_dir");
    st.u_sun_color     = glGetUniformLocation(prog, "u_sun_color");
    st.u_ambient_color = glGetUniformLocation(prog, "u_ambient_color");
    st.u_biome_mode    = glGetUniformLocation(prog, "u_biome_mode");
    return true;
}

void destroyGpuMesh(TerrainGpuMesh& gm) {
    if (gm.vao) { glDeleteVertexArrays(1, &gm.vao); gm.vao = 0; }
    if (gm.vbo) { glDeleteBuffers(1, &gm.vbo); gm.vbo = 0; }
    if (gm.ebo) { glDeleteBuffers(1, &gm.ebo); gm.ebo = 0; }
    gm.index_count = 0;
}

void drainPendingTerrainDeletes() {
    TerrainGlState& st = terrainGl();
    for (auto& mesh : st.pending_delete) {
        destroyGpuMesh(mesh);
    }
    st.pending_delete.clear();
}

void uploadGpuMesh(const BuiltTerrainMesh& mesh) {
    if (mesh.vertices.empty() || mesh.indices.empty()) return;
    TerrainGlState& st = terrainGl();
    auto& gm = st.meshes[mesh.scene_id];
    destroyGpuMesh(gm);

    GLint prev_vao = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);

    glGenVertexArrays(1, &gm.vao);
    glBindVertexArray(gm.vao);

    glGenBuffers(1, &gm.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, gm.vbo);
    glBufferData(GL_ARRAY_BUFFER, mesh.vertices.size() * sizeof(TerrainVertex), mesh.vertices.data(), GL_STATIC_DRAW);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, position)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, normal)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, uv)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, sizeof(TerrainVertex), reinterpret_cast<void*>(offsetof(TerrainVertex, material_weights)));

    glGenBuffers(1, &gm.ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gm.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, mesh.indices.size() * sizeof(uint32_t), mesh.indices.data(), GL_STATIC_DRAW);
    gm.index_count = static_cast<GLsizei>(mesh.indices.size());

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
}

} // namespace

void releaseInRealmTerrainGpuResources() {
    TerrainGlState& st = terrainGl();
    drainPendingTerrainDeletes();
    for (auto& entry : st.meshes) {
        destroyGpuMesh(entry.second);
    }
    st.meshes.clear();
    if (st.program) glDeleteProgram(st.program);
    st.program = 0;
    st.attempted_init = false;
    st.u_modelview = st.u_projection = st.u_sun_dir = st.u_sun_color = st.u_ambient_color = st.u_biome_mode = -1;
}

void InRealmTerrainRenderer::upsertLayer(const TerrainLayerSpec& spec) {
    BuiltTerrainMesh mesh = buildTerrainMesh(spec);
    if (ensureTerrainProgram()) {
        uploadGpuMesh(mesh);
    }
    for (auto& existing : built_layers_) {
        if (existing.scene_id == spec.scene_id) {
            existing = std::move(mesh);
            return;
        }
    }
    built_layers_.push_back(std::move(mesh));
}

bool InRealmTerrainRenderer::sampleHeightAt(const std::string& scene_id, float world_x, float world_y, float& out_world_z) const {
    const auto it = std::find_if(built_layers_.begin(), built_layers_.end(),
        [&](const BuiltTerrainMesh& mesh) { return mesh.scene_id == scene_id; });
    if (it == built_layers_.end() || it->grid_width < 2 || it->grid_height < 2 ||
        it->vertices.size() < static_cast<size_t>(it->grid_width) * it->grid_height) return false;

    const TerrainVertex& origin = it->vertices.front();
    const float dx = it->vertices[1].position[0] - origin.position[0];
    const float dy = it->vertices[it->grid_width].position[1] - origin.position[1];
    if (dx <= 0.0f || dy <= 0.0f) return false;
    const float gx = (world_x - origin.position[0]) / dx;
    const float gy = (world_y - origin.position[1]) / dy;
    if (gx < 0.0f || gy < 0.0f || gx > static_cast<float>(it->grid_width - 1) ||
        gy > static_cast<float>(it->grid_height - 1)) return false;

    const uint32_t x0 = static_cast<uint32_t>(std::floor(gx));
    const uint32_t y0 = static_cast<uint32_t>(std::floor(gy));
    const uint32_t x1 = std::min(x0 + 1, it->grid_width - 1);
    const uint32_t y1 = std::min(y0 + 1, it->grid_height - 1);
    const float tx = gx - static_cast<float>(x0);
    const float ty = gy - static_cast<float>(y0);
    auto height = [&](uint32_t x, uint32_t y) {
        return it->vertices[static_cast<size_t>(y) * it->grid_width + x].position[2];
    };
    const float h0 = height(x0, y0) * (1.0f - tx) + height(x1, y0) * tx;
    const float h1 = height(x0, y1) * (1.0f - tx) + height(x1, y1) * tx;
    out_world_z = h0 * (1.0f - ty) + h1 * ty;
    return std::isfinite(out_world_z);
}

void InRealmTerrainRenderer::removeLayer(const std::string& scene_id) {
    auto& gpu = terrainGl();
    auto it = gpu.meshes.find(scene_id);
    if (it != gpu.meshes.end()) {
        gpu.pending_delete.push_back(std::move(it->second));
        gpu.meshes.erase(it);
    }
    built_layers_.erase(
        std::remove_if(built_layers_.begin(), built_layers_.end(),
                       [&](const BuiltTerrainMesh& m) { return m.scene_id == scene_id; }),
        built_layers_.end()
    );
}

void InRealmTerrainRenderer::clearAll() {
    auto& gpu = terrainGl();
    for (auto& kv : gpu.meshes) {
        gpu.pending_delete.push_back(std::move(kv.second));
    }
    gpu.meshes.clear();
    built_layers_.clear();
}

void InRealmTerrainRenderer::processPendingGpuDeletes() {
    drainPendingTerrainDeletes();
}

void InRealmTerrainRenderer::renderAllLayers(const std::array<float, 3>& camera_pos) {
    // This method is called from the viewer render pass with the GL context current.
    drainPendingTerrainDeletes();
    if (built_layers_.empty() || !ensureTerrainProgram()) {
        return;
    }

    TerrainGlState& st = terrainGl();
    for (const auto& layer : built_layers_) {
        if (st.meshes.find(layer.scene_id) == st.meshes.end()) {
            uploadGpuMesh(layer);
        }
    }

    LLGLState blend_state(GL_BLEND, GL_FALSE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LEQUAL);
    GLboolean prev_color_mask[4] = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
    glGetBooleanv(GL_COLOR_WRITEMASK, prev_color_mask);
    gGL.setColorMask(true, false);

    LLVector3 sun_dir(0.45f, 0.35f, 0.82f);
    LLColor4 sun_diffuse(1.0f, 0.96f, 0.90f, 1.0f);
    LLColor4 ambient(0.38f, 0.42f, 0.48f, 1.0f);
    if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky()) {
        sun_dir = sky->getSunDirection();
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
        ambient = sky->getTotalAmbient();
    }
    if (sun_dir.magVecSquared() > 1e-6f) {
        sun_dir.normVec();
    } else {
        sun_dir.setVec(0.45f, 0.35f, 0.82f);
        sun_dir.normVec();
    }

    gGL.flush();
    GLint prev_prog = 0, prev_vao = 0, prev_ab = 0, prev_eb = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prev_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_ab);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &prev_eb);

    glUseProgram(st.program);
    glUniformMatrix4fv(st.u_modelview, 1, GL_FALSE, gGLModelView);
    glUniformMatrix4fv(st.u_projection, 1, GL_FALSE, gGLProjection);
    glUniform3f(st.u_sun_dir, sun_dir.mV[VX], sun_dir.mV[VY], sun_dir.mV[VZ]);
    glUniform3f(st.u_sun_color,
                std::clamp(sun_diffuse.mV[VRED] * 0.85f, 0.45f, 0.95f),
                std::clamp(sun_diffuse.mV[VGREEN] * 0.85f, 0.42f, 0.90f),
                std::clamp(sun_diffuse.mV[VBLUE] * 0.85f, 0.38f, 0.85f));
    glUniform3f(st.u_ambient_color,
                std::clamp(ambient.mV[VRED] * 0.42f, 0.18f, 0.46f),
                std::clamp(ambient.mV[VGREEN] * 0.42f, 0.18f, 0.46f),
                std::clamp(ambient.mV[VBLUE] * 0.42f, 0.20f, 0.50f));
    glUniform1i(st.u_biome_mode, st.biome_mode);

    for (const auto& layer : built_layers_) {
        auto it = st.meshes.find(layer.scene_id);
        if (it == st.meshes.end() || it->second.index_count <= 0) {
            continue;
        }
        glBindVertexArray(it->second.vao);
        glDrawElements(GL_TRIANGLES, it->second.index_count, GL_UNSIGNED_INT, nullptr);
    }

    glBindVertexArray(static_cast<GLuint>(prev_vao));
    glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(prev_ab));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLuint>(prev_eb));
    glUseProgram(static_cast<GLuint>(prev_prog));
    gGL.setColorMask(prev_color_mask[0], prev_color_mask[1], prev_color_mask[2], prev_color_mask[3]);
}

void setInRealmGroundBiome(int biome_mode) {
    terrainGl().biome_mode = std::clamp(biome_mode, 0, 3);
}

} // namespace hybridworld::inrealm
