# Starts scripts/setup.py on Windows. Gets git and Python first, without administrator rights, and
# clones Mosaic into $HOME\Mosaic (or $env:MOSAIC_DIR) when this is not a file of a checkout:
#   irm https://raw.githubusercontent.com/Ayxanb/Mosaic/main/install.ps1 | iex
# In a checkout, with any options of setup.py:
#   powershell -ExecutionPolicy Bypass -File install.ps1 --check
& {
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'  # Its progress bar makes downloads many times slower.
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor 3072

    $mosaicHome = if ($env:MOSAIC_HOME) { $env:MOSAIC_HOME } else { "$env:LOCALAPPDATA\Mosaic" }

    function Test-Program([string]$program, [string]$pattern) {
        # The Microsoft Store puts a python.exe on PATH that only opens the store.
        if (-not $program -or $program -like '*\WindowsApps\*') { return $false }
        try { return ((& $program --version) -join ' ') -match $pattern } catch { return $false }
    }

    # The path of a program on PATH, or of a private copy that is downloaded once.
    function Get-Program([string]$name, [string]$pattern, [string]$folder, [string]$exe, [string]$url, [string]$sha256) {
        foreach ($found in @(Get-Command $name -All -CommandType Application -ErrorAction SilentlyContinue)) {
            if (Test-Program $found.Source $pattern) { return $found.Source }
        }
        $directory = Join-Path $mosaicHome "tools\$folder"
        $program = Join-Path $directory $exe
        if (Test-Program $program $pattern) { return $program }
        Write-Host "Installing $folder into $directory"
        $archive = Join-Path $mosaicHome "downloads\$folder.zip"
        New-Item -ItemType Directory -Force (Split-Path $archive), (Split-Path $directory) | Out-Null
        Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $archive
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash -ne $sha256) {
            Remove-Item -LiteralPath $archive
            throw "The download of $folder has the wrong checksum. Run this again."
        }
        if (Test-Path -LiteralPath $directory) { Remove-Item -Recurse -Force -LiteralPath $directory }
        Expand-Archive -LiteralPath $archive -DestinationPath $directory
        Remove-Item -LiteralPath $archive
        if (-not (Test-Program $program $pattern)) { throw "$program does not run." }
        return $program
    }

    $git = Get-Program 'git' 'git version' 'git-2.56.1' 'cmd\git.exe' `
        'https://github.com/git-for-windows/git/releases/download/v2.56.1.windows.2/MinGit-2.56.1.2-64-bit.zip' `
        'e9a9cad9be796c049d2bf709aadb728d85615011675b8e0c67548bda66f30d28'
    $python = Get-Program 'python' 'Python 3\.1[1-9]' 'python-3.13.17' 'tools\python.exe' `
        'https://api.nuget.org/v3-flatcontainer/python/3.13.17/python.3.13.17.nupkg' `
        'dce409744b088f94c6e37ba41f8100c384c27e029e843237364c602d30d475e5'
    $env:Path = "$(Split-Path $git);$(Split-Path $python);$env:Path"

    if ($PSScriptRoot -and (Test-Path -LiteralPath "$PSScriptRoot\scripts\setup.py")) {
        $repo = $PSScriptRoot
    } else {
        $repo = if ($env:MOSAIC_DIR) { $env:MOSAIC_DIR } else { Join-Path $HOME 'Mosaic' }
        if (Test-Path -LiteralPath "$repo\scripts\setup.py") {
            Write-Host "Updating $repo"
            & $git -C $repo pull --ff-only
            if ($LASTEXITCODE -ne 0) { Write-Warning "$repo was not updated; going on with what is there." }
        } else {
            & $git clone https://github.com/Ayxanb/Mosaic.git $repo
            if ($LASTEXITCODE -ne 0) { throw "Mosaic could not be cloned into $repo." }
        }
    }
    & $python "$repo\scripts\setup.py" @args
    if ($LASTEXITCODE -ne 0) { throw 'The setup did not finish.' }
} @args
