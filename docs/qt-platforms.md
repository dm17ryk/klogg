# Qt versions and desktop compatibility

The CI matrix targets configurations listed in Qt 6.12's supported-platform
table. RHEL-compatible packages use AlmaLinux for public CI. Ubuntu 26.04 remains
deferred.

| Target | Qt | Minimum / compatibility choice |
| --- | --- | --- |
| Windows x64 and ARM64 | 6.12.0 | Existing MSVC 2022 packages |
| Ubuntu 22.04 x64 DEB | 6.12.0 | Jammy, GCC 11 |
| Ubuntu 24.04 x64 and ARM64 DEB | 6.12.0 | Noble, GCC 13 |
| Debian 12 x64 DEB | 6.12.0 | Bookworm, GCC 12 |
| RHEL-compatible 9.6 / 10.0 x64 RPM | 6.12.0 | AlmaLinux 9.6 / 10.0, GCC 11 / 14, Qt-only search backend |
| openSUSE Leap 16.0 x64 RPM | 6.12.0 | GCC 15; manual package installation |
| AppImage x64 / ARM64 | 6.12.0 | Existing Jammy / Noble build baselines |
| Modern macOS Intel and Apple Silicon | 6.12.0 | macOS 14.4+, built on macOS 15 Intel / macOS 26 ARM with Xcode 16+ |
| Compatibility macOS Intel / Apple Silicon | 6.10.1 | macOS 13 / 14.0 respectively |
| Older-named Ubuntu packages and Fedora targets | Existing versions | Compatibility builds; no claim of Qt 6.12 vendor support |

Qt's prebuilt ARM64 SDK requires glibc 2.39, so ARM64 AppImages retain their
Ubuntu 24.04 minimum. ARM desktop support is qualified against Qt's Raspberry
Pi 5 reference hardware. Adding other supported Linux distributions is separate
work; platform support alone does not guarantee matching distribution packages.
Debian ARM64 is not added: the vendor SDK's glibc 2.39 requirement exceeds
Debian 12's glibc 2.36. Supporting it requires a Qt source build. RHEL-compatible
packages use AlmaLinux's public BaseOS, AppStream and CRB repositories without
subscription credentials. They are built and clean-install tested on AlmaLinux,
not native RHEL, and do not imply Qt vendor certification for AlmaLinux or Rocky
Linux. RPM filenames end in `-rhel9-compatible.rpm` or `-rhel10-compatible.rpm`;
the updater maps them to the exact RHEL 9.6 / 10.0 versions. Installation on
AlmaLinux or Rocky Linux is manual because updater distro aliases are not added.
openSUSE packages
require manual installation because the current updater implements `dnf`, not
`zypper`; its unsupported-distribution guard remains in effect.

## Native Linux deployment

Supported native DEBs and the new RPMs enable `KLOGG_BUNDLE_QT_RUNTIME`. Qt's deployment API
installs the vendor runtime and selected plugins under a private CILogg library
directory. Executables, updater/search helpers, preinstalled plugins and plugin
SDK files move together. Public `cilogg` and `cilogg_grep` launchers retain
their normal names and execute the canonical private binary path. This matters
for Qt 6.12, which preserves the original execution path rather than resolving
the public symlink when locating `qt.conf`. The private configuration and relative RPATH avoid changing
other applications' Qt discovery or depending on a build-machine `/opt/Qt` path.

Each upgraded DEB job installs the actual package and its system dependencies in
a clean matching distribution container and runs `cilogg --help` offscreen. New
RHEL-compatible RPMs receive the same check in clean AlmaLinux containers. Release
validation accepts the older layout, command symlinks and launchers, and rejects a
resolved executable outside the extracted package. CTest and AppImage runtime
checks remain part of their respective build jobs. Qt version, compiler, CMake,
selected SDK architecture and deployment decisions appear in CI logs.

Qt versions are selected per matrix row and passed as a Docker build argument.
Shared Ubuntu images default to 6.10.1 so older compatibility targets do not
change implicitly. The installer is pinned to aqtinstall 3.3.0.

## AppImage host libraries

