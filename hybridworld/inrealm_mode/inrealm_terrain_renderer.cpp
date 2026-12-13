#include "llviewerprecompiledheaders.h"
#include "inrealm_terrain_renderer.h"

#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llenvironment.h"
#include "llvertexbuffer.h"
#include "llviewertexture.h"
#include <algorithm>
#include <cmath>

namespace hybridworld::inrealm {

BuiltTerrainMesh InRealmTerrainRenderer::buildTerrainMesh(const TerrainLayerSpec& spec) {
    BuiltTerrainMesh out;
    out.scene_id = spec.scene_id;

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

void InRealmTerrainRenderer::upsertLayer(const TerrainLayerSpec& spec) {
    BuiltTerrainMesh mesh = buildTerrainMesh(spec);
    for (auto& existing : built_layers_) {
        if (existing.scene_id == spec.scene_id) {
            existing = std::move(mesh);
            return;
        }
    }
    built_layers_.push_back(std::move(mesh));
}

void InRealmTerrainRenderer::removeLayer(const std::string& scene_id) {
    built_layers_.erase(
        std::remove_if(built_layers_.begin(), built_layers_.end(),
                       [&](const BuiltTerrainMesh& m) { return m.scene_id == scene_id; }),
        built_layers_.end()
    );
}

void InRealmTerrainRenderer::clearAll() {
    built_layers_.clear();
}

void InRealmTerrainRenderer::renderAllLayers(const std::array<float, 3>& /*camera_pos*/) {
    if (built_layers_.empty()) {
        return;
    }

    if (!gUIProgram.mProgramObject) {
        return;
    }

    LLGLState blend_state(GL_BLEND, GL_FALSE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LEQUAL);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);

    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull()) {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep);
    } else {
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    LLVector3 sun_dir(0.45f, 0.35f, 0.82f);
    LLColor4 sun_diffuse(1.0f, 0.96f, 0.90f, 1.0f);
    LLColor4 ambient(0.32f, 0.36f, 0.42f, 1.0f);
    if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky()) {
        sun_dir = sky->getSunDirection();
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
        ambient = sky->getTotalAmbient();
    }

    const LLVector3 sand_rgb(0.86f, 0.79f, 0.62f);
    const LLVector3 grass_rgb(0.24f, 0.52f, 0.22f);
    const LLVector3 rock_rgb(0.42f, 0.41f, 0.40f);

    for (const auto& layer : built_layers_) {
        if (layer.vertices.empty() || layer.indices.empty()) {
            continue;
        }

        const U32 mask = LLVertexBuffer::MAP_VERTEX |
                         LLVertexBuffer::MAP_NORMAL |
                         LLVertexBuffer::MAP_COLOR |
                         LLVertexBuffer::MAP_TEXCOORD0;

        LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(mask);
        if (!vb->allocateBuffer(static_cast<S32>(layer.vertices.size()), static_cast<S32>(layer.indices.size()))) {
            continue;
        }

        LLStrider<LLVector3> pos_strider;
        LLStrider<LLVector3> norm_strider;
        LLStrider<LLColor4U> col_strider;
        LLStrider<LLVector2> uv_strider;
        LLStrider<U16> idx_strider;

        vb->getVertexStrider(pos_strider);
        vb->getNormalStrider(norm_strider);
        vb->getColorStrider(col_strider);
        vb->getTexCoord0Strider(uv_strider);
        vb->getIndexStrider(idx_strider);

        for (U32 i = 0; i < static_cast<U32>(layer.vertices.size()); ++i) {
            const auto& v = layer.vertices[i];
            pos_strider[i] = LLVector3(v.position[0], v.position[1], v.position[2]);
            norm_strider[i] = LLVector3(v.normal[0], v.normal[1], v.normal[2]);
            uv_strider[i] = LLVector2(v.uv[0] * 0.25f, v.uv[1] * 0.25f);

            const float w_sand = v.material_weights[0];
            const float w_grass = v.material_weights[1];
            const float w_rock = v.material_weights[2];

            LLVector3 albedo = sand_rgb * w_sand + grass_rgb * w_grass + rock_rgb * w_rock;
            const float ndotl = llmax(0.0f, norm_strider[i] * sun_dir);

            LLColor4 lit(
                albedo.mV[VX] * (ambient.mV[VRED] + sun_diffuse.mV[VRED] * ndotl),
                albedo.mV[VY] * (ambient.mV[VGREEN] + sun_diffuse.mV[VGREEN] * ndotl),
                albedo.mV[VZ] * (ambient.mV[VBLUE] + sun_diffuse.mV[VBLUE] * ndotl),
                1.0f
            );
            lit.clamp();
            col_strider[i] = LLColor4U(lit);
        }

        for (U32 i = 0; i < static_cast<U32>(layer.indices.size()); ++i) {
            idx_strider[i] = static_cast<U16>(layer.indices[i]);
        }

        vb->unmapBuffer();
        vb->setBuffer();
        vb->drawRange(LLRender::TRIANGLES, 0, static_cast<U32>(layer.vertices.size()) - 1,
                      static_cast<U32>(layer.indices.size()), 0);
    }

    gUIProgram.unbind();
    gGL.popMatrix();
}

} // namespace hybridworld::inrealm
