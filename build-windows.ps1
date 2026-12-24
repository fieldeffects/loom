<#
.SYNOPSIS
Build Loom as C23 on Windows using Clang and Ninja (does not run it).
.DESCRIPTION
All dependencies (SDL3, Vulkan-Headers, Vulkan-Loader, glslang) are git
submodules built from source — no external SDK installation is required.

Requires Visual Studio or Build Tools with Desktop development with C++,
the Windows SDK, LLVM with C23 support, CMake 3.21+, Ninja, and Python 3
(glslang needs it at build time for the Vulkan renderer).

Tools are discovered on PATH, in LLVM's default location, or in Visual Studio.
Verified with LLVM 22.1.8 and CMake 3.31.12.

First time only:
    git submodule update --init --recursive

.EXAMPLE
.\build-windows.ps1
.EXAMPLE
.\build-windows.ps1 -Compiler clang-cl -Configuration Debug
.EXAMPLE
.\build-windows.ps1 -Renderer opengl
#>
[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel')]
    [string]$Configuration = 'Release',

    [ValidateSet('clang', 'clang-cl')]
    [string]$Compiler = 'clang',

    [ValidateSet('vulkan', 'opengl')]
    [string]$Renderer = 'vulkan',

    # Pass -DLOOM_TRACY=OFF to cmake (Tracy zones compile to no-ops).
    [switch]$NoTracy,

    # Relative paths are resolved against the repository, not the caller's directory.
    [string]$BuildDirectory = '',

    [ValidateRange(1, 1024)]
    [int]$Jobs = [Environment]::ProcessorCount
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Find-BuildTool {
    param([string]$Name, [string[]]$Candidates)
    $command = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    foreach ($candidate in $Candidates) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
    throw "Cannot find $Name. Install it or add its directory to PATH."
}

try {
    if ($env:OS -ne 'Windows_NT') { throw 'This script requires Windows.' }

    # Set up the MSVC + Windows SDK environment without invoking VsDevCmd.bat
    # (which internally hits cmd.exe's 8191-char input-line limit). We locate the
    # VS install and SDK via vswhere + registry and set INCLUDE/LIB/PATH directly.
    $vswhere = Find-BuildTool 'vswhere.exe' @(
        "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    )
    $vsPath = (& $vswhere -latest -prerelease -products '*' `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
        Select-Object -First 1)
    if (-not $vsPath) {
        throw 'Install Visual Studio Build Tools with Desktop development with C++ and a Windows SDK.'
    }

    # Latest MSVC toolset version under <vs>\VC\Tools\MSVC\
    $msvcVersion = Get-ChildItem -LiteralPath "$vsPath\VC\Tools\MSVC" -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty Name
    if (-not $msvcVersion) { throw "No MSVC toolset found under $vsPath\VC\Tools\MSVC" }

    # Latest Windows 10/11 SDK from the registry
    $sdkRoot = $null
    foreach ($hive in @('HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots',
                        'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows Kits\Installed Roots')) {
        $val = (Get-ItemProperty -LiteralPath $hive -Name KitsRoot10 -ErrorAction SilentlyContinue).KitsRoot10
        if ($val) { $sdkRoot = $val; break }
    }
    if (-not $sdkRoot) { throw 'Windows SDK not found. Install the Windows 10/11 SDK via the VS installer.' }
    $sdkVersion = Get-ChildItem -LiteralPath "$sdkRoot\Include" -ErrorAction SilentlyContinue |
        Where-Object { $_.PSIsContainer -and $_.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
        Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty Name
    if (-not $sdkVersion) { throw "No SDK version found under $sdkRoot\Include" }

    $msvcInclude = "$vsPath\VC\Tools\MSVC\$msvcVersion\include"
    $msvcLib     = "$vsPath\VC\Tools\MSVC\$msvcVersion\lib\x64"
    $msvcBin     = "$vsPath\VC\Tools\MSVC\$msvcVersion\bin\Hostx64\x64"
    $sdkInclude  = "$sdkRoot\Include\$sdkVersion"
    $sdkLib      = "$sdkRoot\Lib\$sdkVersion"
    $sdkBin      = "$sdkRoot\bin\$sdkVersion\x64"

    [Environment]::SetEnvironmentVariable('INCLUDE',
        "$msvcInclude;$sdkInclude\ucrt;$sdkInclude\um;$sdkInclude\shared", 'Process')
    [Environment]::SetEnvironmentVariable('LIB',
        "$msvcLib;$sdkLib\ucrt\x64;$sdkLib\um\x64", 'Process')
    $env:PATH = "$msvcBin;$sdkBin;$env:PATH"
    Write-Host "VS: $vsPath (MSVC $msvcVersion, SDK $sdkVersion)"

    $clang = Find-BuildTool "$Compiler.exe" @(
        "$env:ProgramFiles\LLVM\bin\$Compiler.exe",
        "$vsPath\VC\Tools\Llvm\x64\bin\$Compiler.exe",
        "$vsPath\VC\Tools\Llvm\bin\$Compiler.exe"
    )
    # clang-cl compiles both C and C++; clang has a separate C++ driver next to it.
    $clangxx = if ($Compiler -eq 'clang') { Join-Path (Split-Path -Parent $clang) 'clang++.exe' } else { $clang }
    $cmake = Find-BuildTool 'cmake.exe' @(
        "$env:ProgramFiles\CMake\bin\cmake.exe",
        "$vsPath\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
    )
    $ninja = Find-BuildTool 'ninja.exe' @(
        "$vsPath\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
    )

    # All third-party deps are submodules — verify they are initialized.
    # field is header-only and has no CMakeLists.txt, so check its main header instead.
    $requiredFiles = [ordered]@{
        'field'            = 'field.h'
        'glfw'             = 'CMakeLists.txt'
        's7'               = 's7.c'
        'third_party/SDL3' = 'CMakeLists.txt'
    }
    if ($Renderer -eq 'vulkan') {
        foreach ($sub in 'third_party/Vulkan-Headers', 'third_party/Vulkan-Loader', 'third_party/glslang') {
            $requiredFiles[$sub] = 'CMakeLists.txt'
        }
    }
    foreach ($sub in $requiredFiles.Keys) {
        if (-not (Test-Path -LiteralPath "$PSScriptRoot\$sub\$($requiredFiles[$sub])")) {
            throw "Submodule '$sub' is not initialized. Run: git submodule update --init --recursive"
        }
    }

    # Python 3 is needed by glslang at build time (for the Vulkan renderer).
    $python = $null
    if ($Renderer -eq 'vulkan') {
        $python = (Get-Command python.exe -ErrorAction SilentlyContinue | Select-Object -First 1).Source
        if (-not $python) { $python = (Get-Command python3.exe -ErrorAction SilentlyContinue | Select-Object -First 1).Source }
        if (-not $python) {
            throw 'Python 3 not found on PATH. Install it (e.g. winget install Python.Python.3.13) — glslang needs it at build time.'
        }
    }

    if (-not $BuildDirectory) {
        $BuildDirectory = "build\windows-$Compiler-$Configuration"
    }
    if (-not [IO.Path]::IsPathRooted($BuildDirectory)) {
        $BuildDirectory = Join-Path $PSScriptRoot $BuildDirectory
    }
    $BuildDirectory = [IO.Path]::GetFullPath($BuildDirectory)

    Write-Host "Building $Configuration with $clang"
    $cmakeArgs = @(
        "-S", $PSScriptRoot,
        "-B", $BuildDirectory,
        "-G", "Ninja",
        "-DCMAKE_C_COMPILER=$clang",
        '-DCMAKE_C_COMPILER_TARGET=x86_64-pc-windows-msvc',
        "-DCMAKE_CXX_COMPILER=$clangxx",
        '-DCMAKE_CXX_COMPILER_TARGET=x86_64-pc-windows-msvc',
        "-DCMAKE_MAKE_PROGRAM=$ninja",
        "-DCMAKE_BUILD_TYPE=$Configuration",
        "-DLOOM_RENDERER=$Renderer"
    )
    if ($python) { $cmakeArgs += "-DPython3_EXECUTABLE=$python" }
    if ($NoTracy) { $cmakeArgs += "-DLOOM_TRACY=OFF" }
    & $cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed (exit $LASTEXITCODE)." }

    & $cmake --build $BuildDirectory --config $Configuration --parallel $Jobs
    if ($LASTEXITCODE -ne 0) { throw "Build failed (exit $LASTEXITCODE)." }

    Write-Host "Built: $(Join-Path $BuildDirectory 'loom.exe')"
    exit 0
}
catch {
    Write-Error -Message $_ -ErrorAction Continue
    exit 1
}
