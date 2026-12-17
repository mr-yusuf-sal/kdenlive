# Builds this Kdenlive fork on Windows with KDE Craft (MinGW, Qt6/KF6).
#
#   script\fork\build.ps1            build (first run also installs Craft and all dependencies)
#   script\fork\build.ps1 -Install   build, then point the "Kdenlive (fork)" Start Menu shortcut at it
#   script\fork\build.ps1 -Clean     throw the build directory away and configure from scratch
#   script\fork\build.ps1 -Detached  run the same build in a hidden process, print PID and log path
#
# Craft lives outside the repo (default D:\CraftRoot, override with $env:KDENLIVE_CRAFT_ROOT):
# compiler, Qt, KDE Frameworks, MLT and ffmpeg come from KDE's binary cache, only Kdenlive is
# compiled, from THIS checkout (srcDir in Craft's BlueprintSettings.ini).
#
# The official Kdenlive in %LOCALAPPDATA%\Programs\Kdenlive is never touched: the fork runs from
# <CraftRoot>\bin\kdenlive.exe, side by side. Both read the same settings and projects.
[CmdletBinding()]
param(
    [switch]$Install,
    [switch]$Clean,
    [switch]$Detached
)

$ErrorActionPreference = 'Stop'

$RepoRoot  = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$CraftRoot = if ($env:KDENLIVE_CRAFT_ROOT) { $env:KDENLIVE_CRAFT_ROOT } else { 'D:\CraftRoot' }
$Blueprint = 'kde/kdemultimedia/kdenlive'
$LogDir    = Join-Path $CraftRoot 'fork-logs'

function Write-Step([string]$Text) {
    Write-Host ''
    Write-Host ("=== [{0:HH:mm:ss}] {1}" -f (Get-Date), $Text)
}

# ---------------------------------------------------------------- detached
if ($Detached) {
    # The log lives outside CraftRoot at first: the bootstrap refuses a non-empty root.
    $detachedLogDir = Join-Path (Split-Path $CraftRoot -Parent) 'CraftRoot-logs'
    New-Item -ItemType Directory -Force $detachedLogDir | Out-Null
    $log = Join-Path $detachedLogDir ("build-{0:yyyyMMdd-HHmmss}.log" -f (Get-Date))
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath)
    if ($Install) { $argList += '-Install' }
    if ($Clean)   { $argList += '-Clean' }
    $p = Start-Process pwsh -ArgumentList $argList -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError ($log -replace '\.log$', '.err.log')
    Write-Host "PID $($p.Id)"
    Write-Host "Log $log"
    Write-Host 'Finished when the log ends with "FORK BUILD OK" or "FORK BUILD FAILED".'
    return
}

