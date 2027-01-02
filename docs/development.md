# Developing Sunny

The engine and ordinary development tests work without Ableton. Start with CMake and the affected product workflow; the optional analysis tools answer separate questions.

[Sunny](../README.md) · [Authoring](authoring.md) · [Operation](operations.md) · [Development](development.md) · [Qualification](qualification.md)

## Source ownership

Follow a musical request through these boundaries:

| Concern | Owning code |
|---|---|
| Theory, Score/Timbre/Mix/Corpus types, rules and mutations | `include/sunny/core/`, `src/core/` |
| Exact musical events to scheduled/render controls | `include/sunny/render/`, `src/render/` |
| Public MCP schemas, shared authoring sessions and project transactions | `src/infrastructure/mcp/` |
| MIDI, notation and target compilation | `src/infrastructure/formats/` |
| Native planning, durable dispatch, receipts and reconciliation | `src/infrastructure/ableton/` |
| Live's native objects and main-thread execution | `remote_script/Sunny/` |
| Locked delivery and Windows operation | `tools/release.py`, `Dockerfile`, `cmake/WindowsPackage.cmake`, `tools/windows/` |

The core owns musical meaning. MCP owns the public request boundary and session;
it delegates domain edits to the core. Native realization keeps operational
history outside authored undo and resolves current objects through the bridge.
The configure-time layer check prevents dependencies from pointing back up this
chain. Formal specifications describe contracts; Git and issues retain history.

For managed native work, start with `realization_tools.cpp` for the MCP endpoint.
Its private `realization_state` module admits the owning revision, derives the
musical projection, selects retained history and fences dispatch. Reading saved
history does not grant current native authority. `realization_coordinator.cpp`
composes the selected endpoints into project phases and bounds their replies.

## Related design references

Sunny connects checked symbolic music, production intent and durable native
editing. These related systems help explain the choices at those boundaries:

