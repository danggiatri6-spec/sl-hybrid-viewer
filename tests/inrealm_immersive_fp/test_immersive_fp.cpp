#include "inrealm_immersive_fp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

using hybridworld::inrealm::ImmersiveFPInput;
using hybridworld::inrealm::ImmersiveFPOutput;
using hybridworld::inrealm::ImmersiveFPSettings;
using hybridworld::inrealm::ImmersiveFPVec3;
using hybridworld::inrealm::InRealmImmersiveFP;
using hybridworld::inrealm::isHeadAttachmentPoint;

namespace
{
int g_failures = 0;

void check(bool condition, const std::string& name)
{
    if (condition)
    {
        std::printf("PASS: %s\n", name.c_str());
    }
    else
    {
        std::printf("FAIL: %s\n", name.c_str());
        ++g_failures;
    }
}

bool near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

ImmersiveFPInput baseInput()
{
    ImmersiveFPInput in;
    in.dt = 1.f / 60.f;
    in.time_seconds = 0.f;
    in.active = true;
    in.on_ground = true;
    in.forward = ImmersiveFPVec3(1.f, 0.f, 0.f);
    in.up = ImmersiveFPVec3(0.f, 0.f, 1.f);
    in.base_fov_rad = 1.13f;
    return in;
}

ImmersiveFPSettings enabledSettings()
{
    ImmersiveFPSettings s;
    s.enabled = true;
    return s;
}
} // namespace

