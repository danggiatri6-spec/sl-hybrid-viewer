/*
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * InRealm Viewer Source Code
 * Copyright (C) 2026, InRealm contributors.
 * Licensed under the GNU Lesser General Public License, version 2.1.
 * $/LicenseInfo$
 */

#ifndef _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING
#define _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING
#endif
#include "../../llviewerprecompiledheaders.h"
#include "inrealm_sidecar_host.h"
#include "inrealm_companion_sl_adapter.h"
#include "inrealm_local_transport.h"
#include "inrealm_companion_bridge.h"
#include "llerror.h"
#include "llcoros.h"
#include "llcorehttputil.h"
#include "llbuffer.h"
#include <boost/json.hpp>
#include <cerrno>
#include <algorithm>
#include <cwctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

namespace inrealm::companion
{
namespace
{
uint64_t nowMs()
{
    using clock = std::chrono::steady_clock;
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        clock::now().time_since_epoch()).count());
}

std::string readFileBounded(const std::string& path, std::size_t max_bytes)
{
    std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
    if (!in) return {};
    std::string out(max_bytes, '\0');
    in.read(out.data(), static_cast<std::streamsize>(max_bytes));
    out.resize(static_cast<std::size_t>(in.gcount()));
    return out;
}

bool nonEmptyFileExists(const std::string& path)
{
    std::error_code ec;
    const auto native_path = std::filesystem::u8path(path);
    return std::filesystem::is_regular_file(native_path, ec) && std::filesystem::file_size(native_path, ec) > 0 && !ec;
}

#ifdef _WIN32
std::wstring widenUtf8(const std::string& utf8)
{
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring wide(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), n);
    if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    return wide;
}