try {
    # Craft picks up whatever tools PATH offers. Two of them broke the bootstrap here: an old
    # wget.exe (TLS 1.0 only, from the SoX folder) became its downloader, and Git's sh.exe is on
    # its known-bad list. Give it a PATH with Windows, PowerShell, git and Python only.
    $python = (Get-Command python -ErrorAction Stop).Source
    # Git must be the one in <Git>\cmd: Craft's "patch" package shims <git dir>\..\usr\bin\patch.exe,
    # which does not exist next to <Git>\mingw64\bin\git.exe (the one a Git Bash caller has first).
    $gitCmd = Get-Command git.exe -All -ErrorAction Stop |
        ForEach-Object { Split-Path $_.Source -Parent } |
        Where-Object { (Split-Path $_ -Leaf) -eq 'cmd' -and (Test-Path (Join-Path $_ '..\usr\bin\patch.exe')) } |
        Select-Object -First 1
    if (-not $gitCmd) { throw 'Git for Windows (with <Git>\cmd on PATH) is needed' }
    $env:PATH = @(
        "$env:SystemRoot\System32",
        "$env:SystemRoot",
        "$env:SystemRoot\System32\Wbem",
        "$env:SystemRoot\System32\WindowsPowerShell\v1.0",
        "$env:SystemRoot\System32\OpenSSH",
        (Split-Path (Get-Command pwsh -ErrorAction Stop).Source -Parent),
        $gitCmd,
        (Split-Path $python -Parent)
    ) -join ';'

    # ---------------------------------------------------------------- 1. Craft itself
    $craftEnv = Join-Path $CraftRoot 'craft\craftenv.ps1'
    if (-not (Test-Path $craftEnv)) {
        Write-Step "Installing Craft into $CraftRoot (MinGW)"

        # Craft needs a full Python >= 3.11 that is not its own. The scoop one is fine.
        if (Test-Path $CraftRoot) {
            # A bootstrap that died half way leaves a root the wizard refuses to reuse.
            Write-Host "Removing the incomplete $CraftRoot"
            Remove-Item -Recurse -Force $CraftRoot
        }
        $pyVersion = & $python -c 'import sys; print("%d.%d" % sys.version_info[:2])'
        if ([version]$pyVersion -lt [version]'3.11') { throw "Python >= 3.11 needed, found $pyVersion at $python" }

        $download = Join-Path $CraftRoot 'download'
        New-Item -ItemType Directory -Force $download | Out-Null
        $bootstrap = Join-Path $download 'CraftBootstrap.py'
        Invoke-WebRequest 'https://invent.kde.org/packaging/craft/-/raw/master/setup/CraftBootstrap.py' -OutFile $bootstrap

        # The wizard has no flag for the compiler (--use-defaults picks MSVC 2022), so answer it
        # on stdin: 0 = Mingw-w64, blank = short path root on CraftRoot's drive (D:\_),
        # 1 = no Start Menu entry for Craft, blank = colored logs.
        "0`n`n1`n`n" | & $python $bootstrap --prefix $CraftRoot
        if ($LASTEXITCODE -ne 0) { throw "Craft bootstrap failed ($LASTEXITCODE)" }
        if (-not (Test-Path $craftEnv)) { throw "Craft bootstrap ended without $craftEnv" }
    }

    # ---------------------------------------------------------------- 2. build from this checkout
    # BlueprintSettings.ini is Craft's own place for per-package options. srcDir makes Craft
    # skip its fetch step and compile this working tree, whatever is checked out in it.
    $settings = Join-Path $CraftRoot 'etc\BlueprintSettings.ini'
    $wanted = "[$Blueprint]`r`nsrcDir = $($RepoRoot -replace '\\', '/')`r`n"
    $current = if (Test-Path $settings) { Get-Content $settings -Raw } else { '' }
    if ($current -notmatch [regex]::Escape("[$Blueprint]")) {
        Add-Content -Path $settings -Value $wanted -NoNewline
    } elseif ($current -notmatch [regex]::Escape(($RepoRoot -replace '\\', '/'))) {
        throw "$settings has a [$Blueprint] section that points somewhere else. Fix srcDir by hand."
    }

    # A Qt module that is missing from the binary cache (qtnetworkauth is) gets built from
    # source, and Craft's Qt6 recipe wants a subst drive for that: it stops without one.
    $craftIni = Join-Path $CraftRoot 'etc\CraftSettings.ini'
    $iniText = Get-Content $craftIni -Raw
    if ($iniText -notmatch '(?m)^DriveLetter\s*=') {
        $letter = 'K', 'Q', 'R', 'V', 'W' | Where-Object { -not (Test-Path "${_}:\") } | Select-Object -First 1
        if (-not $letter) { throw 'No free drive letter for Craft short paths (tried K Q R V W)' }
        $iniText = $iniText -replace '(?m)^#DriveLetter\s*=.*$', "DriveLetter = ${letter}:/"
        if ($iniText -notmatch '(?m)^DriveLetter\s*=') { throw "No #DriveLetter line to fill in $craftIni" }
        Set-Content -Path $craftIni -Value $iniText -NoNewline
        Write-Host "Craft short-path drive: ${letter}:"
    }

    Write-Step 'Loading the Craft environment'
    $here = Get-Location
    # craftenv.ps1 starts with `cls`, which throws when there is no console (-Detached)
    function Clear-Host {}
    . $craftEnv
    Set-Location $here

    New-Item -ItemType Directory -Force $LogDir | Out-Null

    $exe = Join-Path $CraftRoot 'bin\kdenlive.exe'
    $firstBuild = $Clean -or -not (Test-Path $exe)

    if ($firstBuild) {
        Write-Step 'Dependencies from the binary cache (Qt, KDE Frameworks, MLT, ffmpeg, ...)'
        craft --install-deps kdenlive
        if ($LASTEXITCODE -ne 0) { throw "craft --install-deps failed ($LASTEXITCODE)" }

        Write-Step 'Kdenlive: configure, compile, install (from scratch)'
        craft --no-cache kdenlive
        if ($LASTEXITCODE -ne 0) { throw "craft kdenlive failed ($LASTEXITCODE)" }
    } else {
        Write-Step 'Kdenlive: incremental compile and install'
        craft --compile --install --qmerge kdenlive
        if ($LASTEXITCODE -ne 0) { throw "craft --compile failed ($LASTEXITCODE)" }
    }

    if (-not (Test-Path $exe)) { throw "Build reported success but $exe is missing" }

    # ---------------------------------------------------------------- 3. shortcut
    if ($Install) {
        Write-Step 'Start Menu shortcut "Kdenlive (fork)"'
        $lnk = Join-Path ([Environment]::GetFolderPath('Programs')) 'Kdenlive (fork).lnk'
        $shell = New-Object -ComObject WScript.Shell
        $shortcut = $shell.CreateShortcut($lnk)
        $shortcut.TargetPath = $exe
        $shortcut.WorkingDirectory = Split-Path $exe -Parent
        $shortcut.Description = "Kdenlive fork, branch custom ($(git -C $RepoRoot rev-parse --short HEAD))"
        $shortcut.Save()
        Write-Host $lnk
    }

    Write-Step "FORK BUILD OK  $exe"
} catch {
    Write-Step "FORK BUILD FAILED  $($_.Exception.Message)"
    Write-Host 'Craft keeps the full log of a failed package under %USERPROFILE%\.craft'
    exit 1
}