int main()
{
    // --- Disabled / inactive restoring native neutral state -----------------
    {
        InRealmImmersiveFP core;
        ImmersiveFPInput in = baseInput();
        ImmersiveFPSettings s = enabledSettings();
        s.enabled = false;
        in.velocity_agent = ImmersiveFPVec3(3.2f, 1.0f, 0.f);

        const ImmersiveFPOutput out = core.update(in, s);
        check(!out.active, "disabled module returns inactive");
        check(near(out.fov_rad, in.base_fov_rad), "disabled module returns base FOV unchanged");
        check(near(out.fov_kick_rad, 0.f), "disabled module has zero FOV kick");
        check(near(out.roll_rad, 0.f), "disabled module has zero roll");
        check(near(out.position_offset.x, 0.f) && near(out.position_offset.y, 0.f) &&
              near(out.position_offset.z, 0.f), "disabled module has zero position offset");
        check(!out.footstep && !out.collapse_head_bone, "disabled module triggers no footstep/head collapse");
    }

    // --- Head forward nudge, breathing and motion strength ------------------
    {
        InRealmImmersiveFP core;
        ImmersiveFPInput in = baseInput();
        ImmersiveFPSettings s = enabledSettings();
        s.motion_strength = 0.5f;
        s.head_forward_m = 0.05f;

        ImmersiveFPOutput out = core.update(in, s);
        check(out.active, "active module reports active");
        check(near(out.position_offset.x, 0.05f), "head forward offset applied along forward");
        check(near(out.position_offset.z, 0.f, 1e-5f), "breath is zero at t=0");

        in.time_seconds = (3.14159265358979f / 2.f) / 1.6f;
        out = core.update(in, s);
        check(near(out.position_offset.z, 0.005f * 0.5f), "breathing scaled by motion strength");

        s.head_forward_m = 0.5f; // must clamp to 0.10 m
        s.motion_strength = 0.f;
        out = core.update(in, s);
        check(near(out.position_offset.x, 0.10f), "head forward offset clamps to 10 cm");
        check(near(out.position_offset.z, 0.f), "motion strength 0 removes breathing/bob");
        check(near(out.roll_rad, 0.f), "motion strength 0 removes strafe roll");
        check(out.fov_kick_rad >= 0.f, "motion strength 0 keeps dynamic FOV capability");

        // Invalid basis => clean neutral fallback.
        ImmersiveFPInput bad = baseInput();
        bad.forward = ImmersiveFPVec3(0.f, 0.f, 0.f);
        out = core.update(bad, enabledSettings());
        check(!out.active && near(out.fov_rad, bad.base_fov_rad) && near(out.position_offset.x, 0.f),
              "degenerate camera basis falls back to neutral base FOV");
    }

    // --- Walk phase, bob and footsteps --------------------------------------
    {
        InRealmImmersiveFP core;
        ImmersiveFPInput in = baseInput();
        ImmersiveFPSettings s = enabledSettings();
        s.motion_strength = 1.0f;
        s.head_forward_m = 0.f;
        in.velocity_agent = ImmersiveFPVec3(3.2f, 0.f, 0.f);

        int steps = 0;
        bool saw_left = false;
        bool saw_right = false;
        bool last_left = false;
        bool alternating = true;
        float prev_phase = 0.f;
        bool phase_monotonic = true;
        float max_vertical = 0.f;
        float max_horizontal = 0.f;

        for (int i = 0; i < 300; ++i)
        {
            in.dt = 1.f / 60.f;
            in.time_seconds = i / 60.f;
            const ImmersiveFPOutput out = core.update(in, s);
            if (out.walk_phase < prev_phase - 1e-6f)
            {
                phase_monotonic = false;
            }
            prev_phase = out.walk_phase;
            max_vertical = std::max(max_vertical, std::fabs(out.position_offset.z));
            max_horizontal = std::max(max_horizontal, std::fabs(out.position_offset.y));
            if (out.footstep)
            {
                ++steps;
                if (steps > 1 && out.footstep_left == last_left)
                {
                    alternating = false;
                }
                last_left = out.footstep_left;
                saw_left = saw_left || out.footstep_left;
                saw_right = saw_right || !out.footstep_left;
            }
        }
        check(phase_monotonic, "walk phase advances monotonically while walking");
        check(steps >= 6, "footsteps trigger multiple times over 5s of walking");
        check(saw_left && saw_right, "footsteps alternate left and right");
        check(alternating, "consecutive footsteps alternate feet");
        check(max_vertical > 0.020f && max_vertical <= 0.022f + 0.005f + 1e-4f,
              "vertical walk bob + breathing within design amplitude");
        check(max_horizontal > 0.010f && max_horizontal <= 0.014f + 1e-4f, "horizontal walk bob within design amplitude");

        // Confirmed walking should kick FOV, but never exceed base + 0.09 rad.
        const ImmersiveFPOutput moving = core.update(in, s);
        check(moving.fov_kick_rad > 0.02f && moving.fov_kick_rad <= 0.09f + 1e-5f,
              "walking/run speed produces bounded dynamic FOV kick");
        check(moving.fov_rad > in.base_fov_rad && moving.fov_rad <= in.base_fov_rad + 0.09f + 1e-5f,
              "effective FOV stays within 65->70 degree design range");

        // Stop: phase resets, no footsteps, roll/FOV decay back to neutral.
        in.velocity_agent = ImmersiveFPVec3(0.f, 0.f, 0.f);
        float final_kick = moving.fov_kick_rad;
        bool stopped_step = false;
        for (int i = 0; i < 180; ++i)
        {
            const ImmersiveFPOutput out = core.update(in, s);
            stopped_step = stopped_step || out.footstep;
            if (i == 0)
            {
                check(near(out.walk_phase, 0.f), "stopping resets walk phase");
            }
            final_kick = out.fov_kick_rad;
        }
        check(!stopped_step, "stopped movement fires no footstep");
        check(final_kick < 0.002f, "FOV kick returns to base after stopping");
        check(near(core.currentRoll(), 0.f, 0.002f), "roll returns to zero after stopping");
    }

    // --- Strafe roll ---------------------------------------------------------
    {
        InRealmImmersiveFP core;
        ImmersiveFPInput in = baseInput();
        ImmersiveFPSettings s = enabledSettings();
        s.motion_strength = 1.0f;
        s.head_forward_m = 0.f;
        in.velocity_agent = ImmersiveFPVec3(0.f, 2.f, 0.f); // left is +Y

        ImmersiveFPOutput out;
        for (int i = 0; i < 120; ++i)
        {
            out = core.update(in, s);
        }
        check(out.roll_rad > 0.014f && out.roll_rad <= 0.026f + 1e-4f,
              "strafe-left produces bounded positive roll");

        in.velocity_agent = ImmersiveFPVec3(0.f, -20.f, 0.f);
        for (int i = 0; i < 120; ++i)
        {
            out = core.update(in, s);
        }
        check(out.roll_rad < -0.020f && out.roll_rad >= -0.026f - 1e-4f,
              "hard strafe-right roll clamps to max 1.5 degrees");

        // Strength 0.5 halves the roll.
        s.motion_strength = 0.5f;
        in.velocity_agent = ImmersiveFPVec3(0.f, 2.f, 0.f);
        for (int i = 0; i < 120; ++i)
        {
            out = core.update(in, s);
        }
        check(out.roll_rad > 0.006f && out.roll_rad < 0.010f,
              "roll amplitude scales with motion strength");
    }

    // --- Airborne / sitting / flying and local footsteps switch --------------
    {
        InRealmImmersiveFP core;
        ImmersiveFPInput in = baseInput();
        ImmersiveFPSettings s = enabledSettings();
        in.velocity_agent = ImmersiveFPVec3(4.f, 0.f, 0.f);

        ImmersiveFPOutput out;
        for (int i = 0; i < 60; ++i)
        {
            in.flying = true;
            in.on_ground = false;
            out = core.update(in, s);
        }
        check(near(out.walk_phase, 0.f), "flying suspends walk phase");
        check(!out.footstep, "flying produces no footsteps");
        check(near(out.fov_kick_rad, 0.f), "flying does not apply running FOV kick");

        in.flying = false;
        in.on_ground = true;
        in.sitting = true;
        for (int i = 0; i < 60; ++i)
        {
            out = core.update(in, s);
        }
        check(near(out.walk_phase, 0.f) && !out.footstep, "sitting suspends bob and footsteps");

        in.sitting = false;
        in.on_ground = true;
        s.footsteps = false;
        bool any_step = false;
        for (int i = 0; i < 300; ++i)
        {
            out = core.update(in, s);
            any_step = any_step || out.footstep;
        }
        check(!any_step, "footsteps toggle off suppresses local footstep triggers");
        check(out.fov_kick_rad > 0.f, "dynamic FOV still works when footsteps are off");

        s.footsteps = true;
        s.dynamic_fov = false;
        in.dt = 0.1f;
        in.velocity_agent = ImmersiveFPVec3(5.f, 0.f, 0.f);
        for (int i = 0; i < 60; ++i)
        {
            out = core.update(in, s);
        }
        check(near(out.fov_kick_rad, 0.f), "dynamic FOV toggle off removes kick");
        check(out.walk_phase > 0.f, "walking still advances when dynamic FOV is off");

        s.collapse_mesh_head = false;
        out = core.update(in, s);
        check(!out.collapse_head_bone, "mesh head collapse flag follows setting");
    }

    // --- Reset clears all residual state -------------------------------------
    {
        InRealmImmersiveFP core;
        ImmersiveFPInput in = baseInput();
        ImmersiveFPSettings s = enabledSettings();
        s.motion_strength = 1.0f;
        in.velocity_agent = ImmersiveFPVec3(4.f, 2.f, 0.f);
        for (int i = 0; i < 60; ++i)
        {
            core.update(in, s);
        }
        check(core.walkPhase() > 0.f && std::fabs(core.currentRoll()) > 0.f && core.currentFovOffset() > 0.f,
              "active motion populates internal state");
        core.reset();
        check(near(core.walkPhase(), 0.f) && near(core.currentRoll(), 0.f) && near(core.currentFovOffset(), 0.f),
              "reset() clears phase, roll and FOV offset");

        // Disabled update after active also resets everything.
        for (int i = 0; i < 60; ++i)
        {
            core.update(in, s);
        }
        s.enabled = false;
        const ImmersiveFPOutput out = core.update(in, s);
        check(!out.active && near(out.roll_rad, 0.f) && near(out.fov_kick_rad, 0.f),
              "turning master switch off yields native neutral output");
        check(near(core.walkPhase(), 0.f) && near(core.currentRoll(), 0.f) && near(core.currentFovOffset(), 0.f),
              "turning master switch off clears internal residuals");
    }

    // --- dt clamping avoids huge jump after a hitch --------------------------
    {
        InRealmImmersiveFP core;
        ImmersiveFPInput in = baseInput();
        ImmersiveFPSettings s = enabledSettings();
        in.velocity_agent = ImmersiveFPVec3(3.2f, 0.f, 0.f);
        in.dt = 5.0f; // clamp to 0.1 s
        const ImmersiveFPOutput out = core.update(in, s);
        check(out.walk_phase <= 1.01f, "long frame dt is clamped to 0.1s");
        check(!out.footstep, "clamped dt does not fire a spurious first frame footstep");
    }

    // --- Head attachment point classification -------------------------------
    {
        const int head_ids[] = {2, 11, 12, 13, 14, 15, 16, 17, 39, 47, 48, 49, 50, 51, 52};
        bool all_head = true;
        for (int id : head_ids)
        {
            all_head = all_head && isHeadAttachmentPoint(id);
        }
        check(all_head, "all standard head/neck attachment ids are classified as head");

        const int body_ids[] = {1, 3, 4, 5, 6, 10, 18, 19, 20, 21, 30, 31, 32, 33, 34, 35, 36, 37, 38, 40, 41, 42, 43, 44, 45, 46, 53};
        bool no_body = true;
        for (int id : body_ids)
        {
            no_body = no_body && !isHeadAttachmentPoint(id);
        }
        check(no_body, "chest/shoulder/arm/hand/pelvis/HUD attachment ids are kept visible");
        check(!isHeadAttachmentPoint(-1) && !isHeadAttachmentPoint(0), "invalid attachment ids are not head");
    }

    if (g_failures != 0)
    {
        std::printf("%d FAILURES\n", g_failures);
        return 1;
    }
    std::printf("ALL IMMERSIVE FP PURE TESTS PASSED\n");
    return 0;
}