| Reference | Relevant design | Sunny boundary |
|---|---|---|
| [music21](https://music21.org/music21docs/about/what.html) | Symbolic composition, notation and analysis introduced through executable musical examples | The [first phrase](authoring.md#a-first-phrase-without-live) connects document creation, inspection, saving and export. |
| [MuseScore](https://handbook.musescore.org/basics/parts) | Instrument parts stay connected to a common score while their presentation can differ | Stable Part identities connect Score, Timbre and Mix through edits, undo and reopen. |
| [Ardour](https://manual.ardour.org/working-with-sessions/session-templates/) | Session templates retain track, bus, plugin and routing setup | Authored workspace, machine configuration and native history have separate ownership and [recovery rules](operations.md). |
| [TidalCycles](https://tidalcycles.org/docs/innards/what_is_a_pattern/) | Patterns map rational time spans to events | Rational Score durations use whole-note units; target compilation converts them to quarter-note beats while preserving sounding-versus-attack semantics. |

These are design references; the [authoring guide](authoring.md) defines Sunny's
actual capabilities and native limits.

## Building

You need CMake 3.28 or later, a C++23 compiler (GCC 13+ or Clang 16+) and, for the optional
Python bindings, Python 3.10+ with development headers.

```bash
cmake --preset release          # configure into .bin/
cmake --build --preset release
ctest --preset release          # C++ tests
```

Windows is a native build, not a Docker one. Use an x64 Visual Studio 2022 (or later)
developer shell (`vcvars64.bat`) with the "C++ Clang tools for Windows" component,
which also supplies CMake and Ninja, and Python 3.10+. The build selects
`clang-cl` instead of `cl`: MSVC rejects the `consteval` MIDI types in the tests
and needs over 17 GB for one optimized source. `cl` remains the compiler for the
separate Max package. A `clang-cl` process can use about 2 GB, so on a machine
with little memory limit the build with `cmake --build --preset release --parallel 4`.
The Windows tests create symbolic links, which needs Developer Mode or the
symbolic-link privilege. `cmake --build --preset release --target
sunny-windows-package` then writes the installable native package to `.bin/package/`
([installation](operations.md#native-windows-installation)).

The Windows server always keeps native realization history with its NTFS writer;
there is no build option to turn it off. Workspaces with native history, and the
temporary folders the tests use, must be on a fixed local NTFS drive outside
OneDrive and other cloud-synchronized folders, network and removable drives.

`cmake --preset debug` builds into `.bin-debug/`. To install the server, libraries, headers and
CMake package files, run `cmake --install .bin --prefix /your/prefix`.

The Makefile wraps common tasks:

```bash
make                  # build and run the C++ tests
make python-check     # ruff, mypy, native stub comparison, Python tests
make package-check    # build a separate program against the installed package
make max-sdk-header-check  # compile the Max wrappers against the pinned Max SDK headers
make coverage         # line and branch coverage (clang)
make analysis         # CodeQL queries and Mull mutation testing
make help
```

Source files are listed explicitly in CMake, so re-run the configure step after adding one.

For a build outside the checkout, use ordinary CMake instead of changing the
presets or moving an existing CMake cache:

```bash
cmake -S . -B /tmp/sunny-build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/sunny-build --parallel 2
ctest --test-dir /tmp/sunny-build --output-on-failure
```

The preset directories are generated output. Some existing trees also retain
qualification artifacts; check their provenance and consumers before removing
them. Keep authored workspaces, native histories and release archives outside
the checkout. Git preserves committed source history, not ignored evidence.

## Which checks to run

Use the affected existing domain tests for a focused change and the integrated
workflow when a change crosses ownership or persistence boundaries. Before a
release, complete the required integrated and platform gates. Retain valid
results for unchanged artifacts with their source identities.

CodeQL, mutation testing and coverage are optional tools for specific questions.
They do not replace a working public musical workflow or native qualification.
Do not run every analyser as a prerequisite to an unrelated small edit.

## Python

The optional `sunny` package is a thin layer over the same engine:

```bash
uv build --wheel && uv pip install dist/sunny-*.whl    # or `uv sync` in a checkout
```

```python
from sunny.core.engine import TheoryEngine

engine = TheoryEngine()
engine.get_scale_notes("C", "lydian", octave=4)
engine.generate_progression("C", "major", ["I", "vi", "IV", "V"])
```

The package raises an error if its native module is missing rather than approximating.

For tests against an existing build outside the checkout, select its extension
and MCP executable together:

```bash
SUNNY_NATIVE_BUILD_DIR=/tmp/sunny-build/python \
SUNNY_MCP_BINARY=/tmp/sunny-build/sunny-mcp \
uv run pytest tests/python/
```

On Windows, configure the build for the environment's interpreter so that the
extension matches it, and install only the test dependencies: the CMake build
provides the extension, and an editable install of the project would compile it
again. In PowerShell, from the same developer shell:

```powershell
uv sync --all-extras --no-install-project
cmake --preset release "-DPython_EXECUTABLE=$PWD\.venv\Scripts\python.exe"
cmake --build --preset release
$env:SUNNY_NATIVE_BUILD_DIR = "$PWD\.bin\python"
$env:SUNNY_MCP_BINARY = "$PWD\.bin\sunny-mcp.exe"
uv run --no-sync ruff format --check .
uv run --no-sync ruff check .
uv run --no-sync mypy python/sunny --ignore-missing-imports
uv run --no-sync python tests/python/run_native_stubtest.py
$env:PSModulePath = $null  # Windows PowerShell 5.1 test children need their own module path
uv run --no-sync pytest tests/python/
```

On Windows, `test_windows_history_crash.py` attaches a debugger to the built server
and kills it at each flush, rename and temporary write. `test_windows_native_package.py`
packages the build and runs install, update, rollback, interrupted update and uninstall
in temporary roots; `test_windows_installed_server.py` drives the installed server
through its MCP client entry against the modelled Live; `test_windows_native_qualification.py`
runs the packaged qualification kit against the installed server. All three need PowerShell 7.

Two groups of notation tests need outside tools and skip without them.
`SUNNY_LILYPOND_COMMAND` names a LilyPond 2.24 command. `SUNNY_MUSICXML_SCHEMA` names a
directory holding `musicxml.xsd`, `xlink.xsd` and `xml.xsd` from `schema/` of
[w3c/musicxml](https://github.com/w3c/musicxml) at commit
`799e2defb2ece0ae7bafe08dcbcac25b2c631d53`; the tests check their SHA-256, and
`uv sync --all-extras --group musicxml` installs the readers. CI runs both on Python 3.12.

The explicit native directory must contain the extension; pytest and the stub
checker refuse a different installed copy. Without that selector, pytest honours
an extension on `PYTHONPATH`, then falls back to `.bin/python`.
`make python-check BUILD_DIR=/tmp/sunny-build` builds and checks that directory.

## How it is tested

Development does not require Ableton. The C++ and Python suites exercise the engine, the
documents, the notation and MIDI writers, the MCP server and the TCP bridge. Live itself is
represented by one offline model of its Python API (`tests/python/live_model.py`), built from
Ableton's own Remote Script sources and the Live Object Model documentation. End-to-end tests run
the real `sunny-mcp` over MCP, through TCP and the real Remote Script, into that model, and check
the resulting Set: notes in beats, tracks, devices, mixer values, routing and the change journal,
for both Live 11 and Live 12.

Some checks compare musical output with standards or hand-derived examples.
Others check lossless round trips, preserved state or relationships between
transformed inputs and outputs. These properties support different claims:
round-trip equality alone does not establish musical correctness.

CI defines Linux/macOS engine and end-to-end checks, a native Windows job that builds the
`release` preset with `clang-cl`, runs both suites and installs the package it builds, a locked release producer →
archive verifier → same-image full-release ZIP gate, named-volume crash/restore checks, actual
Windows installer/transfer/doctor fixtures, and Max builds on macOS/Windows. These workflow
definitions are not a claim that the current changes have run successfully in CI. Local source/model
and Windows fixture results remain distinct from final released-image and native-host evidence.

## Repository layout

| Path | Contents |
|---|---|
| `include/sunny/`, `src/` | C++ engine: `core` (theory and documents), `render`, `max`, `infrastructure` (formats, MCP, Ableton bridge) |
| `apps/` | The `sunny-mcp` entry point |
| `remote_script/Sunny/` | The native Live Remote Script, configuration consumer and shared bridge contract |
| `release/`, `tools/release.py`, `Dockerfile` | Locked paired image/native/operator release producer and verifier |
| `tools/windows/` | Native Windows package lifecycle, stdio launcher and doctor; Docker-release installation, transfer and scoped recovery |
| `tools/live_qualification/` | Final-host kit for the Docker and native Windows routes, and all 23 original obligations |
| `python/sunny/` | Python package |
| `max-package/` | Max externals, help patchers and reference pages |
| `tests/` | C++ and Python tests, mirroring the source layout |
| `docs/formal/` | Specifications of the music model, the four documents, projects and rendering |
| `cmake/`, `.analysis/` | Build policy, layering checks and static-analysis queries |

The layering rule is enforced at configure time: `core` depends on nothing else in Sunny,
`render` only on `core`, and `infrastructure` on both.
