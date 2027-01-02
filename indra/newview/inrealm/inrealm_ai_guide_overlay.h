#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_set>
#include <vector>

#include "llbutton.h"
#include "llcheckboxctrl.h"
#include "llfloater.h"
#include "llfloaterreg.h"
#include "llfontgl.h"
#include "llgl.h"
#include "llpanel.h"
#include "llrect.h"
#include "llrender2dutils.h"
#include "lltabcontainer.h"
#include "lltimer.h"
#include "lluictrl.h"
#include "llview.h"
#include "v4color.h"

namespace inrealm
{

class InRealmAiGuideOverlay
{
public:
    struct GuideStep
    {
        std::string floater;
        std::string control;
        std::string action; // "click", "select_tab", "highlight_only"
        std::string tip;
    };

    static InRealmAiGuideOverlay* getInstance()
    {
        static InRealmAiGuideOverlay sInstance;
        return &sInstance;
    }

    void setPendingSteps(const std::vector<GuideStep>& steps)
    {
        mPendingSteps = steps;
        updateAiFloaterButtons();
    }

    bool hasPendingSteps() const
    {
        return !mPendingSteps.empty();
    }

    bool isActive() const
    {
        return mPhase != Phase::IDLE;
    }

    void startGuide(bool demo_mode)
    {
        if (mPendingSteps.empty())
        {
            return;
        }
        mSteps = mPendingSteps;
        mDemoMode = demo_mode;
        mStepIndex = 0;
        mActionExecuted = false;
        mHasCursorPos = false;
        beginCurrentStep();
        updateAiFloaterButtons();
    }

    void stop()
    {
        mPhase = Phase::IDLE;
        mSteps.clear();
        mStepIndex = 0;
        mActionExecuted = false;
        updateAiFloaterButtons();
    }

    void updateAiFloaterButtons() const
    {
        LLFloater* fl = LLFloaterReg::findInstance("inrealm_ai");
        if (!fl) return;
        const bool has_steps = !mPendingSteps.empty();
        const bool active = isActive();
        if (auto* btn = fl->findChild<LLButton>("btn_ai_guide_show"))
        {
            btn->setEnabled(has_steps && !active);
        }
        if (auto* btn = fl->findChild<LLButton>("btn_ai_guide_demo"))
        {
            btn->setEnabled(has_steps && !active);
        }
        if (auto* btn = fl->findChild<LLButton>("btn_ai_guide_stop"))
        {
            btn->setEnabled(active);
        }
    }

