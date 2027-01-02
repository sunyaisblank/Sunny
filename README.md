# Sunny

## About

Sunny lets an AI agent compose and revise music in Ableton Live through the
Model Context Protocol (MCP). Its C++23 engine represents musical intent as
checked documents, so an agent can work with parts, notes, harmony, sounds and
mixing rather than a sequence of raw MIDI commands.

Most of Sunny works without Ableton. The engine can author, analyse, save and
export a project offline. Applying that project to a Live Set is a separate step.

| Document | Owns |
|---|---|
| Score | Parts, notes, rhythm, harmony, expression and form |
| Timbre | Each Part's sound source, effects, modulation and presets |
| Mix | Channels, buses, sends, levels, panning and routing intent |
| Corpus | Ingested works and traceable style-analysis evidence |

An owning project joins a Score, its Timbre profiles and its Mix through stable
Part identities. Project edits and undo preserve those relationships.
`workspace_save` persists the authored workspace; unsaved changes remain in memory.
Native operation history is separate from musical undo.

```text
AI client → MCP over stdio → sunny-mcp → Sunny Remote Script → Ableton Live
                                │
                                └→ theory, documents, analysis and file exports
```

The theory library covers pitch and spelling, scales, chords, voice leading,
counterpoint, rhythm, tuning, post-tonal sets and acoustics. Musical time uses
checked rational arithmetic. Scores export MIDI, MusicXML and LilyPond.

## Getting started

### Build

Use CMake 3.28+, a C++23 compiler (GCC 13+ or Clang 16+), and Python development
headers for the optional bindings. On Windows, run these commands in an x64 Visual
Studio developer shell with the Clang tools and Ninja; the build selects `clang-cl`:

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The executable is `.bin/sunny-mcp` (`.bin/sunny-mcp.exe` on Windows). `tools/list` is its authoritative MCP tool
inventory. [Developing Sunny](docs/development.md) explains the other build profiles
and checks; normal development needs no Live installation.

### Install on Windows

On Windows, Sunny is a native program; it needs neither Docker, WSL nor Python
to run. After the build above, in the same developer shell, package it:

```powershell
cmake --build --preset release --target sunny-windows-package
```

This writes `.bin/package/sunny-VERSION-REVISION-windows-x64.zip` and its
`.zip.sha256`. Install, configure and check it from PowerShell 7 (`pwsh`), with no
administrator rights:

```powershell
$package = (Resolve-Path .bin\package\sunny-*-windows-x64.zip).Path
$sha256 = (Get-Content "$package.sha256").Split(' ')[0]
pwsh -File tools\windows\Sunny.ps1 -Native -Action Install -Package $package -ExpectedPackageSHA256 $sha256
pwsh -File tools\windows\Sunny.ps1 -Native -Action Configure
```

Sunny installs into `%LOCALAPPDATA%\Programs\Sunny`, keeps its workspace in
`%LOCALAPPDATA%\Sunny\Workspaces\Default` and adds a `sunny` entry to Claude
Desktop's MCP configuration. [Operation](docs/operations.md#native-windows-installation)
covers the Live connection, diagnosis, update, rollback and uninstall.

The Windows server keeps workspaces and native realization
history on a fixed local NTFS drive, in files only your account and the machine's
administrators can read. Save the workspace in an ordinary folder: OneDrive and
other cloud-synchronized folders, network and removable drives, and drive roots
can hold the authored workspace, but Sunny refuses to keep native history there.

### Learn the tools

- [Author music](docs/authoring.md): the project model, a first phrase, editing and native realization.
- [Install and operate](docs/operations.md): packages, configuration, Live connection, backup and recovery.
- [Develop Sunny](docs/development.md): build profiles, tests and source ownership.

`tools/score_pipeline` in the source repository prepares PDF, page images,
MusicXML and MIDI for the corpus; every reading of a scan waits for a person's review.

## Deployment

On Windows, the native package carries the server and its paired Sunny Remote
Script; install both together with `-UserLibraryPath` and select Sunny as a
Control Surface in Live 12.4.5 Suite. On Linux, the verified Docker release
delivers the server, with the Remote Script installed on the Live PC.

For ongoing work, save the workspace, establish fresh authority with
`doctor_ableton`, then use the managed `project_realization_*` plan, apply,
inspect and update tools. They retain original operation receipts and reconcile
lost replies without replaying mutations. The separate
`project_*_to_ableton` deployment tools create a fresh realization; they are not
the managed revision workflow.

Managed writes need Live 12. The engine does not render or measure audio, and a native
parameter readback cannot establish sound or saved `.als` behaviour: listen to the Set
and reopen it. [Qualification](docs/qualification.md) checks one exact Live installation.

## License

[MIT](LICENSE). [Third-party notices](THIRD_PARTY_NOTICES.md) cover the bundled components.
