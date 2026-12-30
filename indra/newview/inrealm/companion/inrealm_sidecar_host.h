/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#pragma once

// Viewer-managed Python Sidecar process lifecycle.
// - Spawns the Sidecar without a shell (argv vector on POSIX, quoted CommandLine on Win).
// - Remote gameplay control is disabled by default; the optional local bridge binds only to 127.0.0.1.
// - Passes Owner API key via child environment only (never in argv / `ps`).
// - Reaps on stream stop and Viewer shutdown; SIGKILLs after grace timeout.

#include "inrealm_sidecar_launch_policy.h"
#include <cstdint>
#include <string>

namespace inrealm::companion
{
enum class SidecarHostState { Stopped, Starting, Running, Stopping, Failed };

class InRealmSidecarHost
{
public:
    static InRealmSidecarHost& instance();

    bool start(const policy::SidecarLaunchSpec& spec, bool allow_control, bool enable_companion_bridge = true);
    void stop();                                  // non-blocking graceful stop initiation
    void stopBlocking(double timeout_seconds = 6.0); // bounded shutdown (Viewer exit)
    void processFrameTick();                      // drive discovery attach & child reaping on main thread

    bool isActive() const { return state_ == SidecarHostState::Starting || state_ == SidecarHostState::Running || state_ == SidecarHostState::Stopping; }
    SidecarHostState state() const { return state_; }
    bool isControlAttached() const { return control_attached_; }
    std::string statusSummary() const;
    std::string watchUrl() const; // one-shot public watch URL only; never exposes publisher credentials
    std::string lastErrorSummary() const { return last_error_summary_; }

    ~InRealmSidecarHost();
    InRealmSidecarHost(const InRealmSidecarHost&) = delete;
    InRealmSidecarHost& operator=(const InRealmSidecarHost&) = delete;

private:
    InRealmSidecarHost() = default;
    bool spawnChild(const policy::SidecarLaunchSpec& spec);
    bool preflightDependencies(const policy::SidecarLaunchSpec& spec, std::string& detail);
    bool childExitedNonBlocking();
    void signalChildGraceful();
    void forceKillChild();
    void cleanupChildResources();
    void removeTempFiles();
    void stopLoopbackControl();
    void tryAttachLoopbackControl();
    double secondsSinceStart() const;

    SidecarHostState state_{SidecarHostState::Stopped};
    bool allow_control_{false};
    bool enable_companion_bridge_{true};
    bool control_attached_{false};
    bool child_exited_{true};
    bool failure_logged_{false};
    policy::SidecarLaunchSpec spec_;
    std::string last_error_summary_;
    long long child_pid_{0}; // pid_t on POSIX, DWORD pid on Windows
    uint64_t start_ms_{0};
    uint64_t stop_deadline_ms_{0};
#ifdef _WIN32
    void* process_handle_{nullptr}; // HANDLE stored opaque to keep header windows-free
#endif
};
} // namespace inrealm::companion
