# Builds this Kdenlive fork on Windows with KDE Craft (MinGW, Qt6/KF6).
#
#   script\fork\build.ps1            build (first run also installs Craft and all dependencies)
#   script\fork\build.ps1 -Install   build, then point the "Kdenlive (fork)" Start Menu shortcut at it
#   script\fork\build.ps1 -Clean     throw the build directory away and configure from scratch
#   script\fork\build.ps1 -Detached  run the same build in a hidden process, print PID and log path
#   script\fork\build.ps1 -Download  no compiling: install the newest build GitHub Actions published
#   script\fork\build.ps1 -Update    rebase custom onto the newest upstream stable tag, push, build
#
# Craft lives outside the repo (default D:\CraftRoot, override with $env:KDENLIVE_CRAFT_ROOT):
# compiler, Qt, KDE Frameworks, MLT and ffmpeg come from KDE's binary cache, only Kdenlive is
# compiled, from THIS checkout (srcDir in Craft's BlueprintSettings.ini).
#
# The official Kdenlive in %LOCALAPPDATA%\Programs\Kdenlive is never touched: the fork runs from
# <CraftRoot>\bin\kdenlive.exe (a local build) or from %LOCALAPPDATA%\Programs\Kdenlive-fork
# (-Download), side by side with it.
#
# -Download needs no Craft, no Python and no compiler, only this script folder: it takes the
# newest custom-* release, which .github/workflows/fork-release.yml publishes for every push to
# custom, unpacks it into -InstallDir and points the shortcut at it.
#
# -Deps and -Package are the two halves the workflow runs: -Deps stops after Craft and the
# dependencies are in place (that state is what the workflow caches), -Package builds without
# the tests and leaves a portable zip in -PackageDir.
#
# -Update rewrites this file mid-run, which is safe: PowerShell has parsed the whole script
# before the first line runs.
[CmdletBinding()]
param(
    [switch]$Install,
    [switch]$Clean,
    [switch]$Detached,
    [switch]$Download,
    [switch]$Update,
    [switch]$Deps,
    [switch]$Package,
    [string]$PackageDir,
    [string]$Branch = 'custom',
    [string]$GitHubRepo = 'mr-yusuf-sal/kdenlive',
    [string]$InstallDir = (Join-Path $env:LOCALAPPDATA 'Programs\Kdenlive-fork')
)

$ErrorActionPreference = 'Stop'

$RepoRoot  = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$CraftRoot = if ($env:KDENLIVE_CRAFT_ROOT) { $env:KDENLIVE_CRAFT_ROOT } else { 'D:\CraftRoot' }
$Blueprint = 'kde/kdemultimedia/kdenlive'
$LogDir    = Join-Path $CraftRoot 'fork-logs'
$AssetName = 'kdenlive-fork-windows-x86_64.zip'

function Write-Step([string]$Text) {
    Write-Host ''
    Write-Host ("=== [{0:HH:mm:ss}] {1}" -f (Get-Date), $Text)
}

function Set-ForkShortcut([string]$Exe, [string]$Description) {
    Write-Step 'Start Menu shortcut "Kdenlive (fork)"'
    $lnk = Join-Path ([Environment]::GetFolderPath('Programs')) 'Kdenlive (fork).lnk'
    $shell = New-Object -ComObject WScript.Shell
    $shortcut = $shell.CreateShortcut($lnk)
    $shortcut.TargetPath = $Exe
    $shortcut.WorkingDirectory = Split-Path $Exe -Parent
    $shortcut.Description = $Description
    $shortcut.Save()
    Write-Host "$lnk -> $Exe"
}

