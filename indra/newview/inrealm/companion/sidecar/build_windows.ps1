[CmdletBinding()]
param(
    [string]$Python = "python",
    [string]$Ffmpeg = "ffmpeg",
    [switch]$BundleFfmpeg
)
$ErrorActionPreference = "Stop"
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $Here
try {
    $VenvDir = Join-Path $Here ".venv-build"
    $VenvPython = Join-Path $VenvDir "Scripts/python.exe"
    if (-not (Test-Path -LiteralPath $VenvPython -PathType Leaf)) {
        & $Python -m venv $VenvDir
        if ($LASTEXITCODE -ne 0) { throw "Could not create Sidecar build virtual environment ($LASTEXITCODE)." }
    }
    & $VenvPython -m pip install --upgrade pip
    if ($LASTEXITCODE -ne 0) { throw "Could not upgrade pip in Sidecar build environment ($LASTEXITCODE)." }
    & $VenvPython -m pip install -r requirements.txt
    if ($LASTEXITCODE -ne 0) { throw "Could not install Sidecar runtime dependencies ($LASTEXITCODE)." }
    & $VenvPython -m pip install -r requirements-build.txt
    if ($LASTEXITCODE -ne 0) { throw "Could not install Sidecar build dependencies ($LASTEXITCODE)." }

    $FfmpegPath = $null
    try {
        $FfmpegCommand = Get-Command $Ffmpeg -ErrorAction Stop
        $FfmpegPath = $FfmpegCommand.Source
    }
    catch {
        $FfmpegPath = (& $VenvPython -c "import imageio_ffmpeg; print(imageio_ffmpeg.get_ffmpeg_exe())").Trim()
        if ($LASTEXITCODE -ne 0 -or -not $FfmpegPath) {
            throw "FFmpeg was not found on PATH and imageio-ffmpeg fallback failed."
        }
    }
    if (-not (Test-Path -LiteralPath $FfmpegPath -PathType Leaf)) {
        throw "FFmpeg executable not found: $FfmpegPath"
    }
    # Normalize the imageio-ffmpeg versioned filename to ffmpeg.exe so
    # shutil.which("ffmpeg") behaves the same on developer PCs and CI runners.
    # This test copy is not included in the Viewer Sidecar package.
    $FfmpegTestDir = Join-Path $env:TEMP "inrealm-sidecar-ffmpeg"
    New-Item -ItemType Directory -Force -Path $FfmpegTestDir | Out-Null
    $FfmpegTestPath = Join-Path $FfmpegTestDir "ffmpeg.exe"
    if ((Resolve-Path -LiteralPath $FfmpegPath).Path -ne $FfmpegTestPath) {
        Copy-Item -LiteralPath $FfmpegPath -Destination $FfmpegTestPath -Force
    }
    $FfmpegPath = $FfmpegTestPath
    $env:PATH = $FfmpegTestDir + ";" + $env:PATH

    & $VenvPython -m unittest discover -s tests -p "test_*.py" -v
    if ($LASTEXITCODE -ne 0) { throw "Sidecar unit tests failed ($LASTEXITCODE)." }

    $Entry = Join-Path $Here "inrealm_stream_sidecar.py"
    $PyInstallerArgs = @(
        "--noconfirm", "--clean", "--onefile",
        "--name", "inrealm-stream-sidecar",
        "--collect-all", "aiohttp",
        "--collect-all", "av",
        "--collect-all", "aiortc",
        "--collect-all", "aioice",
        "--collect-all", "pylibsrtp",
        "--collect-all", "cryptography",
        "--collect-all", "sounddevice",
        "--hidden-import", "aiohttp",
        "--hidden-import", "av",
        "--hidden-import", "aiortc",
        "--hidden-import", "aioice",
        "--hidden-import", "pylibsrtp",
        "--hidden-import", "cryptography.hazmat.bindings._rust",
        "--hidden-import", "sounddevice",
        $Entry
    )
    & $VenvPython -m PyInstaller @PyInstallerArgs
    if ($LASTEXITCODE -ne 0) { throw "PyInstaller failed ($LASTEXITCODE)." }

    $Exe = Join-Path $Here "dist\inrealm-stream-sidecar.exe"
    if (-not (Test-Path -LiteralPath $Exe -PathType Leaf)) {
        throw "Expected frozen executable was not created: $Exe"
    }

    $Output = & $Exe --check-deps --ffmpeg $FfmpegPath 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "Frozen Sidecar preflight failed: $($Output -join [Environment]::NewLine)"
    }
    $Status = ($Output -join "").Trim() | ConvertFrom-Json
    if (-not $Status.ok -or $Status.missing.Count -ne 0) {
        throw "Frozen Sidecar dependency report is not healthy: $($Output -join '')"
    }

    $OutDir = Join-Path $Here "dist\inrealm-sidecar-package"
    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
    Copy-Item -LiteralPath $Exe -Destination $OutDir
    if ($BundleFfmpeg) {
        Copy-Item -LiteralPath $FfmpegPath -Destination (Join-Path $OutDir "ffmpeg.exe") -Force
    }
    Copy-Item -LiteralPath (Join-Path $Here "README.md") -Destination $OutDir
@"
InRealm Stream Sidecar Windows package
======================================

The executable bundles the Python runtime, WebRTC dependencies, and optional PortAudio/sounddevice support for mobile microphone uplink.
FFmpeg is intentionally external: install a Windows FFmpeg build and configure
InRealmStreamFfmpegPath in the Viewer debug settings to the full ffmpeg.exe path.

Preflight:
  inrealm-stream-sidecar.exe --check-deps --ffmpeg "C:\path\to\ffmpeg.exe"

Do not put Owner API keys or publisher credentials in command-line arguments.
The Viewer passes the Owner key through the child process environment.

Optional phone microphone uplink requires a virtual audio cable. Configure
InRealmStreamAudioUplinkDevice to its playback endpoint (for example, CABLE Input)
and select the matching recording endpoint (CABLE Output) as the Viewer Voice
input device. The setting is empty by default; no microphone is opened unless
the phone user explicitly enables it in Voice mode.
"@ | Set-Content -Encoding UTF8 (Join-Path $OutDir "INSTALL.txt")
    Write-Host "Frozen Sidecar package ready: $OutDir"
}
finally {
    Pop-Location
}
