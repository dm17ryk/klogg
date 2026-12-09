# How to Build CILogg

## Overview

CILogg is actively developed and validated on Windows with Visual Studio 2022 and Qt 6.
This document keeps the practical build flow in one place and aligns it with the repo-local
instructions in `AGENTS.md`.

Rules that matter:

- Run CMake from `build_root`, never from the repository root.
- Prefer a clean Visual Studio developer shell without custom PowerShell profile state.
- For repeatable local automation, use the scripts under `scripts/codex`.

## Current Recommended Windows Setup

The current repo workflow assumes:

- Windows x64
- Visual Studio 2022 with MSVC tools
- Qt `6.12.0` LTS (MSVC 2022 kit)
- an out-of-tree build directory at `build_root`

Open a clean Visual Studio 2022 developer shell:

```bat
cmd.exe /d /k "d:\Program Files\Microsoft Visual Studio\2022\Enterprise\Common7\Tools\VsDevCmd.bat" -startdir=none -arch=x64 -host_arch=x64
```

Or from PowerShell:

```powershell
pwsh.exe -NoExit -NoProfile -Command "&{Import-Module 'd:\Program Files\Microsoft Visual Studio\2022\Enterprise\Common7\Tools\Microsoft.VisualStudio.DevShell.dll'; Enter-VsDevShell 3487df70 -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'}"
```

Set the environment expected by the repo:

```bat
set QTDIR=C:\Qt\6.12.0\msvc2022_64
set PATH=%QTDIR%\bin;%PATH%
set CMAKE_PREFIX_PATH=%QTDIR%
set CILOGG_WORKSPACE=D:\src\klogg
set CILOGG_BUILD_ROOT=build_root
set platform=x64
set CILOGG_QT=Qt6
set CILOGG_QT_DIR=%QTDIR%
set PATH=%VSINSTALLDIR%Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;%PATH%
set PATH=%VSINSTALLDIR%VC\vcpkg;%PATH%
set PATH=%USERPROFILE%\.pyenv\pyenv-win\shims;%PATH%
set PATH=%ProgramFiles(x86)%\Windows Kits\10\Debuggers\x64;%PATH%
d:
cd %CILOGG_WORKSPACE%
```

## Fast Path: Repo Scripts

For the current Windows workflow, prefer the repo helper scripts:

- `scripts/codex/build-windows.ps1`
- `scripts/codex/run-tests.ps1`
- `scripts/codex/run-cilogg-debug.ps1`
- `scripts/codex/collect-artifacts.ps1`

Examples:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\codex\build-windows.ps1 -Config RelWithDebInfo
powershell -ExecutionPolicy Bypass -File .\scripts\codex\run-tests.ps1 -Config RelWithDebInfo
powershell -ExecutionPolicy Bypass -File .\scripts\codex\run-cilogg-debug.ps1 -Config RelWithDebInfo
```

The build script configures and builds from `build_root`.
The test and run scripts also deploy the required Qt runtime files.

Windows CI uses Qt 6.12.0 for x64 and ARM64, including matching x64 host tools
for the cross build. macOS retains Qt 6.10.1 so the Intel package keeps its macOS 13
deployment target; shared source must continue to compile against that version.
Linux jobs retain their existing distribution Qt versions.

Install the Windows kit alongside older Qt installations, using a dedicated Python
environment with `aqtinstall==3.3.0`:

```powershell
python -m pip install 'aqtinstall==3.3.0'
python scripts/codex/aqt-windows-612.py install-qt windows desktop 6.12.0 win64_msvc2022_64 --outputdir C:\Qt --modules qt5compat qtserialport qtimageformats --archives qtbase qtsvg qttools qttranslations
```

The adapter handles Qt 6.12's architecture-specific metadata directory while
retaining aqt's hash verification and relocation. Add `--dry-run` to inspect
package selection. Use a fresh build directory under `build_root` when switching
Qt kits, to avoid mixing cached CMake paths or deployed DLLs from different versions.

## Manual Windows Build

Create the build directory once:

```bat
mkdir build_root
cd build_root
```

Configure with Visual Studio 2022:

```bat
cmake -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release ..
cmake -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=RelWithDebInfo ..
cmake -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Debug ..
```

Build:

```bat
cmake --build . --config Release
cmake --build . --config RelWithDebInfo
cmake --build . --config Debug
```

Output binaries are placed under `build_root/output/<Config>`.

## Deploy Qt Runtime on Windows

Before running `cilogg.exe` or the test executables, deploy the Qt runtime next to them:

```bat
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\Release\cilogg.exe"
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\RelWithDebInfo\cilogg.exe"
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\Debug\cilogg.exe"
```

For tests:

```bat
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\Release\cilogg_itests.exe"
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\RelWithDebInfo\cilogg_itests.exe"
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\Debug\cilogg_itests.exe"
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\Release\cilogg_tests.exe"
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\RelWithDebInfo\cilogg_tests.exe"
"%QTDIR%\bin\windeployqt.exe" "%CD%\output\Debug\cilogg_tests.exe"
```

## Running Tests

Tests are enabled by default. To disable them, pass:

```bat
-DKLOGG_BUILD_TESTS=OFF
```

Run tests from `build_root`:

```bat
ctest --build-config Release --verbose
ctest --build-config RelWithDebInfo --verbose
ctest --build-config Debug --verbose
```

The unit tests run as six ctest entries: `cilogg_tests_plugins`, `cilogg_tests_packs_bridges`,
`cilogg_tests_crashdumps`, `cilogg_tests_previewdecoder`, `cilogg_tests_process` (automatic-response
process steps, which start real programs) and `cilogg_tests_other`. Each is a separate process with a
180 s timeout, run one at a time. Their Catch2 test specs together cover every case once, except the
hidden `[.]` ones, which run only when named (`tests/unit/CMakeLists.txt`). `ctest -L cilogg_unit`
runs all six. Before #240 the unit
tests were the single entry `cilogg_tests`, and no entry has that name now. A script that selects
tests by name or label should pass `--no-tests=error` (CMake 3.17 or newer), so that a selection
matching nothing fails instead of passing.

For the current Windows flow, `scripts/codex/run-tests.ps1` is the easiest option because it
deploys Qt first and copies the `qoffscreen` platform plugin required by the UI tests.

## Running CILogg

After deploying Qt:

```bat
output\RelWithDebInfo\cilogg.exe
```

For deterministic GUI automation runs, set:

```bat
set CILOGG_AUTOMATION=1
```

Or use:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\codex\run-cilogg-debug.ps1 -Config RelWithDebInfo
```

