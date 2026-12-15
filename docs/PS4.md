# PS4 port: plan, status and console bring-up

This document is the working hand-off for the PS4 port of Overdrive. It is written so
that the next development session can continue from the middle: what exists, what is
verified, what is not, and how to set the environment up from zero.

Current state: **the PS4 layer compiles, links and stages end-to-end in the GitHub
Actions `ps4-build` pipeline, but everything downstream is still untested on hardware.**
The pipeline (ports → bundle → compile → link → stage) is green on `main` and uploads a
`overdrive-ps4-staging` artifact: `dist/<title>-ps4/eboot.elf` (24 988 808 bytes, x86-64
PIE) plus the full app data tree and a build receipt whose 8203 per-file SHA-256 entries
were all verified against the downloaded artifact. `npm run build:ps4` does the same
locally on a Linux host. The desktop preview of this same tree works — run
`npm run preview`. What has NOT happened yet: running the resulting ELF on a real
jailbroken console. Treat every console-specific claim below as unverified until the
first hardware session.

Verified so far: Open Orbis toolchain + ported libraries + `npm run build:ps4` complete
end-to-end in CI. The compile and link fixes that made this pass are documented in the
matrix and the "Verified build fixes" section below.

## What already works

- **The whole Overdrive application** (`app/`): React UI inside QuickJS, the 3,400+ game
  catalog, 17+ interface languages, i18n, archive passwords metadata, debrid services.
  This code is platform-independent by design and is reused unchanged.
- **The desktop preview** (`ps5-react/native/desktop`): SDL2 window, software renderer
  presenting through OpenGL, libcurl networking, libarchive extraction. This is the
  reference implementation the PS4 host mirrors.
- **The engine build** (`ps5-react/native/ps5/CMakeLists.txt`): embedded-react + the
  software backend + the QuickJS bridge as plain C, compiled identically for PS5, macOS
  preview and now PS4.

## What the PS4 port adds

| Path | State | Notes |
| --- | --- | --- |
| `ps5-react/native/ps4/host_platform.cpp` | Written, untested | Mirrors `native/desktop/host_platform.cpp`: SDL pad/audio/keep-awake, sandbox under `/data/overdrive/sandbox`, mounts probed at `/data`, `/app0`, `/mnt/usb0..7` (no `/proc/self/mounts` on Open Orbis) |
| `ps5-react/native/ps4/rar_worker_process.cpp` | Written, compiles | Open Orbis exposes neither `fork` nor `posix_spawn`, so the rar_worker driver and the UnRAR library run in-process on a thread behind the same `archives::start_rar_worker` stream protocol (in-memory channel replacing the sockets; `worker::io_*` hooks in `native/rar_worker/worker_io.hpp`). UnRAR is linked into the engine binary on PS4 — a documented deviation from the PS5 rule that keeps it a separate program, forced by the console's process model; the staged `notices/` carries the UnRAR license |
| `ps5-react/native/ps4/package_installer.cpp` | Stub | PKG installation stays with the console's HEN tooling; Overdrive on PS4 downloads files only |
| `ps5-react/native/ps4/browser_capture.cpp` | Stub | The PS5 flow asks the ELF loader on port 9021; no PS4 equivalent |
| `ps5-react/native/ps4/CMakeLists.txt` | Verified (builds) | Mirrors the desktop target: same shared sources, `../desktop/host.cpp` as the entry, video optional (`-DPS4_REACT_VIDEO=ON` + `-DFFMPEG_PREFIX=...`). Links bzip2/zstd as transitive libarchive deps and names the output `overdrive-ps4.elf` so the driver finds it |
| `ps5-react/native/ps4/toolchain-openorbis.cmake` | Verified (builds) | Pins compilers/find roots to `$OO_PS4_TOOLCHAIN`; the Open Orbis clang driver carries the PS4 target itself. Final link line also imports the Sce launchpad/audioout infrastructure SDL2 needs (`libScePad.so`, `libSceVideoOut.so`, `libSceAudioOut.so`, `libSceUserService.so`) |
| `ps5-react/tools/build_ps4.py` | Verified (runs) | Reuses `common.py` (`bundle`, `layouts`, `resource_files`, pinned dependencies) exactly like `build_ps5.py`; passes `FETCHCONTENT_SOURCE_DIR_QUICKJS` so the QuickJS sample-stack patch applies and the UnRAR/driver source list for the in-process worker; stages `dist/<title>-ps4/` with app data + `param.sfo` + CA bundle + notices, converts the linked ELF into `eboot.bin` with the toolchain's `create-fself`, and builds a fake PKG with `PkgTool.Core` from a generated gp4 kept beside the staged files (the tool resolves `orig_path` against the project's directory); the receipt carries eboot/PKG hashes |
| `packaging/build-ps4.sh` | Verified (runs) | `npm run build:ps4` wrapper: env checks, then the Python driver |

