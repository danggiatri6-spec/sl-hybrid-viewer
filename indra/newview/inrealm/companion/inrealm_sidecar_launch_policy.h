/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

// Pure C++17 launch policy for the Viewer-managed Python Sidecar process.
// - Builds argument vectors (never shell strings) so Owner keys/tokens cannot be
//   injected through shell parsing or leaked in `ps` command-line listings.
// - Strictly parses the Sidecar loopback discovery file (127.0.0.1 + child PID).
#pragma once

#include "inrealm_companion_control_policy.h"
#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace inrealm::companion::policy
{
struct SidecarLaunchSpec
{
    std::string frozen_exe_path; // optional standalone bundled Sidecar executable (no Python needed)
    std::string python_path;
    std::string script_path;
    std::string api_base;
    std::string owner_key; // passed via child env ONLY, never in argv
    std::string preset{"480p24"};
    std::string source{"lavfi"};
    std::string display;
    std::string window_title;
    std::string window_handle; // native Windows HWND encoded as 0x... for gdigrab
    std::string ffmpeg_path; // optional absolute path to bundled/system FFmpeg
    std::string audio_source{"none"}; // none | dshow | pulse | alsa | lavfi
    std::string audio_device; // explicit device name; never inferred or enabled by default
    std::string audio_uplink_device; // optional virtual playback device receiving phone microphone PCM
    std::string ready_file;
    std::string discovery_file;
    std::string log_file;
    int max_watchers{4};
};

inline bool containsControlOrSpace(std::string_view text, bool allow_space)
{
    for (const unsigned char c : text)
    {
        if (c == 0 || c == '\r' || c == '\n' || c < 0x20)
        {
            return true;
        }
        if (!allow_space && (c == ' ' || c == '"' || c == '\''))
        {
            return true;
        }
    }
    return false;
}

inline bool isValidSidecarSource(std::string_view source)
{
    return source == "x11" || source == "gdigrab" || source == "lavfi";
}

inline bool isValidAudioSource(std::string_view source)
{
    return source == "none" || source == "dshow" || source == "pulse"
        || source == "alsa" || source == "lavfi";
}

inline bool validateSidecarLaunchSpec(const SidecarLaunchSpec& s, std::string* reason = nullptr)
{
    auto fail = [reason](const char* msg) {
        if (reason) *reason = msg;
        return false;
    };
    if (!s.frozen_exe_path.empty())
    {
        if (containsControlOrSpace(s.frozen_exe_path, true))
            return fail("invalid frozen_exe_path");
    }
    else
    {
        if (s.python_path.empty() || containsControlOrSpace(s.python_path, true))
            return fail("invalid python_path");
        if (s.script_path.empty() || containsControlOrSpace(s.script_path, true))
            return fail("invalid script_path");
    }
    if (s.api_base.size() < 8 || containsControlOrSpace(s.api_base, false))
        return fail("invalid api_base chars");
    if (s.api_base.rfind("http://", 0) != 0 && s.api_base.rfind("https://", 0) != 0)
        return fail("api_base must be http(s)");
    if (!isValidQualityPreset(s.preset))
        return fail("invalid preset");
    if (!isValidSidecarSource(s.source))
        return fail("invalid source");
    if (!s.window_handle.empty())
    {
        if (s.source != "gdigrab") return fail("window_handle requires gdigrab");
        if (s.window_handle.size() > 32 || containsControlOrSpace(s.window_handle, false))
            return fail("invalid window_handle");
        for (const char c : s.window_handle)
        {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == 'x' || c == 'X'))
                return fail("window_handle must be hexadecimal");
        }
    }
    if (!s.ffmpeg_path.empty() && containsControlOrSpace(s.ffmpeg_path, true))
        return fail("invalid ffmpeg_path");
    if (!isValidAudioSource(s.audio_source))
        return fail("invalid audio_source");
    if (!s.audio_device.empty() && containsControlOrSpace(s.audio_device, true))
        return fail("invalid audio_device");
    if (!s.audio_uplink_device.empty() && containsControlOrSpace(s.audio_uplink_device, true))
        return fail("invalid audio_uplink_device");
    if (s.audio_source == "none" && !s.audio_device.empty())
        return fail("audio_device requires an audio source");
    if (s.audio_source == "dshow" && s.audio_device.empty())
        return fail("dshow audio capture requires an explicit device");
    if (s.max_watchers < 1 || s.max_watchers > 4)
        return fail("max_watchers out of range 1..4");
    if (s.discovery_file.empty() || s.ready_file.empty() || s.log_file.empty())
        return fail("temp paths required");
    if (s.discovery_file == s.ready_file || s.discovery_file == s.log_file)
        return fail("temp paths must be distinct");
    return true;
}

