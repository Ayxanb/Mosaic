# Installs the Windows toolchain with winget, sets PATH and VULKAN_SDK, then builds.
# Usage: setup.bat [-SkipBuild] [-Preset <name>]
param(
    [string]$Preset = 'win-mingw-debug',
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot

function Update-SessionEnvironment {
    $machine = [Environment]::GetEnvironmentVariable('Path', 'Machine')
    $user = [Environment]::GetEnvironmentVariable('Path', 'User')
    $env:Path = "$machine;$user"
    $sdk = [Environment]::GetEnvironmentVariable('VULKAN_SDK', 'Machine')
    if (-not $sdk) { $sdk = [Environment]::GetEnvironmentVariable('VULKAN_SDK', 'User') }
    if ($sdk) { $env:VULKAN_SDK = $sdk }
}

# The directories a new terminal searches, in order: the system PATH, then the user PATH.
function Get-SavedPath {
    foreach ($scope in 'Machine', 'User') {
        [Environment]::GetEnvironmentVariable('Path', $scope) -split ';' |
            Where-Object { $_ } | ForEach-Object { $_.TrimEnd('\') }
    }
}

# Puts a directory first in this session, and saves it in the user PATH if it is missing from PATH.
function Add-ToPath([string]$dir) {
    if (@(Get-SavedPath) -notcontains $dir.TrimEnd('\')) {
        # The registry gives the unexpanded value, so entries such as %USERPROFILE%\bin survive.
        $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $true)
        try {
            $user = $key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            $value = (@($dir) + @("$user" -split ';' | Where-Object { $_ })) -join ';'
            $key.SetValue('Path', $value, [Microsoft.Win32.RegistryValueKind]::ExpandString)
        } finally { $key.Close() }
        # Deleting a variable that does not exist only tells running programs to reload PATH.
        [Environment]::SetEnvironmentVariable('MOSAIC_SETUP_REFRESH', $null, 'User')
    }
    $env:Path = "$dir;$env:Path"
}

function Install-Package([string]$id, [string]$version) {
    Write-Host "Installing $id $version"
    $wingetArgs = @('install', '--id', $id, '-e', '--silent',
        '--accept-package-agreements', '--accept-source-agreements')
    if ($version) { $wingetArgs += @('--version', $version) }
    & winget @wingetArgs
    if ($LASTEXITCODE -ne 0) { throw "winget could not install $id (exit code $LASTEXITCODE)." }
    Update-SessionEnvironment
}

function Test-Tool([string]$exe, [string]$pattern) {
    if ($exe -like '*\WindowsApps\*') { return $false }  # Microsoft Store placeholder
    try { $output = (& $exe --version) -join "`n" } catch { return $false }
    return $output -match $pattern
}

# Warns when a new terminal would start an unsuitable program of the same name instead of $exe.
function Test-NewTerminal($tool, [string]$exe) {
    $first = Get-SavedPath | ForEach-Object { "$_\$($tool.Name).exe" } |
        Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($first -and $first -ne $exe -and -not (Test-Tool $first $tool.Pattern)) {
        Write-Warning ("New terminals will find $first before $exe. Move " +
            "$(Split-Path -Parent $exe) above it in the system PATH, or remove the other one.")
    }
}

# Returns the path of the first candidate that runs and matches the pattern.
function Find-Tool([string]$name, [string[]]$globs, [string]$pattern) {
    $candidates = @(Get-Command $name -All -CommandType Application -ErrorAction SilentlyContinue |
        ForEach-Object { $_.Source })
    foreach ($glob in $globs) {
        $candidates += @(Get-Item $glob -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
    }
    foreach ($exe in $candidates) {
        if (Test-Tool $exe $pattern) { return $exe }
    }
    return $null
}

function Require-Tool($tool) {
    $exe = Find-Tool $tool.Name $tool.Globs $tool.Pattern
    if (-not $exe) {
        Install-Package $tool.Id $tool.Version
        $exe = Find-Tool $tool.Name $tool.Globs $tool.Pattern
    }
    if (-not $exe) { throw "$($tool.Name) was not found after installing $($tool.Id)." }
    Add-ToPath (Split-Path -Parent $exe)
    Test-NewTerminal $tool $exe
    Write-Host "OK  $($tool.Name): $exe"
}

if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
    throw 'winget is missing. Install "App Installer" from the Microsoft Store, then run setup again.'
}
Update-SessionEnvironment

$packages = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages"
$tools = @(
    @{ Name = 'git'; Id = 'Git.Git'; Pattern = 'git version'
       Globs = @("$env:ProgramFiles\Git\cmd\git.exe") },
    @{ Name = 'cmake'; Id = 'Kitware.CMake'; Pattern = 'cmake version (3\.(2[5-9]|[3-9]\d)|[4-9]\.)'
       Globs = @("$env:ProgramFiles\CMake\bin\cmake.exe") },
    @{ Name = 'ninja'; Id = 'Ninja-build.Ninja'; Pattern = '^\d+\.\d+'
       Globs = @("$packages\Ninja-build.Ninja_*\ninja.exe") },
    @{ Name = 'python'; Id = 'Python.Python.3.13'; Pattern = 'Python 3\.'
       Globs = @("$env:LOCALAPPDATA\Programs\Python\Python3*\python.exe",
                 "$env:ProgramFiles\Python3*\python.exe") },
    # Must be LLVM-MinGW (windows-gnu); a Visual Studio clang does not work with these presets.
    @{ Name = 'clang++'; Id = 'MartinStorsjo.LLVM-MinGW.UCRT'; Version = '22.1.3-20260407'
       Pattern = 'clang version (1[7-9]|[2-9]\d)\.[\s\S]*windows-gnu'
       Globs = @("$packages\MartinStorsjo.LLVM-MinGW.UCRT_*\llvm-mingw-*\bin\clang++.exe") }
)
foreach ($tool in $tools) { Require-Tool $tool }

function Test-VulkanSdk {
    if (-not $env:VULKAN_SDK) { return $false }
    $header = Join-Path $env:VULKAN_SDK 'Include\vulkan\vulkan_core.h'
    return (Test-Path $header) -and (Select-String -Path $header -Pattern 'VK_API_VERSION_1_4' -Quiet)
}
if (-not (Test-VulkanSdk)) { Install-Package 'KhronosGroup.VulkanSDK' '1.4.341.1' }
if (-not (Test-VulkanSdk)) { throw 'Vulkan SDK 1.4 was not found. Restart Windows and run setup again.' }
Write-Host "OK  VULKAN_SDK: $env:VULKAN_SDK"

if ($SkipBuild) {
    Write-Host 'Setup finished. Open a new terminal to use the tools.'
    exit 0
}

Set-Location $repo

# A build folder copied from another computer or location holds stale absolute paths.
$cache = Join-Path $repo "build\$Preset\CMakeCache.txt"
if (Test-Path $cache) {
    $line = Select-String -Path $cache -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$' | Select-Object -First 1
    if ($line -and ($line.Matches[0].Groups[1].Value -replace '/', '\') -ne $repo) {
        Write-Host "Removing stale build\$Preset (it was configured in another location)."
        Remove-Item -Recurse -Force (Join-Path $repo "build\$Preset")
    }
}

$env:PYTHONDONTWRITEBYTECODE = '1'
& python scripts\verify.py --build-only --preset $Preset
if ($LASTEXITCODE -ne 0) { throw 'The build failed. See the logs in build\verify.' }
Write-Host "Setup finished. Programs are in build\$Preset\bin."