# ---------------------------------------------------------------- download
# Installs the newest custom-* release into $InstallDir. The repo is public, so the API needs
# no token (60 requests an hour per IP).
function Install-ForkRelease {
    $running = Get-Process kdenlive -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -and $_.Path.StartsWith($InstallDir, [StringComparison]::OrdinalIgnoreCase) }
    if ($running) { throw "Kdenlive (fork) is running from $InstallDir. Close it, then run -Download again." }

    $release = Invoke-RestMethod "https://api.github.com/repos/$GitHubRepo/releases?per_page=30" |
        Write-Output |
        Where-Object { $_.tag_name -like 'custom-*' -and -not $_.draft } |
        Sort-Object { [datetime]$_.created_at } -Descending |
        Select-Object -First 1
    if (-not $release) { throw "No custom-* release found on $GitHubRepo" }
    $asset = $release.assets | Where-Object { $_.name -eq $AssetName } | Select-Object -First 1
    if (-not $asset) { throw "$($release.tag_name) has no $AssetName" }

    $marker = Join-Path $InstallDir 'fork-release.txt'
    if ((Test-Path $marker) -and (Get-Content $marker -TotalCount 1) -eq $release.tag_name -and
        (Test-Path (Join-Path $InstallDir 'bin\kdenlive.exe'))) {
        Write-Host "$($release.tag_name) is already installed in $InstallDir"
        return (Join-Path $InstallDir 'bin\kdenlive.exe'), $release
    }

    $staging = Join-Path $env:TEMP 'kdenlive-fork-download'
    Remove-Item $staging -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory $staging | Out-Null
    $zip = Join-Path $staging $asset.name
    Write-Step "Downloading $($release.name) ($($release.tag_name), $([math]::Round($asset.size / 1MB)) MB)"
    # The progress bar slows Invoke-WebRequest down several times over.
    $ProgressPreference = 'SilentlyContinue'
    Invoke-WebRequest $asset.browser_download_url -OutFile $zip

    # Unpacked next to the target, so the swap below is a rename on one volume.
    $new = "$InstallDir.new"
    $old = "$InstallDir.old"
    Remove-Item $new, $old -Recurse -Force -ErrorAction SilentlyContinue
    New-Item -ItemType Directory $new -Force | Out-Null
    Write-Step "Unpacking into $InstallDir"
    # Windows' own tar: Expand-Archive takes minutes on the thousands of small files in here.
    & (Join-Path $env:SystemRoot 'System32\tar.exe') -xf $zip -C $new
    if ($LASTEXITCODE -ne 0) { throw "Unpacking $($asset.name) failed ($LASTEXITCODE)" }
    $found = Get-ChildItem $new -Recurse -Filter kdenlive.exe -File | Where-Object { $_.Directory.Name -eq 'bin' } | Select-Object -First 1
    if (-not $found) { throw "$($asset.name) has no bin\kdenlive.exe" }
    $root = $found.Directory.Parent.FullName
    Set-Content -Path (Join-Path $root 'fork-release.txt') -Value $release.tag_name, $release.name

    if (Test-Path $InstallDir) { Move-Item $InstallDir $old }
    Move-Item $root $InstallDir
    Remove-Item $new, $old, $staging -Recurse -Force -ErrorAction SilentlyContinue
    return (Join-Path $InstallDir 'bin\kdenlive.exe'), $release
}

if ($Download) {
    if ($Update -or $Install -or $Clean -or $Detached -or $Deps -or $Package) {
        throw '-Download installs a published build; it does not combine with the build switches.'
    }
    try {
        $exe, $release = Install-ForkRelease
        Set-ForkShortcut $exe "Kdenlive fork, $($release.name)"
        Write-Step "FORK DOWNLOAD OK  $exe  ($($release.tag_name))"
    } catch {
        Write-Step "FORK DOWNLOAD FAILED  $($_.Exception.Message)"
        exit 1
    }
    return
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
    if ($Update)  { $argList += '-Update' }
    $p = Start-Process pwsh -ArgumentList $argList -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $log -RedirectStandardError ($log -replace '\.log$', '.err.log')
    Write-Host "PID $($p.Id)"
    Write-Host "Log $log"
    Write-Host 'Finished when the log ends with "FORK BUILD OK" or "FORK BUILD FAILED".'
    return
}

