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

void InRealmWaterRenderer::renderWaterLayers(double elapsed_seconds, const std::array<float, 3>& camera_pos) {
    if (layers_.empty() || !gUIProgram.mProgramObject) {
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

    LLVector3 sun_dir(0.45f, 0.35f, 0.82f);
    LLColor4 sun_diffuse(1.0f, 0.96f, 0.90f, 1.0f);
    LLColor4 sky_haze(0.34f, 0.56f, 0.72f, 1.0f);
    if (LLSettingsSky::ptr_t sky = LLEnvironment::instance().getCurrentSky()) {
        sun_dir = sky->getSunDirection();
        sun_diffuse = LLColor4(sky->getSunDiffuse(), 1.0f);
        sky_haze = sky->getHazeColor();
    }
    if (sun_dir.magVecSquared() > 1e-6f) {
        sun_dir.normVec();
    } else {
        sun_dir.setVec(0.45f, 0.35f, 0.82f);
        sun_dir.normVec();
    }

    // Drive ocean horizon & Fresnel reflections directly from SL's live EEP sky
    // so SL land/objects/avatars and InRealm water always match any sky preset.
    const std::array<float, 3> horizon_rgb{
        std::clamp(sky_haze.mV[VRED] * 0.55f, 0.04f, 0.62f),
        std::clamp(sky_haze.mV[VGREEN] * 0.55f, 0.05f, 0.65f),
        std::clamp(sky_haze.mV[VBLUE] * 0.55f, 0.08f, 0.72f),
    };
    const std::array<float, 3> shallow_rgb{0.10f, 0.56f, 0.62f};
    const std::array<float, 3> deep_rgb{0.04f, 0.22f, 0.44f};
    const std::array<float, 3> crest_rgb{0.62f, 0.82f, 0.92f};

    const float t = static_cast<float>(elapsed_seconds);

    for (const auto& water : layers_) {
        // Expansive ocean (at least 512m x 512m) centered on the island anchor
        const float ocean_half_x = std::max(water.size_meters[0] * 0.5f, 256.0f);
        const float ocean_half_y = std::max(water.size_meters[1] * 0.5f, 256.0f);
        const float island_radius = std::max(water.size_meters[0], water.size_meters[1]) * 0.48f;
        const float base_z = water.anchor_position[2] + water.local_water_level_offset;

        // Non-uniform grid: dense waves around the island, smoothly stretching to horizon
        constexpr uint32_t kGrid = 48;
        std::vector<LLVector3> positions(kGrid * kGrid);
        std::vector<LLColor4U> colors(kGrid * kGrid);

        for (uint32_t y = 0; y < kGrid; ++y) {
            const float sv = (static_cast<float>(y) / static_cast<float>(kGrid - 1)) * 2.0f - 1.0f;
            // Signed cubic warp concentrates vertices near the island/camera while reaching 256m out
            const float wy = water.anchor_position[1] + sv * (0.28f + 0.72f * sv * sv) * ocean_half_y;

            for (uint32_t x = 0; x < kGrid; ++x) {
                const float su = (static_cast<float>(x) / static_cast<float>(kGrid - 1)) * 2.0f - 1.0f;
                const float wx = water.anchor_position[0] + su * (0.28f + 0.72f * su * su) * ocean_half_x;

                const float dx_i = wx - water.anchor_position[0];
                const float dy_i = wy - water.anchor_position[1];
                const float dist_i = std::sqrt(dx_i * dx_i + dy_i * dy_i);

                // Radial depth: turquoise shallows around island -> sapphire deep ocean
                const float depth_factor = std::clamp((dist_i - island_radius * 0.55f) / (island_radius * 1.1f), 0.0f, 1.0f);
                // Horizon fade blends outer ocean cleanly into the sky dome
                const float dist_norm = std::clamp(dist_i / std::max(ocean_half_x, ocean_half_y), 0.0f, 1.0f);
                const float horizon_blend = std::pow(std::clamp((dist_norm - 0.35f) / 0.65f, 0.0f, 1.0f), 1.4f);

                const float fx = water.flow_direction[0];
                const float fy = water.flow_direction[1];
                const float wf = std::max(water.wave_frequency, 0.6f);
                const float wa = std::clamp(water.wave_amplitude, 0.08f, 0.40f);

                const float p1 = (wx * fx + wy * fy) * 0.22f * wf + t * 1.85f;
                const float p2 = (wx * -0.55f + wy * 0.83f) * 0.31f * wf + t * 1.35f;
                const float p3 = (wx * 0.78f - wy * 0.62f) * 0.14f * wf - t * 0.95f;
                const float wave_raw = std::sin(p1) * 0.48f + std::cos(p2) * 0.32f + std::sin(p3) * 0.20f;
                const float wave_atten = (1.0f - horizon_blend * 0.7f);
                const float wz = base_z + wave_raw * wa * wave_atten;

                // Approximate surface normal for crisp sun glint on waves
                const float dwdx = (std::cos(p1) * 0.48f * 0.22f * fx - std::sin(p2) * 0.32f * 0.31f * -0.55f) * wf * wa * wave_atten;
                const float dwdy = (std::cos(p1) * 0.48f * 0.22f * fy - std::sin(p2) * 0.32f * 0.31f * 0.83f) * wf * wa * wave_atten;
                LLVector3 n(-dwdx, -dwdy, 1.0f);
                n.normVec();

                LLVector3 view_dir(camera_pos[0] - wx, camera_pos[1] - wy, camera_pos[2] - wz);
                if (view_dir.magVecSquared() > 1e-6f) {
                    view_dir.normVec();
                } else {
                    view_dir.setVec(0.0f, 0.0f, 1.0f);
                }

                // Fresnel makes far water reflect more sky; near water shows turquoise shallows
                const float ndotv = std::clamp(n * view_dir, 0.0f, 1.0f);
                const float fresnel = std::pow(1.0f - ndotv, 3.0f);
                const float crest = std::clamp((wave_raw - 0.30f) * 1.4f, 0.0f, 1.0f);

                LLVector3 half_vec = view_dir + sun_dir;
                float spec = 0.0f;
                if (half_vec.magVecSquared() > 1e-6f) {
                    half_vec.normVec();
                    spec = std::pow(std::clamp(n * half_vec, 0.0f, 1.0f), 28.0f) * 0.42f * (1.0f - horizon_blend * 0.5f);
                }

                const float sun_scale = std::clamp((sun_diffuse.mV[VRED] + sun_diffuse.mV[VGREEN] + sun_diffuse.mV[VBLUE]) * 0.28f, 0.45f, 0.95f);

                LLColor4 c;
                for (int ch = 0; ch < 3; ++ch) {
                    float col = shallow_rgb[ch] * (1.0f - depth_factor) + deep_rgb[ch] * depth_factor;
                    col = col * (1.0f - crest * 0.32f) + crest_rgb[ch] * (crest * 0.32f);
                    col *= sun_scale;
                    col = col * (1.0f - fresnel * 0.50f) + horizon_rgb[ch] * (fresnel * 0.50f);
                    col = col * (1.0f - horizon_blend * 0.78f) + horizon_rgb[ch] * (horizon_blend * 0.78f);
                    col += spec * std::clamp(sun_diffuse.mV[ch], 0.5f, 1.0f);
                    c.mV[ch] = std::clamp(col, 0.0f, 0.78f);
                }
                // Semi-transparent near shore, richer toward deep sea, softly faded at far rim
                const float base_alpha = 0.72f * (1.0f - depth_factor) + 0.88f * depth_factor;
                c.mV[VALPHA] = std::clamp(base_alpha * (1.0f - horizon_blend * 0.22f), 0.55f, 0.90f);

                const uint32_t idx = y * kGrid + x;
                positions[idx] = LLVector3(wx, wy, wz);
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
