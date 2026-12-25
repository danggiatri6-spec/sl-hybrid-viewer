/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

// Pure C++17 Clean Feed policy: render divisor mapping and strict recovery-file JSON.
#pragma once

#include "inrealm_clean_feed_controller.h"
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace hybridworld::companion::policy
{
inline std::uint32_t renderDivisorForPreset(StreamQualityPreset preset)
{
    switch (preset)
    {
        case StreamQualityPreset::P480_24fps: return 2;
        case StreamQualityPreset::P540_30fps: return 1;
        case StreamQualityPreset::P720_30fps: return 1;
        case StreamQualityPreset::Idle_5fps: return 4;
    }
    return 1;
}

inline StreamQualityPreset cleanFeedPresetFromString(std::string_view name, bool* ok = nullptr)
{
    if (name == "480p24" || name == "480") { if (ok) *ok = true; return StreamQualityPreset::P480_24fps; }
    if (name == "540p30" || name == "540") { if (ok) *ok = true; return StreamQualityPreset::P540_30fps; }
    if (name == "720p30" || name == "720") { if (ok) *ok = true; return StreamQualityPreset::P720_30fps; }
    if (ok) *ok = false;
    return StreamQualityPreset::P480_24fps;
}

inline std::string serializeCleanFeedSnapshot(const CleanFeedSnapshot& s)
{
    // Only numeric/boolean fields -> no string escaping needed; output is deterministic.
    return std::string("{\"schema_version\":") + std::to_string(s.schema_version)
        + ",\"width\":" + std::to_string(s.width)
        + ",\"height\":" + std::to_string(s.height)
        + ",\"ui_visible\":" + (s.ui_visible ? "true" : "false")
        + ",\"hide_ui_controls_setting\":" + (s.hide_ui_controls_setting ? "true" : "false")
        + ",\"auto_tune_fps\":" + (s.auto_tune_fps ? "true" : "false")
        + ",\"render_divisor\":" + std::to_string(s.render_divisor)
        + "}";
}

namespace detail
{
class RecoveryJsonParser
{
public:
    explicit RecoveryJsonParser(std::string_view text) : s_(text), p_(0) {}

    bool parse(CleanFeedSnapshot& out)
    {
        skipWs();
        if (!take('{')) return false;
        bool has_schema = false, has_ui = false, has_hide = false, has_at = false, has_div = false;
        skipWs();
        if (take('}')) return false; // empty object invalid
        while (true)
        {
            skipWs();
            std::string key;
            if (!keyToken(key)) return false;
            skipWs();
            if (!take(':')) return false;
            skipWs();
            if (key == "ui_visible") { bool v = false; if (!boolVal(v)) return false; out.ui_visible = v; has_ui = true; }
            else if (key == "hide_ui_controls_setting") { bool v = false; if (!boolVal(v)) return false; out.hide_ui_controls_setting = v; has_hide = true; }
            else if (key == "auto_tune_fps") { bool v = false; if (!boolVal(v)) return false; out.auto_tune_fps = v; has_at = true; }
            else if (key == "render_divisor") { long long v = 0; if (!intVal(v) || v < 1 || v > 16) return false; out.render_divisor = static_cast<std::uint32_t>(v); has_div = true; }
            else if (key == "schema_version") { long long v = 0; if (!intVal(v) || v != 1) return false; out.schema_version = 1; has_schema = true; }
            else if (key == "width" || key == "height")
            {
                long long v = 0;
                if (!intVal(v) || v < 0 || v > 32768) return false;
                if (key == "width") out.width = static_cast<int>(v); else out.height = static_cast<int>(v);
            }
            else
            {
                return false; // unknown field rejected (strict format)
            }
            skipWs();
            if (take('}')) break;
            if (!take(',')) return false;
        }
        skipWs();
        if (p_ != s_.size()) return false;
        if (!has_schema || !has_ui || !has_hide || !has_at || !has_div) return false;
        out.valid = true;
        return true;
    }

private:
    void skipWs() { while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\n' || s_[p_] == '\r' || s_[p_] == '\t')) ++p_; }
    bool take(char c) { if (p_ < s_.size() && s_[p_] == c) { ++p_; return true; } return false; }
    bool keyToken(std::string& out)
    {
        if (!take('"')) return false;
        const std::size_t start = p_;
        while (p_ < s_.size() && s_[p_] != '"')
        {
            const unsigned char c = static_cast<unsigned char>(s_[p_]);
            if (c < 0x20 || c == '\\') return false;
            ++p_;
        }
        if (p_ >= s_.size() || p_ == start || p_ - start > 64) return false;
        out.assign(s_.substr(start, p_ - start));
        ++p_;
        return true;
    }
    bool boolVal(bool& out)
    {
        if (s_.substr(p_, 4) == "true") { p_ += 4; out = true; return true; }
        if (s_.substr(p_, 5) == "false") { p_ += 5; out = false; return true; }
        return false;
    }
    bool intVal(long long& out)
    {
        if (p_ >= s_.size() || s_[p_] < '0' || s_[p_] > '9') return false;
        long long v = 0;
        std::size_t n = 0;
        while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9')
        {
            if (v < 1000000000LL) v = v * 10 + (s_[p_] - '0');
            ++p_;
            if (++n > 10) return false;
        }
        out = v;
        return true;
    }
    std::string_view s_;
    std::size_t p_;
};
} // namespace detail

inline bool parseCleanFeedSnapshot(std::string_view text, CleanFeedSnapshot& out)
{
    if (text.empty() || text.size() > 32768) return false;
    CleanFeedSnapshot tmp;
    detail::RecoveryJsonParser parser(text);
    if (!parser.parse(tmp)) return false;
    out = tmp;
    return true;
}
} // namespace hybridworld::companion::policy