Deliberately not ported from the PS5 build: the libc runtime `.prx`, all loader payloads
(pkg-installer, relauncher, browser capture, pkg-helper, rar-extract), the
filesystem-helper elevation, and the fake-fPKG assembly. The PS4 homebrew ecosystem
solves these differently; the first hardware session decides how.

## Build environment

Target: Linux x86-64 (WSL2 verified), or macOS for the desktop preview.

1. **Base tools**: `git`, `cmake`, `ninja`, `node` (LTS), `python3` (3.12+), `clang++`.
   `npm run setup` installs the rest for the desktop preview. **Pin clang/lld to 18**
   (CI parity; see the verified fixes section).
2. **Open Orbis toolchain**: clone and install
   [OpenOrbis/OpenOrbis-PS4-Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain),
   then export its root:
   ```sh
   export OO_PS4_TOOLCHAIN=/opt/OpenOrbis-PS4-Toolchain
   ```
3. **Ported libraries** the PS4 host links against: `bash packaging/ps4-ports.sh` builds
   **zlib, xz, bzip2, zstd, mbedTLS, curl (TLS through mbedTLS), SDL2 (bucanero/SDL-PS4)
   and libarchive** from pinned sources into the toolchain tree, where
   `toolchain-openorbis.cmake` finds them. The script is idempotent: it skips itself when a
   stamp matches, so a rebuilt toolchain needs one more run. Re-run it after changing
   `OO_PS4_TOOLCHAIN`. LLVM is not part of the Open Orbis release: install `clang` and
   `lld` separately and keep them on `PATH` (the script and the build check for both).
   mbedTLS stands in for OpenSSL here: no maintained Open Orbis port of OpenSSL exists,
   and the community ports (Apollo and friends) ship curl against mbedTLS; revisit if a
   port appears.
4. **Sanity check**: `npm run preview` must work before any PS4 build — it compiles the
   same shared sources the PS4 target uses.
5. **Checks that need no toolchain**: before the first compile, plain Node runs the
   application's tests and the engine's runtime scripts:
   ```sh
   node --test app/i18n/locales.test.mjs app/game/sources.test.mjs app/state/*.test.mjs
   cd ps5-react && npm install
   python3 -c "import sys; sys.path.insert(0, 'tools');
     from common import dependency; print(dependency('embeddedReact'))"
   PS5_REACT_ER=$PWD/.deps/embeddedReact \
     node --test tools/tailwind/*.test.mjs runtime/js/motion/*.test.mjs \
          runtime/js/focus/*.test.mjs runtime/js/*.test.mjs
   ```
   The embedded-react checkout stays in `ps5-react/.deps/`; its QuickJS bridge needs
   `npm ci` once inside `bridges/quickjs/js` (the tailwind plugin test resolves Babel
   there). The remaining `npm test` suites (resources, archives, network, images, text,
   video, passthrough, browser capture) build the desktop host first, so they wait for
   clang and the libraries of step 1.

## Building

```sh
export OO_PS4_TOOLCHAIN=/opt/OpenOrbis-PS4-Toolchain
npm run build:ps4
```

Outputs:

