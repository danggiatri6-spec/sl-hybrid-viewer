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

    gGL.matrixMode(LLRender::MM_MODELVIEW);
    gGL.pushMatrix();
    gGL.loadMatrix(gGLModelView);

    gUIProgram.bind();
    if (LLViewerFetchedTexture::sWhiteImagep.notNull()) {
        gGL.getTexUnit(0)->bind(LLViewerFetchedTexture::sWhiteImagep);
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

        const U32 mask = LLVertexBuffer::MAP_VERTEX | LLVertexBuffer::MAP_COLOR | LLVertexBuffer::MAP_TEXCOORD0;
        LLPointer<LLVertexBuffer> vb = new LLVertexBuffer(mask);
        const uint32_t vert_count = kGrid * kGrid;
        const uint32_t idx_count = (kGrid - 1) * (kGrid - 1) * 6;

        if (!vb->allocateBuffer(vert_count, idx_count)) {
            continue;
        }

        LLStrider<LLVector3> pos_strider;
        LLStrider<LLColor4U> col_strider;
        LLStrider<LLVector2> uv_strider;
        LLStrider<U16> idx_strider;

        vb->getVertexStrider(pos_strider);
        vb->getColorStrider(col_strider);
        vb->getTexCoord0Strider(uv_strider);
        vb->getIndexStrider(idx_strider);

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
                const float wz = base_z + (std::sin(phase1) * 0.6f + std::cos(phase2) * 0.4f) * water.wave_amplitude * depth_factor;

                const uint32_t idx = y * kGrid + x;
                pos_strider[idx] = LLVector3(wx, wy, wz);
                uv_strider[idx] = LLVector2(u, v);

                LLColor4 c;
                for (int ch = 0; ch < 4; ++ch) {
                    c.mV[ch] = water.shallow_color[ch] * (1.0f - depth_factor) + water.deep_color[ch] * depth_factor;
                }
                c.mV[VRED] *= (0.55f + 0.45f * sun_diffuse.mV[VRED]);
                c.mV[VGREEN] *= (0.55f + 0.45f * sun_diffuse.mV[VGREEN]);
                c.mV[VBLUE] *= (0.55f + 0.45f * sun_diffuse.mV[VBLUE]);
                c.clamp();
                col_strider[idx] = LLColor4U(c);
            }
        }

        uint32_t out_i = 0;
        for (uint32_t y = 0; y + 1 < kGrid; ++y) {
            for (uint32_t x = 0; x + 1 < kGrid; ++x) {
                U16 i0 = static_cast<U16>(y * kGrid + x);
                U16 i1 = static_cast<U16>(i0 + 1);
                U16 i2 = static_cast<U16>((y + 1) * kGrid + x);
                U16 i3 = static_cast<U16>(i2 + 1);
                idx_strider[out_i++] = i0;
                idx_strider[out_i++] = i1;
                idx_strider[out_i++] = i2;
                idx_strider[out_i++] = i1;
                idx_strider[out_i++] = i3;
                idx_strider[out_i++] = i2;
            }
        }

        vb->unmapBuffer();
        vb->setBuffer();
        vb->drawRange(LLRender::TRIANGLES, 0, vert_count - 1, idx_count, 0);
    }

    gUIProgram.unbind();
    gGL.popMatrix();
    gGL.setSceneBlendType(LLRender::BT_ALPHA);
}

} // namespace hybridworld::inrealm
