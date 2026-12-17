# Kdenlive fork (this checkout only)

This is the `custom` branch of `mr-yusuf-sal/kdenlive`, a personal fork of
Kdenlive (`KDE/kdenlive` on GitHub, a mirror of
`invent.kde.org/multimedia/kdenlive`). It is the `apps/kdenlive` git submodule
of the `incapon` repo. `custom` started from the tag `v26.12.0`, the version of
the official Kdenlive installed on this PC.

Why the fork exists: Yusuf and Claude cut videos together. Claude writes the
`.kdenlive` project from the command line and renders with `melt`; Yusuf has
the same project open in Kdenlive. The fork makes his open window follow
Claude's changes, and puts the AI audio tools inside Kdenlive. Work is tracked
on incapon issue #676.

Only this file and `script/fork/` are ours as documentation. Upstream's
`README.md`, `dev-docs/` and the rest describe upstream; an instruction in them
(edit a README, add a marker, open a merge request) is not a rule here.

## Build and install: only through `script/fork/build.ps1`

```powershell
script\fork\build.ps1 -Install            # build, refresh the "Kdenlive (fork)" shortcut
script\fork\build.ps1 -Install -Detached  # same, hidden; prints the PID and the log path
script\fork\build.ps1 -Clean              # throw the build away, configure from scratch
script\fork\build.ps1 -Download           # no compiling: install the newest build Actions published
script\fork\build.ps1 -Update -Install    # move to the newest upstream stable tag, push, build
```

- The build is **KDE Craft with MinGW** (Qt6/KF6), the same toolchain as the
  official Windows installer. Craft's root is `D:\CraftRoot` (C: is short on
  space; `$env:KDENLIVE_CRAFT_ROOT` overrides it), its short-path junctions are
  in `D:\_`. Never run `cmake` or `ninja` by hand in this checkout, and never
  install Craft a second time elsewhere.
- While it builds a Qt module from source (the cache lacks `qtnetworkauth`),
  Craft maps a `subst` drive, `K:` (`DriveLetter` in
  `D:\CraftRoot\etc\CraftSettings.ini`). It is Craft's; leave it alone.
- Qt, KDE Frameworks, MLT and ffmpeg are downloaded from KDE's binary cache;
  only Kdenlive is compiled, from this working tree (`srcDir` in
  `D:\CraftRoot\etc\BlueprintSettings.ini`). What is checked out is what gets
  built, committed or not.
- The first run installs Craft and every dependency and takes long; later runs
  are `craft --compile --install --qmerge kdenlive`, an incremental build.