The AppImage bundles Qt and most libraries, but not the host's graphics, X11 and
font libraries. Both `cilogg` and the command-line search `cilogg_grep` load
them, so on a headless server or a minimal container `cilogg_grep` stops at
start-up (exit code 127, "error while loading shared libraries") until they are
installed. `cilogg_grep` does not draw anything; it inherits the dependency from
the Qt Gui and Widgets libraries it links (#295). Install:

| Distribution | Packages |
| --- | --- |
| Debian / Ubuntu | `libopengl0 libglx0 libgl1 libegl1 libx11-6 libfontconfig1 libfreetype6` |
| Fedora | `libglvnd-opengl libglvnd-glx libglvnd-egl libX11 fontconfig freetype` |

A desktop installation normally has them already.

## Modern macOS packages

The additional DMGs end in `-mac-x64-qt612.dmg` or `-mac-arm64-qt612.dmg`.
They require macOS 14.4+. The existing DMGs and update ZIPs retain their names
and earlier deployment targets.

The Qt 6.12 Intel job uses `macos-15-intel` after repeated hosted-runner failures
on `macos-26-intel`. This changes the build host, not the deployment target or Qt
version. The ARM job continues to build and test on macOS 26. Intel macOS 26
runtime validation remains separate from the Intel build on macOS 15.

On 2026-11-12 hosted `macos-15` (ARM) runners stopped being allocated. Jobs
waited 15 minutes and were cancelled without starting. These jobs moved to
`macos-26` (ARM):

- the Qt 6.10.1 ARM build;
- the workbench parity and benchmark self-tests;
- the ARM DMG packaging check;
- the release macOS validation.

Deployment targets and package names are unchanged. `macos-15-intel` is
unaffected.

On 2026-11-26 the hosted Apple Silicon runners ran short of capacity. Jobs
on `macos-15`, `macos-26` and `macos-latest` waited, and GitHub failed many of
them with "The job was not acquired by Runner of type hosted even after multiple
attempts" and the notice "Due to capacity constraints, jobs targeting macOS arm64
runners may experience longer queue times". `macos-14` is retired ("The
configuration 'macos-14-arm64-us-default' is not supported"). `macos-15-intel`
started in under two minutes (#193). Release validation therefore runs on
`macos-15-intel`: it only mounts DMGs and checks files.

Modern Qt 6.12 builds are **manual-install packages**. They do not produce an
automatic-update ZIP, since older installed updater clients do not understand
a package's minimum macOS version. Automatic updates, including updates from a
manually installed modern build, use the compatible Qt 6.10.1 bundle. Install a
subsequent `-qt612.dmg` manually to retain Qt 6.12. A modern updater channel needs
a separately deployed compatibility-aware updater contract.

### Hosted macOS runner outages

`timeout-minutes` only bounds a job that runs; a job waiting for a runner can
stay queued for hours. The Mac jobs in `CI Build` stop after 150 minutes of
running. A stuck Apple Silicon queue is handled by this rule:

1. A Mac arm64 job with no runner after 60 minutes counts as an outage. Open
   an issue, or comment on the open one, with the run links.
2. If only one label is affected, switch labels: set the repository variable
   `CILOGG_MACOS_ARM64_RUNNER` (Settings, Secrets and variables, Actions,
   Variables) to `macos-15`, `macos-26` or `macos-latest`, whichever allocates,
   then cancel the stuck run and run it again. The two arm64 jobs of `CI Build`
   read it; the path-filtered workflows (DMG packaging, workbench parity and
   benchmarks, plugin examples) keep their labels. Delete the variable once
   `macos-26` allocates again.
3. While no Apple Silicon label allocates, a pull request may merge when every
   other job passed and its macOS arm64 jobs, in any workflow, were cancelled
   without a runner. The pull request says so and links the issue.
4. A release during the outage: once every other job of the master `CI Build`
   run has passed, cancel the run. Then start `Make CI Release` with
   `ci-run-id` set to that run and `allow-missing-macos-arm64` checked. The
   workflow refuses the run unless its only unsuccessful jobs are Mac arm64
   jobs that never got a runner; a job that ran and failed still blocks the
   release. Only the packages of those jobs may be missing; the package of an
   arm64 job that succeeded is still required. The release notes name the
   missing arm64 packages.
5. Without `allow-missing-macos-arm64`, a release needs all four macOS
   packages, and a run named by `ci-run-id` must be successful. Make a release
   with the arm64 packages as soon as their jobs run again.

References: [Qt 6.12 supported platforms](https://doc.qt.io/qt-6.12/supported-platforms.html),
[Qt Linux deployment](https://doc.qt.io/qt-6.12/linux-deployment.html),
[AlmaLinux repositories](https://wiki.almalinux.org/repos/AlmaLinux.html),
[GitHub runner images](https://github.com/actions/runner-images).
