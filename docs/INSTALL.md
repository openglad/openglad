# Building OpenGlad

OpenGlad uses **CMake 3.25+** as its primary build system. It targets **C++20** and builds on Linux, macOS, Windows, and the web (via Emscripten).

## Dependencies

### Linux (Debian/Ubuntu)

```bash
sudo apt-get install cmake ninja-build pkg-config \
  libphysfs-dev libzip-dev libyaml-dev zlib1g-dev
```

SDL3 is auto-fetched (pinned `release-3.4.8`) when no system sdl3 is found;
install `libsdl3-dev` where available (Ubuntu 25.04+) to use a system copy.

### macOS (Homebrew)

```bash
brew install cmake ninja pkg-config sdl3 physfs libzip libyaml zlib
```

### Windows

Install [vcpkg](https://github.com/microsoft/vcpkg) and use the vcpkg preset (see below), or install SDL3 manually and ensure it is on the system `PKG_CONFIG_PATH`.

### Nix

OpenGlad includes a Nix flake for Linux development and packaged native builds.
On a bare container with Nix flakes enabled, enter the development environment
with:

```bash
nix develop
```

The shell provides the native CMake toolchain and dependencies used by the
documented presets: CMake, Ninja, pkg-config, SDL3, ncurses, GTest,
lua-language-server, coverage tools, debugger tools, and common script
utilities.

Inside the shell, use the standard CMake presets:

```bash
cmake --preset dev-debug
cmake --build --preset dev-debug
./build/dev-debug/openglad
```

The flake also exposes a packaged build that installs runtime assets and wraps
the executables so they launch from the correct asset directory:

```bash
nix build .#openglad
nix run .#
```

`nix build` produces wrappers for `openglad`, `openscen`, `openglad_text`,
`openglad_server`, `openglad_curses`, and `openglad_demo`.

---

## Quick Start (CMake Presets)

The recommended way to build is with CMake presets. These are defined in `CMakePresets.json`.

### Development Debug Build

```bash
cmake --preset dev-debug
cmake --build --preset dev-debug
```

This produces `openglad` and `openscen` (the level editor) in `build/dev-debug/`.

### Run the Game

```bash
./build/dev-debug/openglad
```

### Run Tests

```bash
cmake --preset ci-test
cmake --build --preset ci-test
ctest --preset ci-test
```

---

## All CMake Presets

| Preset | Purpose |
|--------|---------|
| `dev-debug` | Development debug build (Ninja, tests enabled) |
| `dev-release` | Optimized build (RelWithDebInfo, no tests) |
| `ci-test` | CI standard build + full test suite |
| `ci-asan` | AddressSanitizer + UBSan build + tests |
| `ci-tsan` | ThreadSanitizer build + tests |
| `ci-coverage` | Coverage-instrumented build (used by the coverage gate) |
| `ci-fuzz` | libFuzzer targets |
| `dev-debug-vcpkg` | Debug build using vcpkg toolchain |
| `dev-debug-conan` | Debug build using Conan toolchain |
| `web-emscripten` | Emscripten WebAssembly build |

### vcpkg Toolchain

```bash
export VCPKG_ROOT=/path/to/vcpkg
cmake --preset dev-debug-vcpkg
cmake --build --preset dev-debug-vcpkg
```

### Conan Toolchain

```bash
conan install . --output-folder=build/conan --build=missing
cmake --preset dev-debug-conan
cmake --build --preset dev-debug-conan
```

---

## Web Build (Emscripten)

The web build compiles to WebAssembly, allowing the game to run in a browser.

### Prerequisites

Install the [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html):

```bash
git clone https://github.com/emscripten-core/emsdk.git
cd emsdk
./emsdk install latest
./emsdk activate latest
source ./emsdk_env.sh   # Run in each new terminal, or add to shell profile
```

### Build

```bash
./scripts/build_web.sh
```

This outputs to `dist/`:
- `play.html` — HTML shell with canvas
- `play.js` — JavaScript runtime
- `play.wasm` — WebAssembly binary
- `play.data` — Packaged game assets
- `manifest.webmanifest`, `icon.svg`, `icon-192.png`, `icon-512.png`,
  `apple-touch-icon.png` — install metadata and platform icons for
  standalone/fullscreen play

On supporting mobile browsers, the manifest also makes **Add to Home Screen**
available. The installed app permits both portrait and landscape play.

### Run Locally

```bash
cd dist && python3 -m http.server 8080
# Open http://localhost:8080/index.html
```

### Embedding / hosting for multiple users

The web build persists each player's companies, config and campaigns to the
browser's IndexedDB, in a store scoped to the **page origin**. If you serve
OpenGlad to more than one person from a single origin (an embed, a portal, a
kiosk), they will share one set of companies unless you give each a separate
persistence namespace.

Set `window.__opengladPersistNamespace` to an opaque, caller-chosen token
**before `play.js` loads** — for example, an inline `<script>` in the shell
`<head>`:

```html
<script>
  // One isolated persistence store per token.
  window.__opengladPersistNamespace = "u_9f83c1a4e2b7";
</script>
```

- **Allowed:** 1–64 characters of `A–Z a–z 0–9 _ -`. A hash or base64url digest
  of your own user identifier is a good choice.
- **Absent, empty, or invalid:** OpenGlad uses the default shared store — exactly
  as with no embedding. An invalid value is ignored (with one console warning);
  passing a valid token, or nothing, is the caller's responsibility.
- The virtual filesystem layout (`save/`, `cfg/`, `campaigns/`, …) is identical
  inside each namespace; only the browser-side backing store is separated.
- The token is **not authentication and not a secret** — it is the name of a
  persistence store, visible in browser dev-tools. It selects *where* data is
  stored; it grants nothing. Deriving it from a stable per-user value keeps a
  user's companies across their sessions on that browser.
- A host that switches an existing shared deployment to namespaces starts each
  user with a fresh per-namespace store; migrating prior shared data is out of
  scope for OpenGlad.

### Pull Request Previews

After the required WASM Playwright tests pass, CI deploys same-repository pull
requests to a stable Cloudflare Pages address:

```text
https://pr-<number>.openglad.pages.dev
```

Each update to the pull request replaces that alias with the newest successful
build. The workflow posts one comment on the pull request — updated in place on
every push, never duplicated — carrying that alias, the immutable deployment URL
for the exact build, and the commit hash the build stamps on its main menu (a
pull-request build has no version number), so the comment and the running game
can never disagree. It also records the
link as a GitHub Deployment and in its job
summary. Pull requests from forks and Dependabot pull requests still build and
test, but are not deployed: repository Cloudflare credentials are never made
available to their code, and their artifacts are not promoted by a privileged
follow-up workflow.

### Production Deployment

Every push or merge to `master` deploys production from the same workflow,
after the WASM Playwright tests pass: the relay Worker (rooms + cloud-save
vault) first, then the exact `dist/` the tests validated goes to
`https://openglad.pages.dev`. Rapid successive pushes cancel older in-flight
master runs so the newest commit always deploys last.

The same `dist/` is archived first at a permanent per-version address:

```text
https://v2-<n>.openglad.pages.dev
```

where `<n>` is the commit count of that master commit (see
[Releases](#releases)). Nothing is ever rebuilt to keep an old build playable,
so every version that shipped stays available for comparison:

```text
https://openglad.pages.dev/versions/
```

That index is regenerated on every production deploy by
[`scripts/web/versions_index.py`](../scripts/web/versions_index.py), reading the
Cloudflare Pages deployment list rather than guessing from git. Deployments made
before per-version aliases existed have no `v2-<n>` address and are listed by
their immutable deployment URL.

### Releases

Openglad versions are `2.<commit count>`: the major is hand-edited, the minor is
`git rev-list --count HEAD` of the built commit, so `2.1073` names exactly one
master commit. `openglad -v`, `openglad_curses --version` and the main-menu
stamp all print the same number, next to the commit hash. Only a build of a
commit on master's history shows the number; any other build (a pull-request
preview, a local branch) prints only its hash, because its commit count is not
a version. A local build of a master commit with uncommitted changes to tracked
files prints only its hash too, with a `+` after it (`7e7f4079+`): it is not the
commit it counts.

Every push to `master` starts `.github/workflows/release.yml`. It builds the
three native packages and calls the web test/deploy workflow for the same
commit, then publishes only after both pass — tag `v2.<n>`, marked `latest`,
with Linux, Windows and macOS archives named by platform, so
`releases/latest/download/openglad-linux-x86_64.tar.gz` is a stable URL.
Master pipelines queue without cancelling earlier pushes. PRs validate native
packages and web previews; other branch pushes cannot publish releases.

The Windows ZIP is built with GCC in MSYS2's UCRT64 environment, so it runs on
the Universal C Runtime that is part of Windows 10 and 11. It includes the
recursively discovered non-system DLLs for both executables. Before upload, CI
extracts the ZIP, runs both programs with the build tools removed from `PATH`,
and verifies that removing a required DLL makes those launches fail. Desktop
archives include the core class pack.

A build that git cannot place (a source tarball with no git, a repository with no
commit, a checkout with no `origin/master`, a shallow clone) cannot tell that its
commit is on master, so it shows only its hash (`nogit` without git).
Packagers who need the number pass it, with the answer; an explicit
`OPENGLAD_ON_MASTER` decides alone, whatever the tree holds:

```bash
cmake --preset dev-release -DOPENGLAD_COMMIT_COUNT=1073 -DOPENGLAD_GIT_HASH=7e7f4079 -DOPENGLAD_ON_MASTER=ON
```

Maintainer setup for `.github/workflows/wasm-e2e.yml`:

- Configure the `CLOUDFLARE_API_TOKEN` Actions secret with Account /
  Cloudflare Pages / Edit permission. The production relay deploy additionally
  needs Workers Scripts / Edit on the same token (used by the relay deploy step
  of this same workflow).
- Configure the `CLOUDFLARE_ACCOUNT_ID` Actions secret for the account that
  owns the `openglad` Pages project.
- Keep preview deployments enabled for that project. CI deploys the synthetic
  branch `pr-<number>`, which Cloudflare aliases to
  `pr-<number>.openglad.pages.dev`; it does not replace the production
  `openglad.pages.dev` deployment.
- If multiplayer should work in previews, configure the Pages preview
  environment's `RELAY` service binding to the `openglad-relay` Worker.
  Without that preview binding the static game still loads, but `/relay`
  requests return `503`.
- That same preview binding is what makes multiplayer work on the archived
  `v2-<n>` versions: Cloudflare treats every non-production branch as a
  preview deployment, so an old version listed on `/versions/` is playable
  either way, but can only host or join rooms when the preview `RELAY`
  binding is configured.

---

## Build Targets

The CMake build produces these targets:

| Target | Description |
|--------|-------------|
| `openglad` | The game binary |
| `openscen` | The level editor (compiled with `-DOPENSCEN`) |
| `og_unit_*` | Headless unit test binaries |
| `og_test_*` | SDL integration test binaries |
| `openglad_text` | Headless text client used by script-based CTest entries |

### Build Specific Targets

```bash
cmake --build --preset dev-debug --target openglad
cmake --build --preset ci-test -j"$(nproc)"
ctest --test-dir build/ci-test --parallel "$(nproc)" --output-on-failure --timeout 180
ctest --test-dir build/ci-test -L unit
ctest --test-dir build/ci-test -R og_test_walker
```

---

## CMake Options

| Option | Default | Description |
|--------|---------|-------------|
| `BUILD_TESTING` | OFF | Build the test suite |
| `BUILD_EDITOR` | ON | Build the scenario editor (openscen) |
| `OPENGLAD_INSTALL_ASSETS` | ON | Install runtime asset directories |
| `ENABLE_COVERAGE` | OFF | Enable gcov/lcov coverage instrumentation |
| `ENABLE_SANITIZERS` | OFF | Enable AddressSanitizer + UBSan |
| `ENABLE_CLANG_TIDY` | OFF | Enable clang-tidy during compilation |
| `ENABLE_CPPCHECK` | OFF | Enable cppcheck during compilation |
| `OPENGLAD_USE_SYSTEM_DEPS` | ON | Prefer system/package-manager dependencies over FetchContent fallbacks |
| `OPENGLAD_REQUIRE_SYSTEM_DEPS` | OFF | Fail configure if package dependencies are unavailable |
| `OPENGLAD_FETCH_DEPS` | ON | Fetch missing upstream dependencies with CMake FetchContent |
| `OPENGLAD_FETCH_IXWEBSOCKET` | ON | Fetch pinned upstream IXWebSocket when no package is provided |

---

## Convenience Scripts

Shell scripts in `scripts/` provide quick-build shortcuts:

| Script | Description |
|--------|-------------|
| `scripts/build_native.sh` | Quick native release build |
| `scripts/build_test.sh` | Build all grouped test binaries |
| `scripts/build_web.sh` | Emscripten/WASM build |
| `scripts/build_coverage.sh` | Coverage report generation |

---

## Install (System-Wide)

```bash
cmake --preset dev-release
cmake --build --preset dev-release
sudo cmake --install build/dev-release
```

This installs:
- Binaries to `${CMAKE_INSTALL_BINDIR}` (typically `/usr/local/bin`)
- Libraries to `${CMAKE_INSTALL_LIBDIR}`
- Game assets to `${CMAKE_INSTALL_DATADIR}/openglad`
- CMake config files for downstream projects
