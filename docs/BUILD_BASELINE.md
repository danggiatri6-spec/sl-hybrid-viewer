# BUILD_BASELINE — M0.5 Windows Build Status

> **Status**: **BLOCKED** (Missing MSVC v143 C++ Workload)  
> **Date**: 2026-12-07  
> **Upstream Commit**: `dafb28b207a4c0f96235a3789f289d5c843025a2`  
> **Branch**: `hybridworld-dev`

## 1. Environment Inventory

- **OS**: Windows 10 Pro (10.0.19041)
- **Visual Studio**: Visual Studio Professional 2022 `17.12.3` at `F:\Program Files\Microsoft Visual Studio\2022\Professional`
- **Missing Component**: `Microsoft.VisualStudio.Component.VC.Tools.x86.x64` (MSVC v143 C++ build tools)
- **Installed Tools**:
  - `git` 2.55.0
  - `python` 3.12.8 (`py -3.12`)
  - `autobuild` 3.10.2 (`C:\Users\Administrator\AppData\Roaming\Python\Python312\Scripts\autobuild.exe`)
  - `cmake` 4.5.1 (`K:\UVW\tools\cmake\bin\cmake.exe`)
  - `ninja` (`K:\UVW\tools\ninja\ninja.exe`)
  - `clang++` 23.1.6 `x86_64-w64-windows-gnu` (`K:\UVW\tools\llvm-mingw\bin\clang++.exe`)

## 2. Exact Command & Failure Log

Command run in `J:\sl-hybrid-viewer`:
```powershell
$env:PATH = "C:\Users\Administrator\AppData\Roaming\Python\Python312\Scripts;K:\UVW\tools\cmake\bin;K:\UVW\tools\ninja;" + $env:PATH
$env:AUTOBUILD_VSVER = "170"
$env:AUTOBUILD_ADDRSIZE = "64"
autobuild configure -c ReleaseOS 2>&1 | Tee-Object -FilePath "logs\m0_5_build.log"
```

Result (`logs/m0_5_build.log`):
```text
ERROR: AUTOBUILD_VSVER=170 unsupported, is Visual Studio 170 installed? (vswhere couldn't find)
```

## 3. Resolution Required for Full Viewer Build

Install **Desktop development with C++** (`Microsoft.VisualStudio.Component.VC.Tools.x86.x64` + Windows 10/11 SDK) in Visual Studio Installer on `F:\`, then re-run:
```powershell
autobuild configure -c ReleaseOS
autobuild build -c ReleaseOS --no-configure
```

## 4. Parallel Verification Path Used Meanwhile

Because `cmake` 4.5.1, `ninja`, and `clang++` 23.1.6 are operational, all self-contained `hybridworld/` core C++ logic (state machine, scene transform math, object filter rules, dual-coordinate adapter, local character controller, input router, and M4 sync protocol) is compiled and unit-tested natively via `indra/newview/hybridworld/CMakeLists.standalone.txt` (CTest) while keeping the Viewer integration hooks cleanly wired into `indra/newview/`.
