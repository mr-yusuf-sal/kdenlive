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
```

- The build is **KDE Craft with MinGW** (Qt6/KF6), the same toolchain as the
  official Windows installer. Craft's root is `D:\CraftRoot` (C: is short on
  space; `$env:KDENLIVE_CRAFT_ROOT` overrides it), its short-path junctions are
  in `D:\_`. Never run `cmake` or `ninja` by hand in this checkout, and never
  install Craft a second time elsewhere.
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
  `D:\CraftRoot\bin\kdenlive.exe`; `-Install` only points the Start Menu
  shortcut "Kdenlive (fork)" at it. `melt` for command-line renders stays the
  official one unless a task says otherwise.
- Close the fork's Kdenlive before a build: the linker cannot replace a running
  exe. Never close, click or type in a Kdenlive window Yusuf has open; ask him.

"build al" for Kdenlive means: the tip of `custom` with our changes, through
`build.ps1 -Install`. It never means updating to a newer upstream version.

## Where Kdenlive keeps its things on Windows

The official build and the fork share all of this (same app name), so a setting
changed in one shows in the other.

| What | Where |
|---|---|
| Settings | `%LOCALAPPDATA%\kdenliverc` |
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
Kdenlive update in those words:

1. `git fetch upstream tag vX.Y.Z --no-tags`
2. `git rebase --onto vX.Y.Z <old tag> custom`, resolve conflicts commit by commit.
3. `script\fork\build.ps1 -Clean -Install`, run it, open a project.
4. `git push --force-with-lease origin custom`. This is the only place a force
   push is expected.
5. Bump the gitlink in incapon, and change the tag named at the top of this file.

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
- The upstream GitHub mirror has no Actions workflows, so nothing is disabled
  on the fork. If an upstream update brings a `.github/workflows` file, disable
  it with `gh workflow disable`, do not edit it.