    void draw()
    {
        if (mPhase == Phase::IDLE || mStepIndex >= mSteps.size())
        {
            return;
        }

        const GuideStep& step = mSteps[mStepIndex];
        LLRect target_rect;
        if (!resolveTargetScreenRect(step, target_rect))
        {
            // Target control not visible/found: skip gracefully after a brief grace window
            if (mPhaseTimer.getElapsedTimeF32() > 0.4f)
            {
                advanceStep();
            }
            return;
        }

        const F32 target_x = (F32)target_rect.getCenterX();
        const F32 target_y = (F32)target_rect.getCenterY();

        if (!mHasCursorPos)
        {
            mStartX = target_x - 140.f;
            mStartY = target_y - 90.f;
            mCurX = mStartX;
            mCurY = mStartY;
            mHasCursorPos = true;
        }

        const F32 elapsed = mPhaseTimer.getElapsedTimeF32();
        const F32 move_dur = 1.15f;
        const F32 highlight_dur = mDemoMode ? 1.60f : 3.20f;
        const F32 click_dur = 0.65f;
        const F32 post_wait_dur = 1.30f;

        if (mPhase == Phase::MOVING)
        {
            F32 t = std::min(1.f, elapsed / move_dur);
            // Smooth cubic ease-out
            F32 ease = 1.f - std::pow(1.f - t, 3.f);
            mCurX = mStartX + (target_x - mStartX) * ease;
            mCurY = mStartY + (target_y - mStartY) * ease;
            if (t >= 1.f)
            {
                mPhase = Phase::HIGHLIGHTING;
                mPhaseTimer.reset();
            }
        }
        else if (mPhase == Phase::HIGHLIGHTING)
        {
            mCurX = target_x;
            mCurY = target_y;
            if (elapsed >= highlight_dur)
            {
                if (mDemoMode)
                {
                    mPhase = Phase::CLICKING;
                    mPhaseTimer.reset();
                    mActionExecuted = false;
                }
                else
                {
                    advanceStep();
                    if (mPhase == Phase::IDLE) return;
                }
            }
        }
        else if (mPhase == Phase::CLICKING)
        {
            mCurX = target_x;
            mCurY = target_y;
            if (!mActionExecuted && elapsed >= 0.25f)
            {
                mActionExecuted = true;
                executeSafeStepAction(step);
            }
            if (elapsed >= click_dur)
            {
                mPhase = Phase::POST_WAIT;
                mPhaseTimer.reset();
            }
        }
        else if (mPhase == Phase::POST_WAIT)
        {
            mCurX = target_x;
            mCurY = target_y;
            if (elapsed >= post_wait_dur)
            {
                advanceStep();
                if (mPhase == Phase::IDLE) return;
            }
        }

        // --- Render 2D Overlay in Viewer UI screen coordinates ---
        gGL.getTexUnit(0)->unbind(LLTexUnit::TT_TEXTURE);

        const F32 pulse = 0.5f + 0.5f * std::sin((F32)LLFrameTimer::getElapsedSeconds() * 6.5f);
        const bool is_sensitive = isSensitiveControl(step.control) || (step.action == "highlight_only");

        // 1. Highlight box around target control
        LLColor4 fill_col = is_sensitive
            ? LLColor4(0.96f, 0.62f, 0.12f, 0.14f + 0.10f * pulse)
            : LLColor4(0.20f, 0.72f, 1.00f, 0.14f + 0.10f * pulse);
        LLColor4 border_col = is_sensitive
            ? LLColor4(1.00f, 0.74f, 0.22f, 0.95f)
            : LLColor4(0.32f, 0.84f, 1.00f, 0.95f);

        const S32 pad = 4;
        gl_rect_2d(
            target_rect.mLeft - pad,
            target_rect.mTop + pad,
            target_rect.mRight + pad,
            target_rect.mBottom - pad,
            fill_col,
            true);

        // Thick 2px border
        for (S32 b = 0; b < 2; ++b)
        {
            gl_rect_2d(
                target_rect.mLeft - pad - b,
                target_rect.mTop + pad + b,
                target_rect.mRight + pad + b,
                target_rect.mBottom - pad - b,
                border_col,
                false);
        }

        // 2. Click ripple ring during CLICKING phase
        if (mPhase == Phase::CLICKING)
        {
            F32 rt = std::min(1.f, elapsed / click_dur);
            F32 radius = 8.f + rt * 28.f;
            LLColor4 ripple_col = border_col;
            ripple_col.mV[VALPHA] = (1.f - rt) * 0.85f;
            gGL.color4fv(ripple_col.mV);
            gl_circle_2d(mCurX, mCurY, radius, 24, false);
        }

        // 3. Floating step tooltip bubble above (or below) the target control
        drawTipBubble(target_rect, step, is_sensitive);

        // 4. Virtual AI Cursor pointer + "AI" badge
        drawVirtualCursor(mCurX, mCurY, border_col);
    }

private:
    enum class Phase
    {
        IDLE,
        MOVING,
        HIGHLIGHTING,
        CLICKING,
        POST_WAIT
    };

    static bool isSensitiveControl(const std::string& control_name)
    {
        static const std::unordered_set<std::string> sSensitive = {
            "input_inrealm_location",
            "btn_hub_account",
            "btn_load_glb",
            "btn_attach_glb",
            "btn_delete_item",
            "btn_replace_tex",
            "btn_reset_tex",
            "btn_save_current_scene",
            "btn_save_as_scene",
            "btn_publish_public_scene",
            "input_inrealm_viewer_secret",
            "btn_save_inrealm_secret",
        };
        return sSensitive.count(control_name) > 0;
    }

    void beginCurrentStep()
    {
        if (mStepIndex >= mSteps.size())
        {
            stop();
            return;
        }
        const GuideStep& step = mSteps[mStepIndex];
        if (!step.floater.empty())
        {
            LLFloaterReg::showInstance(step.floater);
        }
        mStartX = mCurX;
        mStartY = mCurY;
        mPhase = Phase::MOVING;
        mPhaseTimer.reset();
        mActionExecuted = false;
    }

    void advanceStep()
    {
        ++mStepIndex;
        if (mStepIndex >= mSteps.size())
        {
            stop();
            return;
        }
        beginCurrentStep();
    }

    static bool resolveTargetScreenRect(const GuideStep& step, LLRect& out_rect)
    {
        LLFloater* fl = LLFloaterReg::findInstance(step.floater);
        if (!fl || !fl->isInVisibleChain())
        {
            return false;
        }
        LLView* target = fl->findChild<LLView>(step.control);
        if (!target)
        {
            return false;
        }
        if (step.action == "select_tab")
        {
            // For a tab panel inside LLTabContainer, highlight the top strip of the tab container
            LLView* parent = target->getParent();
            if (auto* tabs = dynamic_cast<LLTabContainer*>(parent))
            {
                LLRect r = tabs->calcScreenRect();
                out_rect.set(r.mLeft, r.mTop, r.mRight, r.mTop - 26);
                return true;
            }
        }
        if (!target->isInVisibleChain())
        {
            return false;
        }
        out_rect = target->calcScreenRect();
        return out_rect.getWidth() > 0 && out_rect.getHeight() > 0;
    }