inline std::vector<std::string> buildSidecarArgv(
    const SidecarLaunchSpec& s,
    bool allow_control,
    bool enable_companion_bridge = false)
{
    std::vector<std::string> args = s.frozen_exe_path.empty()
        ? std::vector<std::string>{ s.python_path, s.script_path }
        : std::vector<std::string>{ s.frozen_exe_path };
    std::vector<std::string> rest = {
        "--api-base", s.api_base,
        "--source", s.source,
        "--preset", s.preset,
        "--audio", s.audio_source,
        "--max-watchers", std::to_string(s.max_watchers),
        "--ready-file", s.ready_file,
        "--companion-discovery-file", s.discovery_file
    };
    if (!s.display.empty()) { args.push_back("--display"); args.push_back(s.display); }
    if (!s.window_title.empty()) { args.push_back("--window-title"); args.push_back(s.window_title); }
    if (!s.window_handle.empty()) { args.push_back("--window-hwnd"); args.push_back(s.window_handle); }
    if (!s.ffmpeg_path.empty()) { args.push_back("--ffmpeg"); args.push_back(s.ffmpeg_path); }
    if (!s.audio_device.empty()) { args.push_back("--audio-device"); args.push_back(s.audio_device); }
    if (!s.audio_uplink_device.empty()) { args.push_back("--audio-uplink-device"); args.push_back(s.audio_uplink_device); }
    if (enable_companion_bridge || allow_control)
    {
        rest.push_back("--enable-companion-bridge");
        rest.push_back("--companion-port");
        rest.push_back("0"); // OS-assigned free port on 127.0.0.1
    }
    if (allow_control)
    {
        rest.push_back("--allow-control");
    }
    for (auto& r : rest) args.push_back(std::move(r));
    return args;
}

inline std::vector<std::string> buildSidecarPreflightArgv(const SidecarLaunchSpec& s)
{
    std::vector<std::string> args = !s.frozen_exe_path.empty()
        ? std::vector<std::string>{ s.frozen_exe_path, "--check-deps" }
        : std::vector<std::string>{ s.python_path, s.script_path, "--check-deps" };
    if (!s.ffmpeg_path.empty()) { args.push_back("--ffmpeg"); args.push_back(s.ffmpeg_path); }
    return args;
}

// Strict token check for `"ok": true` in --check-deps JSON output (never accepts `"ok":false`).
inline bool sidecarPreflightJsonOk(std::string_view text)
{
    if (text.size() > 65536) return false;
    const std::string key = "\"ok\"";
    std::size_t pos = 0;
    while ((pos = text.find(key, pos)) != std::string_view::npos)
    {
        std::size_t i = pos + key.size();
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) ++i;
        if (i >= text.size() || text[i] != ':') { pos += key.size(); continue; }
        ++i;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r')) ++i;
        if (text.compare(i, 4, "true") == 0)
        {
            const std::size_t end = i + 4;
            if (end >= text.size() || !((text[end] >= 'a' && text[end] <= 'z') || (text[end] >= 'A' && text[end] <= 'Z') || text[end] == '_'))
                return true;
        }
        pos += key.size();
    }
    return false;
}