## Important CMake Options

Backend selection:

- `-DKLOGG_USE_HYPERSCAN=ON|OFF`
- `-DKLOGG_USE_VECTORSCAN=ON|OFF`

Only one accelerated backend can be enabled at a time. If both are disabled, CILogg uses Qt
regular expressions only.

Current defaults by target:

- Windows x64: Hyperscan
- Windows arm64: Vectorscan
- Linux x64: Hyperscan
- Linux arm64: Vectorscan
- macOS x64: Hyperscan
- macOS arm64: Vectorscan

Other useful options:

- `-DKLOGG_BUILD_TESTS=OFF` to skip tests
- `-DKLOGG_BUILD_DOCUMENTATION=OFF` to skip generated docs
- `-DKLOGG_USE_SENTRY=ON` to enable crash dump collection support
- `-DKLOGG_USE_MIMALLOC=OFF` to disable mimalloc where applicable
- `-DKLOGG_USE_LTO=OFF` to disable link-time optimization
- `-DKLOGG_GENERIC_CPU=ON` for more conservative CPU targeting
- `-DCILOGG_GITHUB_OAUTH_CLIENT_ID=<id>` to use another GitHub OAuth App for Sign in with GitHub
  (#339). Its client secret is read at configure time from the environment variable
  `CILOGG_GITHUB_OAUTH_SECRET` (CI sets it from the Actions secret of the same name) and is never
  committed, cached or printed. A build without it hides *Sign in with GitHub*; GitHub plugin
  repositories still work with a personal access token or the Git Credential Manager.

## Linux and macOS Notes

CILogg still supports Linux and macOS builds, and CI covers those paths. The current repo
documentation and helper scripts are Windows-first because that is the active development
environment.

Common requirements across non-Windows platforms:

- CMake
- C++17-capable compiler
- Qt 5.9+ or Qt 6
- Ragel for accelerated regex builds
- optional system installs of Hyperscan or Vectorscan, TBB, uchardet, and xxHash

Typical non-Windows configure flow:

```bash
mkdir build_root
cd build_root
cmake -DCMAKE_BUILD_TYPE=RelWithDebInfo ..
cmake --build .
ctest --build-config RelWithDebInfo --verbose
```

For exact platform matrices and package settings, use `.github/workflows/ci-build.yml` as the
source of truth.

## Project Layout

- `src/`: application, UI, scripting, crash handling, version, and lab features
- `tests/unit` and `tests/ui`: unit and UI test suites
- `test_data/`: fixtures and sample logs
- `Resources/`: icons, resources, translations
- `cmake/`: shared CMake helpers and version/resource generation
- `3rdparty/`: vendored/build-time dependencies
- `packaging/`: release packaging assets
- `scripts/codex/`: repeatable Windows build/test/run automation

## Troubleshooting

- If CMake or MSVC tools are missing, confirm you are running from a VS 2022 developer shell.
- If Qt DLLs are missing at runtime, run `windeployqt` again for the target executable.
- If GUI automation is flaky, use `CILOGG_AUTOMATION=1` and collect screenshots/logs/artifacts before changing behavior.
- If you need Windows crash investigation, use:

```bat
cdb "output\Debug\cilogg.exe"
```
