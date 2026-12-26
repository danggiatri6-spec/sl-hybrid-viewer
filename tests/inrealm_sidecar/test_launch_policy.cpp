/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#include "../../indra/newview/inrealm/companion/inrealm_sidecar_launch_policy.h"
#include "../../indra/newview/inrealm/companion/inrealm_companion_control_policy.h"
#include <cassert>
#include <iostream>

using namespace inrealm::companion::policy;

static bool containsArg(const std::vector<std::string>& args, const std::string& needle)
{
    for (const auto& a : args) if (a.find(needle) != std::string::npos) return true;
    return false;
}

int main()
{
    SidecarLaunchSpec spec;
    spec.python_path = "python3";
    spec.script_path = "/opt/inrealm/sidecar/inrealm_stream_sidecar.py";
    spec.api_base = "https://api.inrealm.cc";
    spec.owner_key = "SECRET_OWNER_KEY_MUST_NOT_APPEAR_IN_ARGV";
    spec.source = "gdigrab";
    spec.window_title = "My Window & Title; DROP";
    spec.ffmpeg_path = "C:\\Program Files\\InRealm\\ffmpeg.exe";
    spec.ready_file = "/tmp/ready.json";
    spec.discovery_file = "/tmp/disc.json";
    spec.log_file = "/tmp/sidecar.log";

    std::string reason;
    assert(validateSidecarLaunchSpec(spec, &reason));

    auto argv_off = buildSidecarArgv(spec, false);
    assert(!containsArg(argv_off, "SECRET_OWNER_KEY"));
    assert(!containsArg(argv_off, "--allow-control"));
    assert(!containsArg(argv_off, "--owner-key"));

    auto argv_bridge = buildSidecarArgv(spec, false, true);
    assert(containsArg(argv_bridge, "--enable-companion-bridge"));
    assert(!containsArg(argv_bridge, "--allow-control"));
    assert(!containsArg(argv_bridge, "SECRET_OWNER_KEY"));

    auto argv_on = buildSidecarArgv(spec, true);
    assert(!containsArg(argv_on, "SECRET_OWNER_KEY"));
    assert(containsArg(argv_on, "--allow-control"));
    // Explicit window-title targeting is forwarded as a separate argv item,
    // preserving spaces and shell metacharacters without shell interpretation.
    assert(containsArg(argv_on, "--window-title"));
    assert(containsArg(argv_on, "My Window & Title; DROP"));
    assert(containsArg(argv_on, "--ffmpeg"));
    assert(containsArg(argv_on, "C:\\Program Files\\InRealm\\ffmpeg.exe"));
    // port 0 => OS-assigned random loopback port
    for (size_t i = 0; i + 1 < argv_on.size(); ++i)
        if (argv_on[i] == "--companion-port") assert(argv_on[i + 1] == "0");

    // Audio capture is opt-in; explicit device names are passed as argv values.
    assert(containsArg(argv_off, "none"));
    SidecarLaunchSpec audio_spec = spec;
    audio_spec.audio_source = "dshow";
    audio_spec.audio_device = "Stereo Mix (Realtek(R) Audio)";
    assert(validateSidecarLaunchSpec(audio_spec));
    const auto audio_argv = buildSidecarArgv(audio_spec, false);
    assert(containsArg(audio_argv, "--audio"));
    assert(containsArg(audio_argv, "dshow"));
    assert(containsArg(audio_argv, "--audio-device"));
    assert(containsArg(audio_argv, "Stereo Mix (Realtek(R) Audio)"));
    SidecarLaunchSpec missing_audio_device = spec;
    missing_audio_device.audio_source = "dshow";
    assert(!validateSidecarLaunchSpec(missing_audio_device));
    SidecarLaunchSpec bad_audio = audio_spec;
    bad_audio.audio_source = "dshow;malicious";
    assert(!validateSidecarLaunchSpec(bad_audio));
    bad_audio = spec;
    bad_audio.audio_device = "device";
    assert(!validateSidecarLaunchSpec(bad_audio));

    SidecarLaunchSpec uplink_spec = spec;
    uplink_spec.audio_uplink_device = "CABLE Input";
    assert(validateSidecarLaunchSpec(uplink_spec));
    const auto uplink_argv = buildSidecarArgv(uplink_spec, false);
    assert(containsArg(uplink_argv, "--audio-uplink-device"));
    assert(containsArg(uplink_argv, "CABLE Input"));
    SidecarLaunchSpec bad_uplink = spec;
    bad_uplink.audio_uplink_device = "CABLE Input\n--allow-control";
    assert(!validateSidecarLaunchSpec(bad_uplink));

    // Native HWND targeting is passed as a separate argv value.
    SidecarLaunchSpec hwnd_spec = spec;
    hwnd_spec.window_title.clear();
    hwnd_spec.window_handle = "0x1a2b3c";
    assert(validateSidecarLaunchSpec(hwnd_spec));
    auto hwnd_argv = buildSidecarArgv(hwnd_spec, false);
    assert(containsArg(hwnd_argv, "--window-hwnd"));
    assert(containsArg(hwnd_argv, "0x1a2b3c"));
    SidecarLaunchSpec bad_hwnd = hwnd_spec;
    bad_hwnd.window_handle = "0x1234;cmd";
    assert(!validateSidecarLaunchSpec(bad_hwnd));

    SidecarLaunchSpec bad_hwnd_source = hwnd_spec;
    bad_hwnd_source.source = "x11";
    assert(!validateSidecarLaunchSpec(bad_hwnd_source));

    // Mobile viewport policy accepts compact landscape layouts without odd pixels.
    assert(isValidMobileViewport(320, 180));
    assert(isValidMobileViewport(1280, 720));
    assert(isValidMobileViewport(720, 1280));
    assert(isValidMobileViewport(1920, 1920));
    assert(!isValidMobileViewport(320, 178));
    assert(!isValidMobileViewport(320, 181));
    assert(!isValidMobileViewport(319, 180));
    assert(!isValidMobileViewport(1922, 720));

    // Injection or malformed specs rejected
    SidecarLaunchSpec bad = spec;
    bad.source = "x11; rm -rf /";
    assert(!validateSidecarLaunchSpec(bad));
    bad = spec;
    bad.api_base = "http://api.inrealm.cc/?x=y z";
    assert(!validateSidecarLaunchSpec(bad));
    bad = spec;
    bad.api_base = "file:///etc/passwd";
    assert(!validateSidecarLaunchSpec(bad));
    bad = spec;
    bad.max_watchers = 99;
    assert(!validateSidecarLaunchSpec(bad));

    // Windows quoting round-trip rules
    assert(quoteWindowsArg("plain.exe") == "plain.exe");
    assert(quoteWindowsArg("C:\\Program Files\\py.exe") == "\"C:\\Program Files\\py.exe\"");
    assert(quoteWindowsArg("a b\\") == "\"a b\\\\\""); // trailing backslash doubled before closing quote
    assert(quoteWindowsArg("") == "\"\"");
    assert(quoteWindowsArg("say \"hi\"") == "\"say \\\"hi\\\"\"");

    // Discovery parsing: valid, wrong host, wrong pid, weak token, malformed JSON
    const std::string tok = "0123456789abcdefXYZ_";
    std::string got_tok;
    uint16_t got_port = 0;
    std::string valid = "{\"version\": 1, \"host\": \"127.0.0.1\", \"port\": 34567, \"token\": \"" + tok + "\", \"session_id\": \"ss_1\", \"pid\": 4321}";
    assert(parseCompanionDiscovery(valid, 4321, got_tok, got_port));
    assert(got_tok == tok && got_port == 34567);
    assert(!parseCompanionDiscovery(valid, 9999, got_tok, got_port)); // different child pid -> stale file rejected

    std::string wrong_host = valid;
    wrong_host.replace(wrong_host.find("127.0.0.1"), 9, "0.0.0.0.0.0"); // size differs fine
    assert(!parseCompanionDiscovery("{\"version\":1,\"host\":\"0.0.0.0\",\"port\":34567,\"token\":\"" + tok + "\",\"pid\":4321}", 4321, got_tok, got_port));
    assert(!parseCompanionDiscovery("{\"version\":1,\"host\":\"127.0.0.1\",\"port\":0,\"token\":\"" + tok + "\",\"pid\":4321}", 4321, got_tok, got_port));
    assert(!parseCompanionDiscovery("{\"version\":1,\"host\":\"127.0.0.1\",\"port\":34567,\"token\":\"short\",\"pid\":4321}", 4321, got_tok, got_port));
    assert(!parseCompanionDiscovery("{\"version\":1,\"host\":\"127.0.0.1\",\"port\":34567,\"token\":\"" + tok + "\",\"pid\":4321} trailing", 4321, got_tok, got_port));
    assert(!parseCompanionDiscovery("", 4321, got_tok, got_port));


    // Frozen sidecar executable mode: no python/script needed, argv[0] is frozen exe, key never in argv.
    SidecarLaunchSpec frozen;
    frozen.frozen_exe_path = "C:\\Program Files\\InRealm\\sidecar\\inrealm-stream-sidecar.exe";
    frozen.api_base = "https://api.inrealm.cc";
    frozen.owner_key = "SECRET_OWNER_KEY_MUST_NOT_APPEAR_IN_ARGV";
    frozen.source = "gdigrab";
    frozen.ready_file = "C:\\Temp\\r.json";
    frozen.discovery_file = "C:\\Temp\\d.json";
    frozen.log_file = "C:\\Temp\\s.log";
    assert(validateSidecarLaunchSpec(frozen, &reason));
    auto fargv = buildSidecarArgv(frozen, true);
    assert(fargv.size() >= 3 && fargv[0] == frozen.frozen_exe_path);
    assert(!containsArg(fargv, "python") && !containsArg(fargv, ".py"));
    assert(!containsArg(fargv, "SECRET_OWNER_KEY"));
    assert(buildSidecarPreflightArgv(frozen)[1] == "--check-deps");
    assert(buildSidecarPreflightArgv(frozen)[0] == frozen.frozen_exe_path);
    assert(buildSidecarPreflightArgv(spec)[0] == "python3");
    assert(buildSidecarPreflightArgv(spec)[1] == spec.script_path);
    assert(buildSidecarPreflightArgv(spec)[2] == "--check-deps");
    assert(containsArg(buildSidecarPreflightArgv(spec), "C:\\Program Files\\InRealm\\ffmpeg.exe"));

    // sidecarPreflightJsonOk strict token check
    assert(sidecarPreflightJsonOk("{\"ok\":true,\"missing\":[]}"));
    assert(sidecarPreflightJsonOk("{\"ok\" : true}"));
    assert(!sidecarPreflightJsonOk("{\"ok\":false,\"missing\":[\"av\"]}"));
    assert(!sidecarPreflightJsonOk("{\"ok\":trueish}"));
    assert(!sidecarPreflightJsonOk("{}"));

    std::cout << "sidecar launch policy tests OK\n";
    return 0;
}