inline std::string quoteWindowsArg(const std::string& arg)
{
    bool need_quotes = arg.empty();
    for (const char c : arg)
    {
        if (c == ' ' || c == '\t' || c == '"') { need_quotes = true; break; }
    }
    if (!need_quotes) return arg;

    std::string out = "\"";
    std::size_t backslashes = 0;
    for (const char c : arg)
    {
        if (c == '\\')
        {
            ++backslashes;
        }
        else if (c == '"')
        {
            out.append(backslashes * 2 + 1, '\\');
            out.push_back('"');
            backslashes = 0;
        }
        else
        {
            if (backslashes) { out.append(backslashes, '\\'); backslashes = 0; }
            out.push_back(c);
        }
    }
    if (backslashes) out.append(backslashes * 2, '\\');
    out.push_back('"');
    return out;
}

inline std::string buildWindowsCommandLine(const std::vector<std::string>& args)
{
    std::string out;
    for (std::size_t i = 0; i < args.size(); ++i)
    {
        if (i) out.push_back(' ');
        out += quoteWindowsArg(args[i]);
    }
    return out;
}

namespace detail
{
class FlatJsonReader
{
public:
    explicit FlatJsonReader(std::string_view s) : s_(s), pos_(0) {}

    bool parse(std::map<std::string, std::string>& strings, std::map<std::string, long long>& ints)
    {
        skipWs();
        if (!consume('{')) return false;
        skipWs();
        if (consume('}')) return finish();
        while (true)
        {
            skipWs();
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (!consume(':')) return false;
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == '"')
            {
                std::string val;
                if (!parseString(val)) return false;
                strings[key] = val;
            }
            else
            {
                long long num = 0;
                if (!parseInt(num)) return false;
                ints[key] = num;
            }
            skipWs();
            if (consume('}')) return finish();
            if (!consume(',')) return false;
        }
    }

private:
    bool finish()
    {
        skipWs();
        return pos_ == s_.size();
    }
    void skipWs()
    {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) ++pos_;
    }
    bool consume(char c)
    {
        if (pos_ < s_.size() && s_[pos_] == c) { ++pos_; return true; }
        return false;
    }
    bool parseInt(long long& out)
    {
        const std::size_t start = pos_;
        bool neg = false;
        if (pos_ < s_.size() && s_[pos_] == '-') { neg = true; ++pos_; }
        std::size_t digits = 0;
        long long val = 0;
        while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9')
        {
            if (val < 100000000000LL) val = val * 10 + (s_[pos_] - '0');
            ++pos_;
            ++digits;
        }
        if (digits == 0 || digits > 12) return false;
        out = neg ? -val : val;
        (void)start;
        return true;
    }
    bool parseString(std::string& out)
    {
        if (!consume('"')) return false;
        out.clear();
        while (pos_ < s_.size())
        {
            const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\')
            {
                if (pos_ >= s_.size()) return false;
                const char esc = s_[pos_++];
                switch (esc)
                {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: return false; // no \u needed for loopback fields
                }
            }
            else
            {
                out.push_back(static_cast<char>(c));
            }
        }
        return false;
    }

    std::string_view s_;
    std::size_t pos_;
};
} // namespace detail

// Parse Sidecar discovery file: strictly 127.0.0.1, port 1..65535, strong token,
// and child PID equality so stale files from other instances are never attached.
inline bool parseCompanionDiscovery(
    std::string_view json_text, long long expected_child_pid,
    std::string& out_token, uint16_t& out_port)
{
    if (json_text.empty() || json_text.size() > 16384) return false;
    std::map<std::string, std::string> strings;
    std::map<std::string, long long> ints;
    detail::FlatJsonReader reader(json_text);
    if (!reader.parse(strings, ints)) return false;

    if (!ints.count("version") || ints["version"] != 1) return false;
    if (!strings.count("host") || strings["host"] != "127.0.0.1") return false;
    if (!ints.count("port") || ints["port"] <= 0 || ints["port"] > 65535) return false;
    if (!strings.count("token")) return false;
    if (expected_child_pid > 0)
    {
        if (!ints.count("pid") || ints["pid"] != expected_child_pid) return false;
    }
    if (!isValidLoopbackToken(strings["token"])) return false;

    out_token = strings["token"];
    out_port = static_cast<uint16_t>(ints["port"]);
    return true;
}
} // namespace inrealm::companion::policy