try {
    # ---------------------------------------------------------------- 0. upstream update
    $rebased = $false
    if ($Update) {
        Write-Step 'Upstream update'
        if (git -C $RepoRoot status --porcelain) { throw 'The working tree has uncommitted changes. Commit and push them before -Update.' }
        git -C $RepoRoot fetch upstream --tags --force
        if ($LASTEXITCODE -ne 0) { throw 'git fetch upstream failed' }
        git -C $RepoRoot switch $Branch
        if ($LASTEXITCODE -ne 0) { throw "git switch $Branch failed" }

        # KDE numbers its betas and release candidates x.y.80 and up; a release is below that.
        $stable = { param($t) $t -match '^v\d+\.\d+\.(\d+)$' -and [int]$Matches[1] -lt 70 }
        $latest = git -C $RepoRoot tag --list 'v*' | Where-Object { & $stable $_ } |
            Sort-Object { [version]$_.Substring(1) } | Select-Object -Last 1
        $current = git -C $RepoRoot tag --list 'v*' --merged HEAD | Where-Object { & $stable $_ } |
            Sort-Object { [version]$_.Substring(1) } | Select-Object -Last 1
        if (-not $latest -or -not $current) { throw 'Could not work out the upstream tags (latest / current base)' }

        if ($latest -eq $current) {
            Write-Host "Already on the latest stable tag ($current)."
        } else {
            Write-Host "Rebasing $Branch from $current onto $latest..."
            git -C $RepoRoot rebase --onto $latest $current $Branch
            if ($LASTEXITCODE -ne 0) {
                throw "Rebase hit conflicts. Resolve them in $RepoRoot (git rebase --continue), push with --force-with-lease, then rerun without -Update."
            }
            git -C $RepoRoot push --force-with-lease origin $Branch
            if ($LASTEXITCODE -ne 0) { throw 'The push of the rebased branch was rejected' }
            $rebased = $true
        }
    }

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

    # The same goes for variables a machine sets for its own tools. GitHub's runner image has
    # ANDROID_SDK_ROOT and ANDROID_NDK, and Craft's bootstrap reads those two as "this is an
    # Android build": it wrote BuildType = MinSizeRel, KDE's binary cache has no such folder for
    # Windows, and every package was compiled from source (68 minutes, then Qt found the image's
    # PostgreSQL 14 and failed on the space in "Program Files"). Drop them for this process.
    Get-ChildItem Env: |
        Where-Object { $_.Name -match '^(ANDROID_|PG(ROOT|BIN|DATA|USER|PASSWORD|HOST|PORT|DATABASE)$|PostgreSQL|MYSQL)' } |
        ForEach-Object {
            Write-Host "Hiding $($_.Name) from Craft"
            Remove-Item "Env:$($_.Name)"
        }

    # invent.kde.org answers 403 to GitHub's runners (the first Actions run stopped there). Craft
    # and its blueprints are git clones of invent.kde.org/packaging/*, and KDE mirrors both on
    # GitHub, so when invent refuses us git is told, for this process only, to use the mirror.
    $inventRaw = 'https://invent.kde.org/packaging/craft/-/raw/master/setup/CraftBootstrap.py'
    $githubRaw = 'https://raw.githubusercontent.com/KDE/craft/master/setup/CraftBootstrap.py'
    $inventOk = $true
    try {
        Invoke-WebRequest $inventRaw -Method Head -TimeoutSec 30 | Out-Null
    } catch {
        $inventOk = $false
        Write-Host "invent.kde.org refused ($($_.Exception.Message)); using KDE's GitHub mirror for Craft"
        $env:GIT_CONFIG_COUNT = '1'
        $env:GIT_CONFIG_KEY_0 = 'url.https://github.com/KDE/.insteadOf'
        $env:GIT_CONFIG_VALUE_0 = 'https://invent.kde.org/packaging/'
    }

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

        $downloadDir = Join-Path $CraftRoot 'download'
        New-Item -ItemType Directory -Force $downloadDir | Out-Null
        $bootstrap = Join-Path $downloadDir 'CraftBootstrap.py'
        $bootstrapArgs = @('--prefix', $CraftRoot)
        if ($inventOk) {
            Invoke-WebRequest $inventRaw -OutFile $bootstrap
        } else {
            Invoke-WebRequest $githubRaw -OutFile $bootstrap
            # The bootstrap takes Craft's own code as a zip from invent; hand it a clone instead.
            $craftSrc = Join-Path $env:TEMP 'craft-src'
            Remove-Item $craftSrc -Recurse -Force -ErrorAction SilentlyContinue
            git clone --depth 1 https://github.com/KDE/craft $craftSrc
            if ($LASTEXITCODE -ne 0) { throw 'Cloning Craft from GitHub failed' }
            $bootstrapArgs += '--localDev', $craftSrc
        }

        # The wizard has no flag for the compiler (--use-defaults picks MSVC 2022), so answer it
        # on stdin: 0 = Mingw-w64, blank = short path root on CraftRoot's drive (D:\_),
        # 1 = no Start Menu entry for Craft, blank = colored logs.
        "0`n`n1`n`n" | & $python $bootstrap @bootstrapArgs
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

    $craftIni = Join-Path $CraftRoot 'etc\CraftSettings.ini'
    $iniText = Get-Content $craftIni -Raw
    $iniBefore = $iniText

    # Craft remembers the Python it was installed with. A Craft root restored from the workflow's
    # cache can outlive that Python (the runner's patch version moves), so point it at this one.
    $pythonDir = Split-Path $python -Parent
    if ($iniText -match '(?m)^Python\s*=\s*(.+?)\s*$' -and -not (Test-Path (Join-Path $Matches[1] 'python.exe'))) {
        Write-Host "Craft's Python $($Matches[1]) is gone, using $pythonDir"
        $iniText = [regex]::Replace($iniText, '(?m)^Python\s*=.*$', { "Python = $pythonDir" })
    }

    # KDE's binary cache for Windows holds RelWithDebInfo packages only. Any other build type
    # means no cache hit at all, so a root that says something else is put right here.
    if ($iniText -notmatch '(?m)^BuildType\s*=\s*RelWithDebInfo\s*$') {
        if ($iniText -notmatch '(?m)^BuildType\s*=') { throw "No BuildType line in $craftIni" }
        Write-Host 'Craft build type set to RelWithDebInfo (the one the binary cache has)'
        $iniText = [regex]::Replace($iniText, '(?m)^BuildType\s*=.*$', { 'BuildType = RelWithDebInfo' })
    }

    # A Qt module that is missing from the binary cache (qtnetworkauth is) gets built from
    # source, and Craft's Qt6 recipe wants a subst drive for that: it stops without one.
    if ($iniText -notmatch '(?m)^DriveLetter\s*=') {
        $letter = 'K', 'Q', 'R', 'V', 'W' | Where-Object { -not (Test-Path "${_}:\") } | Select-Object -First 1
        if (-not $letter) { throw 'No free drive letter for Craft short paths (tried K Q R V W)' }
        $iniText = $iniText -replace '(?m)^#DriveLetter\s*=.*$', "DriveLetter = ${letter}:/"
        if ($iniText -notmatch '(?m)^DriveLetter\s*=') { throw "No #DriveLetter line to fill in $craftIni" }
        Write-Host "Craft short-path drive: ${letter}:"
    }
    if ($iniText -cne $iniBefore) { Set-Content -Path $craftIni -Value $iniText -NoNewline }

    Write-Step 'Loading the Craft environment'
    $here = Get-Location
    # craftenv.ps1 starts with `cls`, which throws when there is no console (-Detached)
    function Clear-Host {}
    . $craftEnv
    Set-Location $here

    New-Item -ItemType Directory -Force $LogDir | Out-Null

    $exe = Join-Path $CraftRoot 'bin\kdenlive.exe'
    $workDir = Join-Path $CraftRoot "build\$($Blueprint -replace '/', '\')\work"
    if ($Clean -and (Test-Path $workDir)) {
        Write-Host "Removing $workDir"
        Remove-Item -Recurse -Force $workDir
    }
    # The tests are ~50 more executables to link. A packaged build has no use for them.
    $craftOptions = @()
    if ($Deps -or $Package) { $craftOptions = @('--options', "$Blueprint.buildTests=False") }

    $firstBuild = $Clean -or $rebased -or $Deps -or -not (Test-Path $exe) -or -not (Test-Path (Join-Path $workDir 'build'))

    if ($firstBuild) {
        Write-Step 'Dependencies from the binary cache (Qt, KDE Frameworks, MLT, ffmpeg, ...)'
        craft @craftOptions --install-deps kdenlive
        if ($LASTEXITCODE -ne 0) { throw "craft --install-deps failed ($LASTEXITCODE)" }
        if ($Deps) {
            Write-Step "FORK DEPS OK  $CraftRoot"
            return
        }

        Write-Step 'Kdenlive: configure, compile, install (from scratch)'
        craft @craftOptions --no-cache kdenlive
        if ($LASTEXITCODE -ne 0) { throw "craft kdenlive failed ($LASTEXITCODE)" }
    } else {
        Write-Step 'Kdenlive: incremental compile and install'
        craft @craftOptions --compile --install --qmerge kdenlive
        if ($LASTEXITCODE -ne 0) { throw "craft --compile failed ($LASTEXITCODE)" }
    }

    if (-not (Test-Path $exe)) { throw "Build reported success but $exe is missing" }

    # ---------------------------------------------------------------- 3. portable zip
    if ($Package) {
        if (-not $PackageDir) { $PackageDir = Join-Path $CraftRoot 'fork-package' }
        Write-Step "Packaging a portable zip into $PackageDir"
        Remove-Item $PackageDir -Recurse -Force -ErrorAction SilentlyContinue
        New-Item -ItemType Directory -Force $PackageDir | Out-Null
        $started = Get-Date
        # The same packager KDE's own "standalone" Kdenlive comes from: Kdenlive and every runtime
        # dependency in one tree. zip, not 7z, so Windows' tar can unpack it in -Download.
        craft @craftOptions `
            --options '[Packager]PackageType=PortablePackager' `
            --options '[Packager]7ZipArchiveType=zip' `
            --options '[Packager]PackageDebugSymbols=False' `
            --options "[Packager]Destination=$($PackageDir -replace '\\', '/')" `
            --package kdenlive
        if ($LASTEXITCODE -ne 0) { throw "craft --package failed ($LASTEXITCODE)" }
        $made = Get-ChildItem $PackageDir, (Join-Path $CraftRoot 'tmp') -Filter 'kdenlive*.zip' -File -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTime -ge $started -and $_.Name -ne $AssetName } |
            Sort-Object Length -Descending | Select-Object -First 1
        if (-not $made) { throw "craft --package ended without a kdenlive*.zip in $PackageDir" }
        $zip = Join-Path $PackageDir $AssetName
        Move-Item $made.FullName $zip -Force
        Write-Host ("{0}  ({1:N0} MB)" -f $zip, ((Get-Item $zip).Length / 1MB))
    }

    # ---------------------------------------------------------------- 4. shortcut
    if ($Install) {
        Set-ForkShortcut $exe "Kdenlive fork, branch custom ($(git -C $RepoRoot rev-parse --short HEAD))"
    }

    Write-Step "FORK BUILD OK  $exe"
} catch {
    Write-Step "FORK BUILD FAILED  $($_.Exception.Message)"
    Write-Host 'Craft keeps the full log of a failed package under %USERPROFILE%\.craft'
    exit 1
}