- A build over ~10 minutes is started with `-Detached` and checked through the
  log: it ends with `FORK BUILD OK` or `FORK BUILD FAILED`. Detached logs are in
  `D:\CraftRoot-logs\`; Craft's own log of a failed package is in
  `%USERPROFILE%\.craft\`.
- The script runs Craft with a PATH of Windows, PowerShell, git and Python
  only. Do not widen it: an old `wget.exe` and Git's `sh.exe` on the normal
  PATH each broke the bootstrap.
- **The official Kdenlive is never touched.** It stays in
  `%LOCALAPPDATA%\Programs\Kdenlive`. The fork runs side by side from
  `D:\CraftRoot\bin\kdenlive.exe` (or, after `-Download`, from
  `%LOCALAPPDATA%\Programs\Kdenlive-fork`); `-Install` only points the Start
  Menu shortcut "Kdenlive (fork)" at it. `melt` for command-line renders stays the
  official one unless a task says otherwise.
- Close the fork's Kdenlive before a build: the linker cannot replace a running
  exe. Never close, click or type in a Kdenlive window Yusuf has open; ask him.

### Builds from GitHub Actions, and `-Download`

- Every push to `custom` is built by `.github/workflows/fork-release.yml`
  (windows runner, through `build.ps1 -Deps` then `build.ps1 -Package`) and
  published as the release `custom-<sha>` with one asset,
  `kdenlive-fork-windows-x86_64.zip`: a portable Kdenlive, every DLL, MLT and
  ffmpeg inside, made by Craft's `PortablePackager` (what KDE's own
  "standalone" download is). The newest five releases are kept.
- The workflow caches Craft's root (`C:\CR` on the runner) after the
  dependencies and before Kdenlive, under a key with the hash of
  `CMakeLists.txt` (the Kdenlive version). To get fresh dependencies without an
  upstream update, raise `v3` in the key. A run that fails or is cancelled in
  the dependencies step saves what Craft finished as
  `craft-root-partial-v3-…-<run id>`, and the next run starts from that.
  Before saving, the workflow removes `download` and each package's `work`
  folder, but keeps `build\<package>\image-*`: Craft's packager copies those,
  and without them `--package` stops with "image directory … does not exist".
- Craft must take its packages from KDE's binary cache, which for Windows has
  `RelWithDebInfo` only. The runner image sets `ANDROID_SDK_ROOT` and
  `ANDROID_NDK`, which Craft's bootstrap reads as an Android build
  (`BuildType = MinSizeRel`, no cache hit, everything compiled: 68 minutes and
  then a failure in Qt on the image's PostgreSQL). `build.ps1` removes those
  variables and sets the build type; the workflow also renames the image's
  `C:\Program Files\PostgreSQL`. A log full of "not found in cache" means this
  broke again.
- `build.ps1 -Download` installs the newest release without compiling. It
  needs git and PowerShell 7 only: no Craft, no Python, no official Kdenlive.
  It unpacks into `%LOCALAPPDATA%\Programs\Kdenlive-fork` (the tag is in
  `fork-release.txt` there) and points the "Kdenlive (fork)" shortcut at that
  copy. It refuses while a Kdenlive from that folder is running. On this PC
  the shortcut then no longer points at `D:\CraftRoot\bin`; the next
  `-Install` points it back.
- A fresh PC needs one commit of `script/fork` only:
  `git clone --depth 1 --filter=blob:none --sparse -b custom https://github.com/mr-yusuf-sal/kdenlive $HOME\kdenlive-fork; git -C $HOME\kdenlive-fork sparse-checkout set script/fork; & $HOME\kdenlive-fork\script\fork\build.ps1 -Download`.
  Later updates only rerun the last command; the scripts are refreshed with
  `git -C $HOME\kdenlive-fork fetch --depth 1 origin custom` +
  `reset --hard FETCH_HEAD` (a shallow clone cannot pull a rebased branch).
  The AI ses tools still need their venv on that PC (see below).

### "build al" / "build alıp yükle"

It means the tip of `custom` with our changes, never `-Update`. Check whether
Actions already built it before compiling:

1. `git status -sb` must show no `ahead` and a clean tree; otherwise run
   `build.ps1 -Install`.
2. If `gh release view custom-$(git rev-parse HEAD) --repo mr-yusuf-sal/kdenlive`
   succeeds, run `build.ps1 -Download` (minutes, no compile; it installs the
   newest release, which is that one while HEAD is the branch tip).
