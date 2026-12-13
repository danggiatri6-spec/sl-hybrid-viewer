#include "llviewerprecompiledheaders.h"
#include "inrealm_water_renderer.h"

#include "llgl.h"
#include "llglslshader.h"
#include "llrender.h"
#include "llenvironment.h"
#include "llvertexbuffer.h"
#include "llviewertexture.h"
#include <algorithm>
#include <cmath>

namespace hybridworld::inrealm {

void InRealmWaterRenderer::upsertWaterLayer(const WaterLayerSpec& spec) {
    for (auto& existing : layers_) {
        if (existing.scene_id == spec.scene_id) {
            existing = spec;
            return;
        }
    }
    layers_.push_back(spec);
}

void InRealmWaterRenderer::removeWaterLayer(const std::string& scene_id) {
    layers_.erase(
        std::remove_if(layers_.begin(), layers_.end(),
                       [&](const WaterLayerSpec& w) { return w.scene_id == scene_id; }),
        layers_.end()
    );
}

void InRealmWaterRenderer::clearAll() {
    layers_.clear();
}

void InRealmWaterRenderer::renderWaterLayers(double elapsed_seconds, const std::array<float, 3>& /*camera_pos*/) {
    if (layers_.empty()) {
        return;
    }

    if (!gUIProgram.mProgramObject) {
        return;
    }

    LLGLState blend_state(GL_BLEND, GL_TRUE);
    LLGLState cull_state(GL_CULL_FACE, GL_FALSE);
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
    LLGLDepthTest depth_test(GL_TRUE, GL_FALSE, GL_LEQUAL);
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

    LLColor4 sun_diffuse(1.0f, 0.96f, 0.90f, 1.0f);
    if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky()) {
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
    }

    for (const auto& water : layers_) {
        constexpr uint32_t kGrid = 32;
        const float half_x = water.size_meters[0] * 0.5f;
        const float half_y = water.size_meters[1] * 0.5f;
        const float base_z = water.anchor_position[2] + water.local_water_level_offset;

        std::vector<LLVector3> positions(kGrid * kGrid);
        std::vector<LLColor4U> colors(kGrid * kGrid);

        const float t = static_cast<float>(elapsed_seconds);
        for (uint32_t y = 0; y < kGrid; ++y) {
            const float v = static_cast<float>(y) / static_cast<float>(kGrid - 1);
            const float wy = (water.anchor_position[1] - half_y) + v * water.size_meters[1];

            for (uint32_t x = 0; x < kGrid; ++x) {
                const float u = static_cast<float>(x) / static_cast<float>(kGrid - 1);
                const float wx = (water.anchor_position[0] - half_x) + u * water.size_meters[0];

                const float edge_u = 1.0f - std::abs(u * 2.0f - 1.0f);
                const float edge_v = 1.0f - std::abs(v * 2.0f - 1.0f);
                const float depth_factor = std::clamp(std::min(edge_u, edge_v) * 3.0f, 0.0f, 1.0f);

                const float phase1 = (wx * water.flow_direction[0] + wy * water.flow_direction[1]) * 0.25f * water.wave_frequency + t * 2.1f;
                const float phase2 = (wx * -0.4f + wy * 0.85f) * 0.35f * water.wave_frequency + t * 1.6f;
                const float wave_h = (std::sin(phase1) * 0.6f + std::cos(phase2) * 0.4f);
                const float wz = base_z + wave_h * water.wave_amplitude * depth_factor;

                const uint32_t idx = y * kGrid + x;
                positions[idx] = LLVector3(wx, wy, wz);

                // Linear-space tropical water shading to prevent HDR blowout/bloom
                const float shimmer = 0.85f + 0.15f * wave_h;
                LLColor4 c;
                for (int ch = 0; ch < 3; ++ch) {
                    const float base_srgb = water.shallow_color[ch] * (1.0f - depth_factor) + water.deep_color[ch] * depth_factor;
                    const float base_lin = std::pow(std::clamp(base_srgb, 0.0f, 1.0f), 2.2f);
                    const float sun_term = std::clamp(sun_diffuse.mV[ch] * 0.45f, 0.25f, 0.55f);
                    c.mV[ch] = std::clamp(base_lin * (0.45f + sun_term) * shimmer, 0.0f, 0.68f);
                }
                const float alpha = water.shallow_color[3] * (1.0f - depth_factor) + water.deep_color[3] * depth_factor;
                c.mV[VALPHA] = std::clamp(alpha, 0.35f, 0.78f);
                colors[idx] = LLColor4U(c);
            }
        }

        gGL.begin(LLRender::TRIANGLES);
        for (uint32_t y = 0; y + 1 < kGrid; ++y) {
            for (uint32_t x = 0; x + 1 < kGrid; ++x) {
                const uint32_t i0 = y * kGrid + x;
                const uint32_t i1 = i0 + 1;
                const uint32_t i2 = (y + 1) * kGrid + x;
                const uint32_t i3 = i2 + 1;
                const uint32_t tris[6] = {i0, i1, i2, i1, i3, i2};
                for (uint32_t idx : tris) {
                    gGL.color4ubv(colors[idx].mV);
                    gGL.texCoord2f(0.5f, 0.5f);
                    gGL.vertex3fv(positions[idx].mV);
                }
            }
        }
        gGL.end();
    }

    gGL.flush();
    gUIProgram.unbind();
    gGL.popMatrix();
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

} // namespace hybridworld::inrealm