    static void executeSafeStepAction(const GuideStep& step)
    {
        if (step.action == "highlight_only" || isSensitiveControl(step.control))
        {
            // Hard client-side safety guard: never auto-click destructive/file/payment controls.
            return;
        }

        LLFloater* fl = LLFloaterReg::findInstance(step.floater);
        if (!fl) return;
        LLView* target = fl->findChild<LLView>(step.control);
        if (!target) return;

        if (step.action == "select_tab")
        {
            if (auto* panel = dynamic_cast<LLPanel*>(target))
            {
                if (auto* tabs = dynamic_cast<LLTabContainer*>(panel->getParent()))
                {
                    tabs->selectTabPanel(panel);
                }
            }
            return;
        }

        if (step.action == "click")
        {
            if (auto* chk = dynamic_cast<LLCheckBoxCtrl*>(target))
            {
                chk->setValue(!chk->getValue().asBoolean());
                chk->onCommit();
                return;
            }
            if (auto* ctrl = dynamic_cast<LLUICtrl*>(target))
            {
                if (ctrl->getEnabled())
                {
                    ctrl->onCommit();
                }
            }
        }
    }

    void drawTipBubble(const LLRect& target_rect, const GuideStep& step, bool is_sensitive) const
    {
        LLFontGL* font = LLFontGL::getFontSansSerif();
        if (!font) return;

        std::string header = "AI 引导 (" + std::to_string(mStepIndex + 1) + "/" + std::to_string(mSteps.size()) + ")  [Esc 停止]";
        std::string body = step.tip;
        if (mDemoMode && is_sensitive)
        {
            body += "（请您亲自点击）";
        }

        const S32 w1 = font->getWidth(header);
        const S32 w2 = font->getWidth(body);
        const S32 box_w = std::max(180, std::max(w1, w2) + 20);
        const S32 box_h = 44;

        S32 left = target_rect.mLeft;
        S32 bottom = target_rect.mTop + 12;
        if (left < 12) left = 12;

        // Background + border
        gl_rect_2d(left, bottom + box_h, left + box_w, bottom, LLColor4(0.08f, 0.11f, 0.16f, 0.94f), true);
        gl_rect_2d(left, bottom + box_h, left + box_w, bottom, LLColor4(0.32f, 0.72f, 0.98f, 0.92f), false);

        font->renderUTF8(header, 0, left + 10, bottom + 26, LLColor4(0.58f, 0.84f, 1.0f, 1.f), LLFontGL::LEFT, LLFontGL::BASELINE);
        font->renderUTF8(body, 0, left + 10, bottom + 9, LLColor4(0.96f, 0.97f, 0.99f, 1.f), LLFontGL::LEFT, LLFontGL::BASELINE);
    }

    static void drawVirtualCursor(F32 x, F32 y, const LLColor4& accent)
    {
        // Classic crisp pointer triangle pointing at (x, y)
        gGL.color4fv(LLColor4(0.05f, 0.07f, 0.11f, 0.95f).mV);
        gl_triangle_2d((S32)x, (S32)y, (S32)(x + 18.f), (S32)(y - 12.f), (S32)(x + 7.f), (S32)(y - 21.f), LLColor4(0.05f, 0.07f, 0.11f, 0.95f), true);
        gl_triangle_2d((S32)(x + 1.f), (S32)(y - 2.f), (S32)(x + 15.f), (S32)(y - 12.f), (S32)(x + 7.f), (S32)(y - 18.f), accent, true);

        // Compact "AI" pill next to cursor tail
        const S32 px = (S32)(x + 14.f);
        const S32 py = (S32)(y - 28.f);
        gl_rect_2d(px, py + 16, px + 24, py, accent, true);
        if (LLFontGL* font = LLFontGL::getFontSansSerifSmall())
        {
            font->renderUTF8("AI", 0, px + 5, py + 4, LLColor4(0.04f, 0.06f, 0.10f, 1.f), LLFontGL::LEFT, LLFontGL::BASELINE);
        }
    }

    std::vector<GuideStep> mPendingSteps;
    std::vector<GuideStep> mSteps;
    size_t mStepIndex{ 0 };
    bool mDemoMode{ false };
    bool mActionExecuted{ false };
    bool mHasCursorPos{ false };
    F32 mStartX{ 0.f };
    F32 mStartY{ 0.f };
    F32 mCurX{ 0.f };
    F32 mCurY{ 0.f };
    Phase mPhase{ Phase::IDLE };
    LLFrameTimer mPhaseTimer;
};

} // namespace inrealm
