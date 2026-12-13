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

void InRealmTerrainRenderer::renderAllLayers(const std::array<float, 3>& camera_pos) {
    if (built_layers_.empty()) {
        return;
    }

    if (!gUIProgram.mProgramObject) {
        return;
    }

    static bool logged_once = false;
    if (!logged_once && !built_layers_[0].vertices.empty()) {
        logged_once = true;
        const auto& v0 = built_layers_[0].vertices[0];
        LL_INFOS("InRealm") << "Terrain renderAllLayers: layers=" << built_layers_.size()
                            << " verts=" << built_layers_[0].vertices.size()
                            << " indices=" << built_layers_[0].indices.size()
                            << " v0=(" << v0.position[0] << "," << v0.position[1] << "," << v0.position[2] << ")"
                            << " cam=(" << camera_pos[0] << "," << camera_pos[1] << "," << camera_pos[2] << ")"
                            << LL_ENDL;
    }

    LLGLState blend_state(GL_BLEND, GL_FALSE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    LLGLDepthTest depth_test(GL_TRUE, GL_TRUE, GL_LEQUAL);
    // Do NOT write alpha channel into mRT->screen: in SL's HDR pipeline alpha stores glow/emissive!
    gGL.setColorMask(true, false);

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);

    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull()) {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep, true);
    } else {
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);
    }

    LLVector3 sun_dir(0.45f, 0.35f, 0.82f);
    LLColor4 sun_diffuse(1.0f, 0.96f, 0.90f, 1.0f);
    LLColor4 ambient(0.38f, 0.42f, 0.48f, 1.0f);
    if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky()) {
        sun_dir = sky->getSunDirection();
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
        ambient = sky->getTotalAmbient();
    }

    // sRGB -> linear albedo conversion so colors stay rich inside SL's HDR linear buffer
    auto srgbToLinear = [](float c) -> float {
        return std::pow(std::clamp(c, 0.0f, 1.0f), 2.2f);
    };
    const LLVector3 sand_rgb(srgbToLinear(0.84f), srgbToLinear(0.75f), srgbToLinear(0.55f));
    const LLVector3 grass_rgb(srgbToLinear(0.24f), srgbToLinear(0.52f), srgbToLinear(0.20f));
    const LLVector3 rock_rgb(srgbToLinear(0.42f), srgbToLinear(0.40f), srgbToLinear(0.38f));

    // Normalize sun direction and derive safe linear lighting (prevents HDR blowout/bloom)
    LLVector3 sun_dir_norm = sun_dir;
    if (sun_dir_norm.magVecSquared() > 1e-6f) {
        sun_dir_norm.normVec();
    } else {
        sun_dir_norm.setVec(0.45f, 0.35f, 0.82f);
        sun_dir_norm.normVec();
    }
    const LLColor3 amb_lin(
        std::clamp(ambient.mV[VRED] * 0.38f, 0.16f, 0.42f),
        std::clamp(ambient.mV[VGREEN] * 0.38f, 0.16f, 0.42f),
        std::clamp(ambient.mV[VBLUE] * 0.38f, 0.18f, 0.46f)
    );
    const LLColor3 sun_lin(
        std::clamp(sun_diffuse.mV[VRED] * 0.85f, 0.45f, 0.95f),
        std::clamp(sun_diffuse.mV[VGREEN] * 0.85f, 0.42f, 0.90f),
        std::clamp(sun_diffuse.mV[VBLUE] * 0.85f, 0.38f, 0.85f)
    );

    for (const auto& layer : built_layers_) {
        if (layer.vertices.empty() || layer.indices.empty()) {
            continue;
        }

        // Precompute linear vertex colors with clear directional shading
        std::vector<LLColor4U> colors(layer.vertices.size());
        for (size_t i = 0; i < layer.vertices.size(); ++i) {
            const auto& v = layer.vertices[i];
            const LLVector3 n(v.normal[0], v.normal[1], v.normal[2]);
            const float w_sand = v.material_weights[0];
            const float w_grass = v.material_weights[1];
            const float w_rock = v.material_weights[2];

            LLVector3 albedo = sand_rgb * w_sand + grass_rgb * w_grass + rock_rgb * w_rock;
            const float ndotl = llmax(0.0f, n * sun_dir_norm);
            const float hemi = 0.72f + 0.28f * std::clamp(n.mV[VZ], 0.0f, 1.0f);

            LLColor4 lit(
                albedo.mV[VX] * (amb_lin.mV[VRED] * hemi + sun_lin.mV[VRED] * ndotl),
                albedo.mV[VY] * (amb_lin.mV[VGREEN] * hemi + sun_lin.mV[VGREEN] * ndotl),
                albedo.mV[VZ] * (amb_lin.mV[VBLUE] * hemi + sun_lin.mV[VBLUE] * ndotl),
                1.0f
            );
            lit.mV[VRED]   = std::clamp(lit.mV[VRED], 0.0f, 0.90f);
            lit.mV[VGREEN] = std::clamp(lit.mV[VGREEN], 0.0f, 0.90f);
            lit.mV[VBLUE]  = std::clamp(lit.mV[VBLUE], 0.0f, 0.90f);
            colors[i] = LLColor4U(lit);
        }

        gGL.begin(LLRender::TRIANGLES);
        for (size_t i = 0; i + 2 < layer.indices.size(); i += 3) {
            for (int k = 0; k < 3; ++k) {
                const uint32_t idx = layer.indices[i + k];
                const auto& v = layer.vertices[idx];
                gGL.color4ubv(colors[idx].mV);
                gGL.texCoord2f(0.5f, 0.5f);
                gGL.vertex3f(v.position[0], v.position[1], v.position[2]);
            }
        }
        gGL.end();
    }

    gGL.flush();
    gUIProgram.unbind();
    gGL.popMatrix();
}

} // namespace hybridworld::inrealm