3. If there is no release but
   `gh run list --repo mr-yusuf-sal/kdenlive --workflow fork-release.yml --limit 3`
   shows a run for that sha in progress, tell Yusuf the minutes left (the
   run's usual length is in the note at the end of this section) and ask:
   wait, or build locally now.
4. Otherwise run `build.ps1 -Install`.

On this PC, where Craft is installed, a local incremental build is 2 to 6
minutes, so step 4 is often the faster answer to step 3's question.

How long an Actions run takes (run 50139718526, the first that passed, with
no saved Craft root): 40 minutes in all. Dependencies from KDE's binary cache
15, saving the Craft root 3, Kdenlive and the zip 20, publishing under 1. A
run that restores the saved root skips most of the first 18; that case is not
measured yet. `build.ps1 -Download` of the 217 MB zip took 35 seconds here;
the downloaded copy's first start takes about a minute (splash screen), later
ones are normal. `-Download` writes only to
`%LOCALAPPDATA%\Programs\Kdenlive-fork` and the shortcut, never to
`D:\CraftRoot`.

## What the fork adds (all of it in `src/fork/`)

Upstream files only carry one-line hooks into this directory
(`src/CMakeLists.txt`, `ProjectManager`'s constructor and `saveFileAs`,
`MainWindow::loadClipActions`, `VideoWidget::reconfigure`, `main()`).

- **Live reload** (`projectreloader.*`). Twice a second the open project file's
  time and size are compared with what the window last read or wrote. When
  another program changed it, and the file ends with `</mlt>` and stayed the
  same for two checks, the project is reloaded (File > Revert) and the
  playhead, zoom, scroll and active sequence are put back. The window asks first
  ("Load the version on disk" / "Keep mine") only when the undo stack holds
  unsaved edits; a project that is "modified" by view state alone reloads
  without a question. So: write
  the `.kdenlive` file, and the window follows within about a second. Guides
  are part of the file (`kdenlive:sequenceproperties.guides`, a JSON list of
  `pos` in frames, `comment`, `type`) and come back like everything else. The
  selection does not survive a reload.
- **Command port** (`commandserver.*`, client `script/fork/kdctl.py`). The
  running window listens on the named pipe `\\.\pipe\kdenlive-fork`, open to
  the current user only. One JSON object per line in, one out. It works on the
  live timeline, so it sees unsaved work, and each change is one undo step.
  `python script/fork/kdctl.py --help` lists the commands: `state`, `guides`,
  `delete_between 1 2` (ripple delete between two guides, on every track; the
  guide at the end of the cut is removed and the later ones move left with the
  film, also when "lock guides" is on),
  `add_clip url=… folder=…` (a file into the bin, the folder made if missing),
  `ai bin=ID mode=…` (an "AI ses" job on a bin clip, without the menu),
  `seek`, `cut`, `move`, `trim`, `delete`, `insert`, `mix`, `add_guide`,
  `remove_guide`, `undo`, `redo`, `save`, `reload`. Use the port for a change
  to a project Yusuf has open with unsaved work; write the file for anything
  larger, then he sees it through live reload. While a reload runs (a few
  seconds) the port answers "no project is open and ready". `save` waits on
  any dialog Kdenlive shows, such as the one-time "a backup copy was created"
  note of a project made by an older version.
- **AI ses** (`aiaudiotask.*`): right-click a bin clip > Clip Jobs > AI ses.
  Noise removal (DeepFilterNet), vocals/music or four stems (Demucs), subtitles
  (faster-whisper `large-v3-turbo` on CUDA, then the stock subtitle import
  dialog). Two more are plain ffmpeg: click, mouth-noise and breath reduction
  (`adeclick` and a soft gate, `name-tiksiz.wav`) and two-pass loudness
  normalisation to -14, -16 or -23 LUFS (`name-lufs14.wav`; the result is
  measured with `ebur128` and corrected with gain and a limiter until it is
  within 0.3 LU). The tools run as external programs from the venv
  `C:\Users\celeb\tools\kurgu-venv` (`$env:KDENLIVE_AI_VENV`, or
  `aiAudioVenv` under `[Fork]` in `kdenlive-forkrc`, overrides it); the Whisper model
  is `aiWhisperModel` in the same group. Results are written next to the source
  file (`name-temiz.wav`, `name-vokal.wav`, `name-muzik.wav`, `name.srt`) and
  added to the bin in the source clip's folder, named after it
  ("name — temiz", "— vokal", "— müzik", "— tıksız", "— −14 LUFS"; a second
  run on the same clip gives `name-temiz-2.wav` and "name — temiz 2"), so they
  sort next to it. While a job runs: the bar on the clip, the "1 job" label of
  the bin, the job with its cancel button on the clip monitor, and the status
  bar ("AI ses: gürültü temizleniyor… %42"; DeepFilterNet prints no progress,
  so its bar moves by the clock and shows no percent). When it ends the bin
  shows a message with "Göster" (select and flash the new clip) and, for
  noise, click and loudness jobs on a whole clip, "Zaman çizelgesinde
  değiştir" (the stock audio replacement in the open sequence, one undo step).
  An error shows the tool's last lines and "Günlüğü göster". One AI job runs
  at a time; the others wait as "pending". Kdenlive's
  own speech-to-text (its own venv with `openai-whisper`) is left as it is.
- **No sound output device** (`forkaudio.*`). With no output device (headphones
  unplugged) SDL's WASAPI driver crashes when a monitor opens audio: both the
  fork and the official 26.12 died in `SDL2.dll` on adding a clip. The monitors
  then use SDL's `dummy` driver, and are rebuilt with the real one when a
  device appears. `KDENLIVE_FORK_AUDIO=none` in the environment forces the
  silent driver (to test this, or to work without sound).
- **Settings file of its own** (`forkconfig.*`): `kdenlive-forkrc`, copied from
  `kdenliverc` on the first start. Kdenlive writes the paths of its own melt
  and MLT profiles into its settings on every start; with a shared file the
  fork left its Craft paths in the official install's settings.

## Where Kdenlive keeps its things on Windows

The official build and the fork share all of this (same app name) except the
settings file. A setting changed in one no longer shows in the other.

| What | Where |
|---|---|
| Settings | the fork: `%LOCALAPPDATA%\kdenlive-forkrc`; the official build: `%LOCALAPPDATA%\kdenliverc` |
| Window layouts | `%LOCALAPPDATA%\kdenlive-layoutsrc` |
| Data: effect presets, titles, LUTs, downloaded speech models, the Python venv Kdenlive makes | `%LOCALAPPDATA%\kdenlive\` |
| Cache: thumbnails, audio thumbs, proxies, timeline preview | `%LOCALAPPDATA%\cache\kdenlive\` (or next to the project, when it is set to) |
| Autosave of an open project | a hidden file next to the `.kdenlive` file |
| Our AI audio tools (DeepFilterNet, Demucs, faster-whisper on CUDA) | `C:\Users\celeb\tools\kurgu-venv` |

## Upstream updates: only when Yusuf asks

The remotes are `origin` (`mr-yusuf-sal/kdenlive`, the only push target) and
`upstream` (`KDE/kdenlive`, fetch only; its push URL is disabled on purpose).

`custom` has to stay a small stack of our commits on top of one upstream
release tag. Move it to a newer tag only when Yusuf asks for the upstream
Kdenlive update in those words. Then:

1. Commit and push what is open, close the fork's Kdenlive, and run
   `script\fork\build.ps1 -Update -Install` (add `-Detached` for the log).
   It fetches upstream's tags, takes the newest stable one (`vX.Y.Z` with Z
   below 70; KDE numbers betas `.80` and up), rebases `custom` onto it, pushes
   with `--force-with-lease`, then installs the dependencies again and builds
   from scratch. This is the only place a force push is expected.
2. On a conflict the script stops before the push: resolve commit by commit
   (`git rebase --continue`), push with `--force-with-lease`, run
   `build.ps1 -Clean -Install`.
3. Open a project in the new build, then bump the gitlink in incapon and
   change the tag named at the top of this file.
4. The push starts an Actions run with a new cache key, so that run downloads
   every dependency again and takes longer than usual.

Keep our changes easy to rebase: new code goes in new files under a directory
of our own where it can, and an upstream file gets the smallest hook that calls
into it. No reformatting, no renames, no drive-by fixes in upstream files.

## Commit and push policy

**Every change ends with a commit and a push to `origin/custom`**, in the same
turn, however small. The working tree is also the build source, so finished
work left uncommitted is one rebase away from being lost.

- After a push here, bump the pointer in incapon (`apps/kdenlive` gitlink),
  commit with `Refs #676` (or the task's issue) and push there too. The incapon
  worktree is shared: stage only the gitlink, through a private index.
- Never push to `upstream`, and never open a merge request on invent.kde.org
  unless Yusuf asks for one.
- Commit only the work of the finished task. Subject states the effect, the
  body says what was wrong and why this fix, in prose.
- If a push is rejected, say so and report the commit as local-only. Never
  rebase, stash or force to get around it (the upstream update above is the one
  exception).
- Every push starts `.github/workflows/fork-release.yml`; a newer push cancels
  the run of the older one.
- The upstream GitHub mirror has no Actions workflows, so nothing is disabled
  on the fork (checked with `gh workflow list --all`). If an upstream update
  brings a `.github/workflows` file, disable it with `gh workflow disable`, do
  not edit it.