- `dist/<title>-ps4/eboot.elf` — the native host (the `overdrive-ps4` CMake target)
- `dist/<title>-ps4/` — the app data as it would sit beside the executable:
  `data/`, `i18n/`, fonts, `sce_sys/` artwork
- `dist/<title>-ps4.receipt.json` — hashes of the bundle and every staged file

The title ID comes from `app/app.json` (PS5's `PPSA99058`) unless `--title-id` overrides
it. For a real PS4 install, choose an ID from the homebrew range in use by the target
HEN/PKG tooling during the first hardware session.

## Console bring-up checklist

For the session with physical hardware. Record everything: klog, serial output where
available, photos of failures, the app's files under `/data/overdrive`.

1. **Prepare the console**: jailbroken PS4, HEN active, enough free space; note the exact
   firmware version and the HEN/loader in use.
2. **Get the ELF over**: `eboot.elf` plus the data tree. Options to evaluate in order:
   the toolchain's own remote loader (`ps4-payload-host`/`ps4-elf-loader` via
   `ps4-payload-recover`), packaging as fPKG with the community tooling, or running from
   a USB drive if the loader supports it.
3. **First boot expectations**:
   - The app is not signed: Open Orbis homebrew runs only under HEN.
   - If the screen stays black, the renderer did not present — see Known risks, risk 1.
   - The first log line (`[PS4 overdrive] host: ps4, sandbox: ...` shape) proves the
     host reached `main`.
4. **Functional pass** (in order, stop and record on the first hard failure):
   - UI renders at 1080p60, page transitions animate
   - Controller: D-pad focus, ✕ select, ◯ back, L1/R1 sections
   - Catalog loads from the bundled `data/` (no network needed yet)
   - Network: catalog update from the feed (curl/TLS through the port)
   - Download a small file to `/data/overdrive/sandbox`
   - Download to a USB drive (`/mnt/usb0`)
   - Extract a ZIP through libarchive
   - Debrid services: config screen renders; keys persist
5. **Record**: `device_info` output, free memory, frame stats overlay
   (the framework prints per-frame js/layout/raster splits), and every `[notify]` line.

## Known risks

Ordered by expected severity:

1. **GL presentation.** `../desktop/host.cpp` asks SDL for an OpenGL 4.1 Core context and
   presents through `gl_presenter.cpp`. The PS4 SDL2 port may not provide a GL context.
   Fallback plan: present the software framebuffer with `SDL_GetWindowSurface` +
   `SDL_BlitSurface` (or `SDL_UpdateWindowSurface`) and drop the upscale pass —
   the upstream PS5 build proves the software renderer works without GPU blits.
2. **libc surface gaps**: `getrusage`, locale handling and `statvfs`
   fields differ; the host degrades gracefully (fields stay empty or -1) but verify.
3. **Networking**: the curl port must route through the console's socket stack with a
   usable CA store; the PS5 build bundles Mozilla roots (`certs/cacert.pem`) — do the
   same on PS4 if the port lacks a system store.
4. **Memory**: no PS5 flexible/direct memory split; the engine's heap accounting
   (`native/shared/js_heap.cpp`) uses whatever the process reports. A 3,400-entry catalog
   parse is the heaviest single operation — watch QuickJS heap pressure.
5. **Threading**: render workers (`ERUI_RENDER_WORKERS=8` in `native/ps5/CMakeLists.txt`)
   assume free thread creation; reduce if the console's scheduler misbehaves.

## Repository layout (what differs from upstream Overdrive)

```
app/                     unchanged (the Overdrive application)
covers/, docs/, tools/   unchanged (catalog tooling, importers, password metadata)
packaging/
  build.sh, ...          unchanged (the PS5 pipeline, still the reference)
  build-ps4.sh           NEW: PS4 staging build wrapper
ps5-react/
  native/desktop/        unchanged (reference host)
  native/ps5/            unchanged (engine + PS5-specific layer)
  native/ps4/            NEW: the PS4 host (see its README.md)
  tools/build_ps4.py     NEW: the PS4 build driver
docs/PS4.md              this file
```