// Build an explicit child environment block. Temporarily changing the Viewer
// process environment with SetEnvironmentVariable is racy: unrelated child
// processes could inherit the Owner API key during that window.
std::vector<wchar_t> buildChildEnvironmentBlock(const std::string& owner_key)
{
    std::vector<std::wstring> entries;
    LPWCH inherited = GetEnvironmentStringsW();
    if (inherited)
    {
        for (const wchar_t* cursor = inherited; *cursor;)
        {
            std::wstring entry(cursor);
            cursor += entry.size() + 1;
            const std::size_t equals = entry.find(L'=');
            const std::wstring key = equals == std::wstring::npos
                ? entry : entry.substr(0, equals);
            const bool is_owner_key =
                CompareStringOrdinal(key.c_str(), -1, L"INREALM_OWNER_API_KEY", -1, TRUE) == CSTR_EQUAL;
            const bool is_companion_token =
                CompareStringOrdinal(key.c_str(), -1, L"INREALM_COMPANION_TOKEN", -1, TRUE) == CSTR_EQUAL;
            if (!is_owner_key && !is_companion_token)
            {
                entries.push_back(std::move(entry));
            }
        }
        FreeEnvironmentStringsW(inherited);
    }

    if (!owner_key.empty())
    {
        entries.push_back(L"INREALM_OWNER_API_KEY=" + widenUtf8(owner_key));
    }

    std::sort(entries.begin(), entries.end(),
        [](const std::wstring& lhs, const std::wstring& rhs)
        {
            return CompareStringOrdinal(lhs.c_str(), -1, rhs.c_str(), -1, TRUE) == CSTR_LESS_THAN;
        });

    std::vector<wchar_t> block;
    for (const auto& entry : entries)
    {
        block.insert(block.end(), entry.begin(), entry.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    if (entries.empty()) block.push_back(L'\0');
    return block;
}
#endif
} // namespace

InRealmSidecarHost& InRealmSidecarHost::instance()
{
    static InRealmSidecarHost host;
    return host;
}

InRealmSidecarHost::~InRealmSidecarHost()
{
    // Last-resort exit safety: only touch raw process handles/syscalls here (never
    // assume other function-local statics such as the bridge still exist).
    if (!child_exited_)
    {
        signalChildGraceful();
        for (int i = 0; i < 20 && !childExitedNonBlocking(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (!child_exited_)
        {
            forceKillChild();
            childExitedNonBlocking();
        }
    }
}

bool InRealmSidecarHost::start(const policy::SidecarLaunchSpec& spec, bool allow_control, bool enable_companion_bridge)
{
    if (isActive())
    {
        return false;
    }
    std::string reason;
    if (!policy::validateSidecarLaunchSpec(spec, &reason))
    {
        last_error_summary_ = std::string("Invalid Sidecar launch spec: ") + reason;
        LL_WARNS("InRealmSidecar") << last_error_summary_ << LL_ENDL;
        return false;
    }
    stopLoopbackControl();
    spec_ = spec;
    last_error_summary_.clear();

    // Preflight dependencies BEFORE spawning the streaming session so missing
    // `av`/`aiortc` native modules or `ffmpeg` fail immediately with a fix hint.
    std::string preflight_detail;
    if (!preflightDependencies(spec, preflight_detail))
    {
        last_error_summary_ = preflight_detail;
        state_ = SidecarHostState::Stopped;
        child_exited_ = true;
        cleanupChildResources();
        LL_WARNS("InRealmSidecar") << preflight_detail << LL_ENDL;
        return false;
    }
    allow_control_ = allow_control;
    enable_companion_bridge_ = enable_companion_bridge || allow_control;
    control_attached_ = false;
    child_exited_ = false;
    failure_logged_ = false;
    removeTempFiles();

    if (!spawnChild(spec))
    {
        last_error_summary_ = "Failed to spawn Sidecar process (executable or python not launchable).";
        child_exited_ = true;
        state_ = SidecarHostState::Failed;
        LL_WARNS("InRealmSidecar") << "Failed to spawn Sidecar child process" << LL_ENDL;
        return false;
    }
    start_ms_ = nowMs();
    state_ = SidecarHostState::Starting;
    LL_INFOS("InRealmSidecar") << "Started Sidecar child pid=" << child_pid_
        << " allow_control=" << (allow_control ? "true" : "false")
        << " companion_bridge=" << (enable_companion_bridge_ ? "true" : "false") << LL_ENDL;
    return true;
}

void InRealmSidecarHost::stop()
{
    stopLoopbackControl();
    if (state_ == SidecarHostState::Stopped)
    {
        return;
    }
    if (state_ != SidecarHostState::Stopping)
    {
        signalChildGraceful();
        state_ = SidecarHostState::Stopping;
        stop_deadline_ms_ = nowMs() + 6500;
    }
}

void InRealmSidecarHost::stopBlocking(double timeout_seconds)
{
    stop();
    const auto deadline = std::chrono::steady_clock::now()
        + std::chrono::milliseconds(static_cast<long long>(timeout_seconds * 1000));
    while (state_ != SidecarHostState::Stopped && std::chrono::steady_clock::now() < deadline)
    {
        processFrameTick();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!child_exited_)
    {
        forceKillChild();
        for (int i = 0; i < 20 && !childExitedNonBlocking(); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    cleanupChildResources();
    removeTempFiles();
    state_ = SidecarHostState::Stopped;
}

void InRealmSidecarHost::processFrameTick()
{
    InRealmLocalLoopbackTransport::drainMainThreadCommands();
    if (state_ == SidecarHostState::Stopped)
    {
#ifdef _WIN32
        // Auto-attach to a standalone InRealmStream.exe Sidecar writing its loopback discovery file.
        static uint64_t s_last_probe_ms = 0;
        static bool s_external_attached = false;
        static std::string s_external_token;
        const uint64_t now_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        if (now_ms - s_last_probe_ms >= 1000)
        {
            s_last_probe_ms = now_ms;
            const char* local_app = std::getenv("LOCALAPPDATA");
            if (local_app && local_app[0])
            {
                const std::string ext_file = std::string(local_app) + "\\InRealmStreamSidecar\\companion.json";
                const std::string content = readFileBounded(ext_file, 16384);
                if (!content.empty())
                {
                    try
                    {
                        const auto parsed = boost::json::parse(content);
                        if (parsed.is_object())
                        {
                            const auto& obj = parsed.as_object();
                            auto it_port = obj.find("port");
                            auto it_tok = obj.find("token");
                            if (it_port != obj.end() && it_tok != obj.end() && it_tok->value().is_string())
                            {
                                const int64_t p = it_port->value().to_number<int64_t>();
                                const std::string tok(it_tok->value().as_string().c_str());
                                if (p > 0 && p <= 65535 && tok.size() >= 16 && (!s_external_attached || tok != s_external_token))
                                {
                                    auto& bridge = InRealmCompanionBridge::getInstance();
                                    bridge.stopTransport();
                                    InRealmCompanionSlAdapter::beginMobileStream();
                                    bridge.setCommandHandler(&InRealmCompanionSlAdapter::handleCommand);
                                    bridge.setTransport(std::make_unique<InRealmLocalLoopbackTransport>(tok));
                                    if (bridge.startTransport(static_cast<uint16_t>(p)))
                                    {
                                        bridge.setControlMode(ViewerControlMode::MobileWebStream);
                                        s_external_attached = true;
                                        s_external_token = tok;
                                        LL_INFOS("InRealmSidecar") << "Auto-attached external InRealmStream Companion on 127.0.0.1:" << p << LL_ENDL;
                                    }
                                    else
                                    {
                                        bridge.setTransport(nullptr);
                                        InRealmCompanionSlAdapter::endMobileStream();
                                    }
                                }
                            }
                        }
                    }
                    catch (...)
                    {
                    }
                }
                else if (s_external_attached)
                {
                    s_external_attached = false;
                    s_external_token.clear();
                    InRealmCompanionSlAdapter::endMobileStream();
                    InRealmCompanionBridge::getInstance().setControlMode(ViewerControlMode::DesktopLocal);
                    InRealmCompanionBridge::getInstance().stopTransport();
                    InRealmCompanionBridge::getInstance().setTransport(nullptr);
                    LL_INFOS("InRealmSidecar") << "Detached external InRealmStream Companion." << LL_ENDL;
                }
            }
        }
#endif
        return;
    }
    childExitedNonBlocking();

    if (state_ == SidecarHostState::Starting || state_ == SidecarHostState::Running)
    {
        if (child_exited_)
        {
            stopLoopbackControl();
            cleanupChildResources();
            removeTempFiles();
            state_ = SidecarHostState::Failed;
            if (!failure_logged_)
            {
                failure_logged_ = true;
                LL_WARNS("InRealmSidecar") << "Sidecar exited unexpectedly; stream marked failed." << LL_ENDL;
            }
            return;
        }

        if (state_ == SidecarHostState::Starting)
        {
            if (nonEmptyFileExists(spec_.ready_file))
            {
                state_ = SidecarHostState::Running;
                LL_INFOS("InRealmSidecar") << "Sidecar session ready." << LL_ENDL;
            }
            else if (nowMs() - start_ms_ > 30000)
            {
                LL_WARNS("InRealmSidecar") << "Sidecar ready-file timeout; stopping child." << LL_ENDL;
                stop();
                return;
            }
        }

        if (enable_companion_bridge_ && !control_attached_)
        {
            tryAttachLoopbackControl();
        }
        return;
    }

    if (state_ == SidecarHostState::Stopping)
    {
        if (child_exited_)
        {
            cleanupChildResources();
            removeTempFiles();
            state_ = SidecarHostState::Stopped;
            LL_INFOS("InRealmSidecar") << "Sidecar stopped cleanly." << LL_ENDL;
            return;
        }
        if (nowMs() >= stop_deadline_ms_)
        {
            forceKillChild();
            childExitedNonBlocking();
            if (child_exited_)
            {
                cleanupChildResources();
                removeTempFiles();
                state_ = SidecarHostState::Stopped;
            }
        }
    }
}

bool InRealmSidecarHost::spawnChild(const policy::SidecarLaunchSpec& spec)
{
    const std::vector<std::string> args = policy::buildSidecarArgv(spec, allow_control_, enable_companion_bridge_);
    std::vector<char*> raw_argv;
    raw_argv.reserve(args.size() + 1);
    for (const std::string& a : args) raw_argv.push_back(const_cast<char*>(a.c_str()));
    raw_argv.push_back(nullptr);

#ifdef _WIN32
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = TRUE;
    HANDLE hLog = CreateFileW(widenUtf8(spec.log_file).c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hLog == INVALID_HANDLE_VALUE) return false;

    const std::string cmdline_utf8 = policy::buildWindowsCommandLine(args);
    std::wstring cmdline = widenUtf8(cmdline_utf8);
    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');

    std::vector<wchar_t> child_environment = buildChildEnvironmentBlock(spec.owner_key);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hLog;
    si.hStdError = hLog;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    // Only the child receives the Owner API key; the Viewer process environment
    // is never mutated and unrelated subprocesses cannot inherit this credential.
    const BOOL ok = CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, child_environment.data(), nullptr, &si, &pi);
    CloseHandle(hLog);

    if (!ok)
    {
        return false;
    }
    CloseHandle(pi.hThread);
    process_handle_ = pi.hProcess;
    child_pid_ = static_cast<long long>(pi.dwProcessId);
    return true;
#else
    // Build argv strings BEFORE fork so child does zero heap allocation after fork.
    const pid_t pid = fork();
    if (pid < 0)
    {
        return false;
    }
    if (pid == 0)
    {
        // Child: new session/process group so group signals also reach FFmpeg grandchildren.
        (void)setsid();
#ifdef __linux__
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);
#endif
        int log_fd = open(spec.log_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (log_fd >= 0)
        {
            (void)dup2(log_fd, STDOUT_FILENO);
            (void)dup2(log_fd, STDERR_FILENO);
            if (log_fd > STDERR_FILENO) close(log_fd);
        }
        const int null_fd = open("/dev/null", O_RDONLY);
        if (null_fd >= 0)
        {
            (void)dup2(null_fd, STDIN_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        if (!spec.owner_key.empty())
        {
            (void)setenv("INREALM_OWNER_API_KEY", spec.owner_key.c_str(), 1);
        }
        unsetenv("INREALM_COMPANION_TOKEN");
        (void)setenv("PYTHONUNBUFFERED", "1", 1);
        execvp(raw_argv[0], raw_argv.data());
        _exit(127); // exec failed: exit immediately without running Viewer atexit handlers
    }
    child_pid_ = static_cast<long long>(pid);
    return true;
#endif
}

bool InRealmSidecarHost::childExitedNonBlocking()
{
    if (child_exited_)
    {
        return true;
    }
#ifdef _WIN32
    HANDLE h = static_cast<HANDLE>(process_handle_);
    if (!h) { child_exited_ = true; return true; }
    if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0)
    {
        child_exited_ = true;
        return true;
    }
    return false;
#else
    if (child_pid_ <= 0) { child_exited_ = true; return true; }
    int status = 0;
    const pid_t r = waitpid(static_cast<pid_t>(child_pid_), &status, WNOHANG);
    if (r == static_cast<pid_t>(child_pid_) || (r < 0 && errno == ECHILD))
    {
        child_exited_ = true;
        return true;
    }
    return false;
#endif
}

void InRealmSidecarHost::signalChildGraceful()
{
    if (child_exited_ || child_pid_ <= 0) return;
#ifdef _WIN32
    // CREATE_NO_WINDOW children have no shared console for Ctrl events. Prefer the
    // authenticated loopback HTTP /shutdown endpoint (runs identical graceful path
    // as SIGINT: close Gateway session, stop FFmpeg, remove discovery file). Only
    // force-kill if no loopback listener exists (non-control mode); Stopping state
    // still applies TerminateProcess at stop_deadline_ms_ if graceful close stalls.
    const std::string content = readFileBounded(spec_.discovery_file, 16384);
    std::string token;
    uint16_t port = 0;
    if (!content.empty() && policy::parseCompanionDiscovery(content, child_pid_, token, port))
    {
        const std::string url = "http://127.0.0.1:" + std::to_string(port) + "/shutdown";
        LLCoros::instance().launch("InRealmSidecarHttpShutdown", [url, token]() {
            try
            {
                auto options = std::make_shared<LLCore::HttpOptions>();
                options->setFollowRedirects(false);
                options->setTimeout(4);
                options->setTransferTimeout(4);
                options->setRetries(1);
                auto headers = std::make_shared<LLCore::HttpHeaders>();
                headers->append("X-InRealm-Companion-Token", token);
                headers->append("Content-Type", "application/json");
                auto adapter = std::make_shared<LLCoreHttpUtil::HttpCoroutineAdapter>(
                    "InRealmSidecarShutdown", LLCore::HttpRequest::DEFAULT_POLICY_ID);
                auto request = std::make_shared<LLCore::HttpRequest>();
                LLCore::BufferArray::ptr_t body(new LLCore::BufferArray());
                const std::string empty_json = "{}";
                body->append(empty_json.data(), empty_json.size());
                adapter->postRawAndSuspend(request, url, body, options, headers);
            }
            catch (const std::exception&)
            {
            }
        });
        return;
    }
    forceKillChild();
#else
    const pid_t p = static_cast<pid_t>(child_pid_);
    if (kill(-p, SIGTERM) != 0) { (void)kill(p, SIGTERM); }
#endif
}

void InRealmSidecarHost::forceKillChild()
{
    if (child_exited_) return;
#ifdef _WIN32
    HANDLE h = static_cast<HANDLE>(process_handle_);
    if (h) TerminateProcess(h, 1);
#else
    if (child_pid_ > 0)
    {
        const pid_t p = static_cast<pid_t>(child_pid_);
        (void)kill(-p, SIGKILL);
        (void)kill(p, SIGKILL);
    }
#endif
}

void InRealmSidecarHost::cleanupChildResources()
{
#ifdef _WIN32
    if (process_handle_)
    {
        CloseHandle(static_cast<HANDLE>(process_handle_));
        process_handle_ = nullptr;
    }
#endif
    child_pid_ = 0;
}

void InRealmSidecarHost::removeTempFiles()
{
    std::error_code ec;
    if (!spec_.discovery_file.empty()) std::filesystem::remove(std::filesystem::u8path(spec_.discovery_file), ec);
    ec.clear();
    if (!spec_.ready_file.empty()) std::filesystem::remove(std::filesystem::u8path(spec_.ready_file), ec);
    ec.clear();
    if (!spec_.log_file.empty()) std::filesystem::remove(std::filesystem::u8path(spec_.log_file + ".deps.json"), ec);
}

bool InRealmSidecarHost::preflightDependencies(const policy::SidecarLaunchSpec& spec, std::string& detail)
{
    detail.clear();
    const policy::SidecarLaunchSpec pre_spec = spec;
    const auto args = policy::buildSidecarPreflightArgv(pre_spec);
    std::vector<char*> raw_argv;
    raw_argv.reserve(args.size() + 1);
    for (const std::string& a : args) raw_argv.push_back(const_cast<char*>(a.c_str()));
    raw_argv.push_back(nullptr);

    const std::string out_path = spec.log_file + ".deps.json";
    {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(out_path).parent_path(), ec);
    }

    bool timed_out = false;
    int exit_code = -1;

#ifdef _WIN32
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle = TRUE;
    HANDLE hOut = CreateFileW(widenUtf8(out_path).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE)
    {
        detail = "Cannot create preflight output file.";
        return false;
    }
    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOut;
    si.hStdError = hOut;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    std::wstring cmdline = widenUtf8(policy::buildWindowsCommandLine(args));
    std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
    cmd_buf.push_back(L'\0');
    // Do NOT pass the Owner API key to the dependency-only preflight process.
    std::vector<wchar_t> preflight_environment = buildChildEnvironmentBlock({});
    const BOOL ok = CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, preflight_environment.data(), nullptr, &si, &pi);
    CloseHandle(hOut);
    if (!ok)
    {
        detail = std::string("Sidecar executable/Python not found: ") + (spec.frozen_exe_path.empty() ? spec.python_path : spec.frozen_exe_path);
        return false;
    }
    CloseHandle(pi.hThread);
    const DWORD wait_rc = WaitForSingleObject(pi.hProcess, 8000);
    if (wait_rc == WAIT_OBJECT_0)
    {
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        exit_code = static_cast<int>(code);
    }
    else
    {
        timed_out = true;
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000);
    }
    CloseHandle(pi.hProcess);
#else
    const pid_t pid = fork();
    if (pid < 0)
    {
        detail = "Failed to fork Sidecar preflight process.";
        return false;
    }
    if (pid == 0)
    {
        (void)setsid();
        int fd = open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0)
        {
            (void)dup2(fd, STDOUT_FILENO);
            (void)dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO) close(fd);
        }
        const int null_fd = open("/dev/null", O_RDONLY);
        if (null_fd >= 0)
        {
            (void)dup2(null_fd, STDIN_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        unsetenv("INREALM_OWNER_API_KEY");
        unsetenv("INREALM_COMPANION_TOKEN");
        execvp(raw_argv[0], raw_argv.data());
        _exit(127);
    }
    const uint64_t deadline = nowMs() + 8000;
    bool reaped = false;
    int status = 0;
    while (nowMs() < deadline)
    {
        const pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) { reaped = true; break; }
        if (r < 0) { break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    if (!reaped)
    {
        timed_out = true;
        (void)kill(-pid, SIGKILL);
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, &status, 0);
    }
    if (reaped && WIFEXITED(status)) exit_code = WEXITSTATUS(status);
#endif

    const std::string out_text = readFileBounded(out_path, 65536);
    {
        std::error_code ec;
        std::filesystem::remove(std::filesystem::u8path(out_path), ec);
    }
    if (!timed_out && exit_code == 0 && policy::sidecarPreflightJsonOk(out_text))
    {
        return true;
    }

    std::string missing_hint;
    const std::size_t mpos = out_text.find("\"missing\":[");
    if (mpos != std::string::npos)
    {
        const std::size_t close_pos = out_text.find(']', mpos + 10);
        if (close_pos != std::string::npos)
        {
            std::string raw = out_text.substr(mpos + 10, close_pos - (mpos + 10));
            std::string clean;
            for (const char ch : raw)
            {
                if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == ',' || ch == ' ' || ch == '-') clean.push_back(ch);
            }
            if (!clean.empty()) missing_hint = " missing=[" + clean.substr(0, 120) + "]";
        }
    }

    if (!spec.frozen_exe_path.empty())
    {
        detail = timed_out ? "Bundled Sidecar --check-deps timed out."
            : ("Bundled Sidecar dependency preflight failed (ffmpeg or runtime component missing)." + missing_hint);
    }
    else
    {
        const std::string req_file = (std::filesystem::path(spec.script_path).parent_path() / "requirements.txt").string();
        std::string base = timed_out ? "Python dependency preflight timed out. "
            : ("Python/ffmpeg dependency check failed. Install with: \"" + spec.python_path + "\" -m pip install -r \"" + req_file + "\" ");
        base += missing_hint;
        detail = base.substr(0, 480);
    }
    return false;
}

void InRealmSidecarHost::stopLoopbackControl()
{
    if (!control_attached_) return;
    auto& bridge = InRealmCompanionBridge::getInstance();
    bridge.setControlMode(ViewerControlMode::DesktopLocal);
    bridge.stopTransport();
    bridge.setTransport(nullptr);
    control_attached_ = false;
}

void InRealmSidecarHost::tryAttachLoopbackControl()
{
    const std::string content = readFileBounded(spec_.discovery_file, 16384);
    if (content.empty()) return;
    std::string token;
    uint16_t port = 0;
    if (!policy::parseCompanionDiscovery(content, child_pid_, token, port))
    {
        return;
    }

    auto& bridge = InRealmCompanionBridge::getInstance();
    bridge.setControlMode(ViewerControlMode::DesktopLocal);
    bridge.stopTransport();
    bridge.setTransport(std::make_unique<InRealmLocalLoopbackTransport>(token));
    if (bridge.startTransport(port))
    {
        bridge.setControlMode(ViewerControlMode::MobileWebStream);
        control_attached_ = true;
        LL_INFOS("InRealmSidecar") << "Auto-attached Companion loopback control on 127.0.0.1 port " << port << LL_ENDL;
    }
    else
    {
        bridge.setTransport(nullptr);
        LL_WARNS("InRealmSidecar") << "Failed to start local loopback transport for Sidecar" << LL_ENDL;
    }
}

std::string InRealmSidecarHost::watchUrl() const
{
    if (state_ != SidecarHostState::Running || spec_.ready_file.empty())
    {
        return {};
    }
    const std::string content = readFileBounded(spec_.ready_file, 16384);
    if (content.empty()) return {};
    try
    {
        const auto doc = boost::json::parse(content);
        if (!doc.is_object()) return {};
        const auto* value = doc.as_object().if_contains("watch_url");
        if (!value || !value->is_string()) return {};
        const std::string url(value->as_string().c_str(), value->as_string().size());
        if (url.size() > 2048 || (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0))
        {
            return {};
        }
        return url;
    }
    catch (const std::exception&)
    {
        return {};
    }
}

std::string InRealmSidecarHost::statusSummary() const
{
    const char* name = "stopped";
    switch (state_)
    {
        case SidecarHostState::Starting: name = "starting"; break;
        case SidecarHostState::Running: name = "running"; break;
        case SidecarHostState::Stopping: name = "stopping"; break;
        case SidecarHostState::Failed: name = "failed"; break;
        default: break;
    }
    return std::string("state=") + name + ", companion_bridge=" + (control_attached_ ? "attached" : "off") + (last_error_summary_.empty() ? "" : (", error=" + last_error_summary_));
}
} // namespace inrealm::companion
