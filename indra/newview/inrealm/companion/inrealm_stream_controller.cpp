/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */
#include "llviewerprecompiledheaders.h"
#include "inrealm_stream_controller.h"

#include "inrealm_sidecar_host.h"
#include "inrealm_sidecar_launch_policy.h"
#include "lldir.h"
#include "llnotificationsutil.h"
#include "llsd.h"
#include "llstring.h"
#include "llviewercontrol.h"
#include "llviewerwindow.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace inrealm::companion
{
namespace
{
constexpr const char* kDefaultApiBase = "https://inrealm2-api.onrender.com";

void notify(const std::string& message)
{
    LLNotificationsUtil::add("SystemMessage", LLSD().with("MESSAGE", message));
}

std::string lower(std::string value)
{
    LLStringUtil::toLower(value);
    return value;
}

std::vector<std::string> sidecarRoots()
{
    std::vector<std::string> roots;
    std::string executable_dir = gDirUtilp ? gDirUtilp->getExecutableDir() : std::string();
    while (!executable_dir.empty()
        && (executable_dir.back() == '/' || executable_dir.back() == '\\\\'))
    {
        executable_dir.pop_back();
    }
    if (!executable_dir.empty())
    {
        roots.push_back(executable_dir + "/sidecar");
        roots.push_back(executable_dir + "/../sidecar");
    }
    roots.push_back("sidecar");
    roots.push_back("inrealm/companion/sidecar");
    roots.push_back("indra/newview/inrealm/companion/sidecar");
    roots.push_back("../indra/newview/inrealm/companion/sidecar");
    return roots;
}

std::string pathToUtf8(const std::filesystem::path& path)
{
    const auto encoded = path.u8string();
    return std::string(reinterpret_cast<const char*>(encoded.data()), encoded.size());
}

std::string findPackagedFile(const std::vector<std::string>& roots, const std::string& name)
{
    for (const auto& root : roots)
    {
        const std::string candidate = root + "/" + name;
        std::error_code ec;
        if (std::filesystem::is_regular_file(std::filesystem::u8path(candidate), ec) && !ec)
        {
            return candidate;
        }
    }
    return {};
}
}

InRealmStreamController& InRealmStreamController::instance()
{
    static InRealmStreamController controller;
    return controller;
}

void InRealmStreamController::stop()
{
    InRealmSidecarHost::instance().stop();
}

std::string InRealmStreamController::statusSummary() const
{
    std::string status = InRealmSidecarHost::instance().statusSummary();
    const std::string url = InRealmSidecarHost::instance().watchUrl();
    if (!url.empty())
    {
        status += " | Watch link: " + url;
    }
    return status;
}

bool InRealmStreamController::start(const std::string& options, std::string& detail)
{
    auto& host = InRealmSidecarHost::instance();
    if (host.isActive())
    {
        detail = statusSummary();
        return false;
    }

    const auto roots = sidecarRoots();
    const std::string frozen_name =
#ifdef _WIN32
        "inrealm-stream-sidecar.exe";
#else
        "inrealm-stream-sidecar";
#endif

    policy::SidecarLaunchSpec spec;
    spec.frozen_exe_path = findPackagedFile(roots, frozen_name);
    spec.script_path = gSavedSettings.getString("InRealmStreamSidecarScript");
    if (spec.frozen_exe_path.empty() && spec.script_path.empty())
    {
        spec.script_path = findPackagedFile(roots, "inrealm_stream_sidecar.py");
    }
    if (spec.frozen_exe_path.empty() && spec.script_path.empty())
    {
        detail = "InRealm Stream Sidecar not found. Package sidecar/ or set InRealmStreamSidecarScript.";
        return false;
    }

    spec.python_path = gSavedSettings.getString("InRealmStreamPythonPath");
    if (spec.python_path.empty())
    {
#ifdef _WIN32
        spec.python_path = "python";
#else
        spec.python_path = "python3";
#endif
    }

    spec.api_base = gSavedSettings.getString("InRealmCloudApiBase");
    if (spec.api_base.empty())
    {
        spec.api_base = kDefaultApiBase;
    }
    spec.owner_key = gSavedSettings.getString("InRealmOwnerApiKey");
    if (spec.owner_key.empty())
    {
        detail = "InRealm Owner API key is not configured. Set InRealmOwnerApiKey in Viewer settings.";
        return false;
    }

    spec.source = gSavedSettings.getString("InRealmStreamSidecarSource");
    if (spec.source.empty())
    {
#ifdef _WIN32
        spec.source = "gdigrab";
#elif defined(__APPLE__)
        detail = "macOS screen capture is not implemented yet. Use a supported Windows or Linux/X11 Viewer build.";
        return false;
#else
        const char* display = std::getenv("DISPLAY");
        if (!display || !display[0])
        {
            detail = "No X11 DISPLAY is available. Set InRealmStreamSidecarSource=lavfi only for a synthetic self-test.";
            return false;
        }
        spec.source = "x11";
#endif
    }
    spec.preset = gSavedSettings.getString("InRealmStreamPreset");
    if (spec.preset.empty()) spec.preset = "480p24";
    spec.window_title = gSavedSettings.getString("InRealmStreamWindowTitle");
    spec.ffmpeg_path = gSavedSettings.getString("InRealmStreamFfmpegPath");
    spec.audio_source = gSavedSettings.getString("InRealmStreamAudioSource");
    if (spec.audio_source.empty()) spec.audio_source = "none";
    spec.audio_device = gSavedSettings.getString("InRealmStreamAudioDevice");
    spec.audio_uplink_device = gSavedSettings.getString("InRealmStreamAudioUplinkDevice");
    spec.max_watchers = 1; // One single-use watch ticket is issued by the current Sidecar flow.

    bool allow_control = gSavedSettings.getBOOL("InRealmStreamAutoControl");
    std::istringstream options_stream(options);
    std::string option;
    while (options_stream >> option)
    {
        option = lower(option);
        if (option == "control" || option == "touch")
        {
            allow_control = true;
        }
        else if (policy::isValidSidecarSource(option))
        {
            spec.source = option;
        }
        else if (policy::isValidQualityPreset(option))
        {
            spec.preset = option;
        }
        else
        {
            detail = "Unknown stream option: " + option;
            return false;
        }
    }

    if (!policy::isValidSidecarSource(spec.source) || !policy::isValidQualityPreset(spec.preset))
    {
        detail = "Invalid stream source or quality preset. Source: gdigrab/x11/lavfi; preset: 480p24/540p30/720p30/idle5.";
        return false;
    }

#ifdef _WIN32
    // LLWindow::getPlatformWindow() returns the native HWND on Windows.
    if (spec.source == "gdigrab" && spec.window_title.empty()
        && gViewerWindow && gViewerWindow->getPlatformWindow())
    {
        std::ostringstream native_hwnd;
        native_hwnd << "0x" << std::hex
            << reinterpret_cast<std::uintptr_t>(gViewerWindow->getPlatformWindow());
        spec.window_handle = native_hwnd.str();
    }
#endif

    std::error_code ec;
    const auto temp_root = std::filesystem::temp_directory_path(ec);
    if (ec)
    {
        detail = "Cannot resolve the system temporary directory for Sidecar state files.";
        return false;
    }
    const auto temp_dir = temp_root / "inrealm-sidecar";
    std::filesystem::create_directories(temp_dir, ec);
    if (ec)
    {
        detail = "Cannot create the InRealm Sidecar temporary directory.";
        return false;
    }
    const auto tag = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto base = temp_dir / ("stream-" + tag);
    spec.ready_file = pathToUtf8(base) + "-ready.json";
    spec.discovery_file = pathToUtf8(base) + "-discovery.json";
    spec.log_file = pathToUtf8(base) + ".log";

    if (!host.start(spec, allow_control, true))
    {
        detail = host.lastErrorSummary();
        if (detail.empty()) detail = "InRealm Stream Sidecar could not be started.";
        return false;
    }

    detail = std::string("InRealm Stream Sidecar starting (source=") + spec.source
        + ", quality=" + spec.preset
        + ", audio=" + spec.audio_source
        + ", touch control=" + (allow_control ? "on" : "off") + ").";
    return true;
}

bool InRealmStreamController::handleChatCommand(const std::string& text)
{
    std::istringstream input(text);
    std::string root;
    std::string feature;
    std::string action;
    input >> root >> feature >> action;
    if (lower(root) != "/inrealm" || lower(feature) != "stream")
    {
        return false;
    }

    action = lower(action);
    if (action == "off" || action == "stop")
    {
        stop();
        notify("InRealm Stream Sidecar stopping.");
        return true;
    }
    if (action == "status" || action.empty())
    {
        notify(statusSummary());
        return true;
    }
    if (action == "on" || action == "start")
    {
        std::string options;
        std::string option;
        while (input >> option)
        {
            if (!options.empty()) options.push_back(' ');
            options += option;
        }
        std::string detail;
        if (!start(options, detail))
        {
            notify(detail);
        }
        else
        {
            notify(detail);
        }
        return true;
    }

    notify("Usage: /inrealm stream on [gdigrab|x11|lavfi] [480p24|540p30|720p30|idle5] [control] | status | off");
    return true;
}
}
