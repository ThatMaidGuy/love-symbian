# LÖVE 11.4 for Symbian^3

A native Symbian^3 / Belle port of [LÖVE 11.4](https://love2d.org) ("Mysterious
Mysteries") targeting the Nokia C6-01 and similar ARMv5 / VideoCore III phones
with OpenGL ES 2.0.  The branch is based on the upstream `11.4` tag; all
Symbian-specific code lives in `platform/symbian/` and in a small set of
`#ifdef LOVE_SYMBIAN` changes in the LÖVE core.

> Русская версия этого документа: [SYMBIAN.ru.md](SYMBIAN.ru.md).

## Status

Tested on a **Nokia C6-01** (Symbian^3, ARM11, 640×360, Broadcom VideoCore III,
OpenGL ES 2.0): the bundled demo and its Lua self-test run with all checks
passing for graphics, fonts, images, video, physics, threads, system, audio
playback and audio effects.

| Area | Status |
| --- | --- |
| `love.audio` / `love.sound` | WAV (Wuff), OGG Vorbis, FLAC (dr_flac), MP3 (dr_mp3 via an mpg123-compatible shim), tracker music via libmodplug (MOD/S3M/XM/IT and ~25 more formats). Static, stream and queueable sources; gain, pitch, looping, seek/tell, basic 3D attenuation. |
| Audio effects (EFX) | `love.audio.setEffect/getEffect`, `Source:setEffect`, `Source:setFilter` with reverb, chorus, distortion, echo, flanger, ring modulator, compressor, equalizer and lowpass/highpass/bandpass filters, implemented in the software mixer. |
| Microphone capture | Implemented on top of `CMdaAudioInputStream` (`getRecordingDevices`, `RecordingDevice:start/stop/getData`). Included in the demo self-test; hardware verification was still pending when development paused. |
| `love.physics` | Full Box2D. |
| `love.thread` | Real pthreads, mutexes, condition variables, Channels and Lua threads. |
| `love.graphics` | GLES2 renderer, canvases/FBOs, shaders (validated by the driver instead of glslang), FreeType fonts, screenshots. |
| `love.image` | PNG, JPEG, BMP, TGA, HDR, EXR, DDS, PVR, KTX, PKM, ASTC. |
| `love.video` | Theora decoding through libtheora with a YUV shader (video only, same as upstream LÖVE). |
| `love.system` | `getOS()` returns `"Symbian"`; clipboard (in-memory), `vibrate()` via `CHWRMVibra`, `getProcessorCount()` = 1. `openURL()` returns `false`, `getPowerInfo()` returns `unknown`. |
| `love.joystick` | Module is present; reports 0 devices (no joystick backend). |
| `love.window`, `love.event`, `love.keyboard`, `love.mouse`, `love.touch` | Provided by the SDL2 shim; single-touch pointer input is delivered as both mouse and touch events. |

### Known limitations

- **Canvases are RGBA4.** VideoCore III does not advertise
  `GL_OES_rgb8_rgba8` or `GL_ARM_rgba8`, so LÖVE falls back to 16-bit
  `RGBA4444` render targets. `Canvas:newImageData()` handles this format
  correctly (pixels are read as RGBA8 and packed down). Regular textures are
  RGBA8.
- **EFX effects are approximations** of the OpenAL EFX DSP, not bit-exact
  OpenAL Soft output. EAX reverb and the effect types LÖVE 11.4 does not expose
  are not implemented.
- **Fixed 640×360 window.** Resizable/fullscreen modes and high-DPI scaling are
  not implemented; the window matches the C6-01 nHD display.
- **No on-screen keyboard / text input** for `love.textinput`.
- **Clipboard is process-local**, not shared with other Symbian applications.
- **`love.system.vibrate`** needs the phone's active profile to have vibration
  enabled; if profiles are inaccessible (e.g. no SIM) or vibration is off,
  Symbian returns `KErrAccessDenied` and the port logs an error without
  failing.
- **Signing**: the produced SISX is self-signed; it is not Symbian Signed.

## Repository layout

```
platform/symbian/           Symbian^3 platform layer
  symbian_container.*       Symbian UI application, EGL/GLES2 context, CPeriodic frame pump, logging, input
  symbian_appui.*, symbian_app.*, symbian_document.*
  sdl_symbian_shim.*        Minimal SDL2 API shim (video/GL/events/timer/threads/joystick/system)
  love_symbian_main.cpp     Step-by-step lua_resume() driver for love.boot / love.run
  love_audio_symbian.cpp    OpenAL 1.1 + ALC + EFX shim, software mixer, MDA audio output and capture
  love_mp3_symbian.cpp      Minimal mpg123 API implemented over dr_mp3
  love_system_symbian.cpp   Vibration via CHWRMVibra
  openal/AL/                Minimal OpenAL 1.1 + EFX headers (al.h, alc.h, alext.h, efx.h)
  mp3/, mpg123/             dr_mp3 single-header decoder and mpg123 shim header
  stl_compat/               STLport overlay (emplace_back, data(), initializer_list)
  shims/alloca.h            alloca() shim
  sis/                      SISX package, resources, icon
  demo/                     Demo game and Lua self-test with small media files
thirdparty/                 Vendored third-party sources used by the Symbian build
  freetype/ zlib/ libogg/ libvorbis/ libtheora/ libmodplug/ lua-5.1.5/ SDL2-headers/
Makefile.symbian            GNU make build for the Symbian target
build-symbian-linux.sh      End-to-end build, resource compilation, packaging and signing
```

The LÖVE core changes are limited to:
`src/common/{config.h,Object.*,Variant.cpp,deprecation.cpp,memory.cpp,runtime.cpp,types.cpp}`,
`src/libraries/physfs/physfs_platform_*`, STLport compatibility fixes in
`src/modules/{font,graphics,event,audio/openal,image,thread,window}`,
`src/modules/graphics/opengl/Canvas.cpp` (RGBA4/RGB5A1/RGB565 readback),
`src/modules/video/theora/*` (STLport without `std::function`),
`src/modules/system/System.cpp` (Symbian vibration) and `src/modules/timer/Timer.cpp`.
Run `git diff 11.4..symbian-11.4 -- src/` to inspect them.

## Building

### Prerequisites

The build is a cross-build from Linux x86-64 and needs an existing Symbian
toolchain.  The repository contains all portable third-party sources, but the
Symbian SDK and tools are not redistributed here.

1. **Symbian^3 SDK** (`EPOCROOT`) with ARMv5 headers, libraries and the
   `epoc32/` tree (tested with a Symbian^3 SDK).
2. **GCC 12.1.0 cross-compiler for Symbian**
   (`arm-none-symbianelf-gcc` / `arm-none-symbianelf-g++`), in a directory
   passed as `TC`.
3. **GnuPoc host tools** (`GNU_TOOLS`): `elf2e32`, `rcomp`, `mifconv`, `makesis`,
   `signsis` (and optionally `makekeys`).
4. **A self-signed signing certificate and key** accepted by `signsis`.
   `makesis`/`signsis` from GnuPoc link against `libcrypto.so.1.1`; if that
   library is missing on the host, `build-symbian-linux.sh` automatically
   re-executes itself inside a `distrobox` container (default name
   `SymbianSDK`) when `distrobox` is installed.  Otherwise install the library
   or run the script inside any environment that provides it.
5. `make`, `bash`, and a C/C++ host toolchain for `elf2e32`/`signsis` — all
   C/C++ compilation for the phone is done by the cross-compiler.

No system FreeType/zlib/ogg/vorbis/theora/libmodplug packages are required;
they are compiled from the vendored sources in `thirdparty/`.

### Environment variables

All paths have defaults matching the reference `~/symbian-godot` setup and can
be overridden:

| Variable | Default | Meaning |
| --- | --- | --- |
| `EPOCROOT` | `~/symbian-godot/symbian-sdks/symbian3` | Symbian^3 SDK root (`epoc32/` lives here) |
| `TC` | `~/symbian-godot/gcc-builds/gcc-12.1.0/bin` | Directory with `arm-none-symbianelf-gcc/g++` |
| `GNU_TOOLS` | `~/symbian-godot/arm-gcce-4.6.3/bin` | Directory with `elf2e32`, `rcomp`, `mifconv`, `makesis`, `signsis` |
| `KEYS` | `~/symbian-godot/symbian-keys` | Default directory for `testcert.cer` and `testkey.key` |
| `CERT` | `$KEYS/testcert.cer` | Signing certificate |
| `KEY` | `$KEYS/testkey.key` | Signing private key |
| `OUT` | `build/output` | Where the final `.sisx`/`.sis` are copied |
| `JOBS` | `4` | Parallel `make` jobs |
| `SYMBIAN_DISTROBOX` | `SymbianSDK` | Distrobox container used when `libcrypto.so.1.1` is missing |

### Signing key

The certificate and key are not committed.  Either generate a fresh self-signed
pair, for example with the SDK's `makekeys`:

```bash
mkdir -p ~/symbian-godot/symbian-keys
~/symbian-godot/arm-gcce-4.6.3/bin/makekeys -cert -len 1024 -expdays 3650 \
    ~/symbian-godot/symbian-keys/testkey.key \
    ~/symbian-godot/symbian-keys/testcert.cer
```

or point `CERT`/`KEY` at an existing self-signed key pair that `signsis`
accepts (the reference setup used a PEM self-signed key/cert pair).

The SISX requests the user-grantable capabilities
`LocalServices`, `ReadUserData`, `UserEnvironment`, `WriteUserData` and
`NetworkServices`; `UserEnvironment` is required for microphone capture.

### Build

```bash
./build-symbian-linux.sh
```

The script:

1. runs `make -f Makefile.symbian -j4 all` to produce `build/bin/love.exe.sym`;
2. converts the ELF to a Symbian E32 executable `build/bin/love.exe`
   (UID `0xA0060D08`, soft-float, ARMv5T);
3. compiles the Symbian resources (`love.rsc`, `love_reg.rsc`) and icon;
4. packages `platform/symbian/sis/love.pkg` into `build/bin/love.sis`;
5. signs it with `signsis` into `build/bin/love-symbian.sisx` and copies the
   `.sisx`/`.sis` to `$OUT`.

Outputs:

- `build/bin/love.exe` — E32 executable
- `build/bin/love-symbian.sisx` — signed installable package
- `$OUT/love-symbian.sisx` (default `build/output/love-symbian.sisx`)
- `$OUT/love-symbian.sis` — unsigned package

To rebuild only the C/C++ code after editing LÖVE or `platform/symbian` files:

```bash
make -f Makefile.symbian -j4 all
```

### Running a different game

The package installs the Lua files from `platform/symbian/demo/` into
`C:\Data\Others\Love\` and the app runs with that directory as its working
directory.  Replace the files listed in `platform/symbian/sis/love.pkg` (or add
your own `.lua`/assets there and to the `.pkg`) and rebuild.

## Installing and logs

1. Copy `love-symbian.sisx` to the phone and install it (you may need to allow
   installation of untrusted/self-signed software).
2. Launch **LOVE Symbian**.
3. Logs are written to the application's private directory:
   - `/Private/a0060d08/stdout.txt` — Lua `print` output, `[selftest]` results,
     Lua tracebacks;
   - `/Private/a0060d08/stderr.txt` — C/C++ diagnostics: EGL/GL setup,
     `GL_EXTENSIONS`, audio open status, capture/vibration errors.

When the phone is connected in mass-storage mode the same files are visible
under `<mount>/Private/a0060d08/`.

### Demo / self-test

`love.load()` runs a self-test covering `love.system`, `love.joystick`,
`love.image`, `love.sound`/`love.audio` (WAV/OGG/FLAC/MP3/ModPlug, EFX,
playback, recording), `love.thread`, `love.physics`, `love.graphics`
(canvas/FBO readback, shader compilation) and `love.video`.  It logs
`[selftest] PASS ...` / `FAIL ...` lines to `stdout.txt`.  After that the demo
shows a bouncing Box2D ball, a moving rectangle and a small Theora video in the
corner; tapping the screen changes the background color and plays a chime with
an echo effect.

The microphone test (`audio.recordingDevice`) records 0.4 s at 44.1 kHz mono.
It is the newest subsystem and is included as an experimental check; other
self-tests were confirmed on a Nokia C6-01.

## Architecture notes

- **Entry point / event loop**: the Symbian UI application (`CAknApplication`
  + `CAknDocument` + `CAknAppUi`) creates an EGL window surface (640×360) and
  an OpenGL ES 2 context.  LÖVE's `love.boot`/`love.run` Lua coroutine is
  resumed once per `CPeriodic` tick (16 ms) on the UI thread; every frame
  yields back to the timer callback.  No extra render thread is used.
- **GLES2**: `libGLESv2` is linked directly; core entry points are resolved
  through a function table in `sdl_symbian_shim.cpp` and extensions through
  `eglGetProcAddress`.  Shader compilation skips glslang and is validated by
  the VideoCore driver.  `glBindFramebuffer` maps ES 3.0/desktop
  `GL_DRAW_FRAMEBUFFER`/`GL_READ_FRAMEBUFFER` targets to `GL_FRAMEBUFFER`.
- **SDL2 shim**: implements only the SDL2 API surface LÖVE needs (window, GL
  context/proc lookup, events, timers, threads, mutexes/condvars, joystick
  stubs, clipboard, power stub).  `TPointerEvent` is translated to mouse and
  single-touch events.
- **Lua**: Lua 5.1.5 is embedded instead of LuaJIT; LÖVE's Lua 5.3
  compatibility modules (`utf8`, string pack) are enabled.  STLport from the
  Symbian SDK is used, with small overlays in `platform/symbian/stl_compat/`.
- **Threads**: Symbian `libpthread` provides pthreads/mutexes/condition
  variables.  `Object` reference counting uses `User::LockedInc/Dec` because
  sources can be retained/released from the UI, audio-pool and Lua threads.
- **Audio output**: OpenAL/ALC is implemented as a software mixer on top of
  `CMdaAudioOutputStream` at 44.1 kHz stereo PCM16.  A single 1024-frame buffer
  is kept outstanding with `WriteL()`; the next buffer is submitted from
  `MaoscBufferCopied()`.  EFX effect/filter state is processed in the mixer.
- **Audio input**: `alcCapture*` is emulated with `CMdaAudioInputStream`
  (mono PCM16 at the nearest MDA sample rate, linear resampling to the
  requested rate when needed, 8-second ring buffer, conversion to requested
  channel count/bit depth).
- **Video**: Theora decoding uses libtheora in LÖVE's video worker thread and a
  YUV shader; `OggDemuxer`/`TheoraVideoStream` were adapted for STLport without
  `std::function`.
- **Build flags**: `-msoft-float -mthumb -mapcs -mthumb-interwork -march=armv5t`;
  `FLACDecoder.cpp` is compiled with `-marm` because dr_flac uses inline ARM
  `CLZ` instructions that cannot be encoded in Thumb-1.

## Third-party components

New components vendored for the Symbian port (all licenses permit
redistribution; license texts are kept in the corresponding directories):

| Component | Location | License |
| --- | --- | --- |
| Lua 5.1.5 | `thirdparty/lua-5.1.5/` | MIT |
| libmodplug | `thirdparty/libmodplug/` | Public domain |
| FreeType | `thirdparty/freetype/` | FreeType License / GPLv2 (dual) |
| zlib | `thirdparty/zlib/` | zlib License |
| libogg, libvorbis | `thirdparty/libogg/`, `thirdparty/libvorbis/` | BSD-style |
| libtheora | `thirdparty/libtheora/` | BSD-style |
| SDL2 headers (from SDL2-symbianrevive) | `thirdparty/SDL2-headers/` | zlib License |
| dr_mp3 (in `love_mp3_symbian.cpp`) | `platform/symbian/mp3/` | Public domain / MIT-0 |
| EFX API header (`efx.h`) | `platform/symbian/openal/AL/` | Public domain (Unlicense) |

The rest of LÖVE's bundled libraries (Box2D, PhysFS, lodepng, dr_flac, Wuff,
ddsparse, xxHash, LZ4, etc.) are covered by the upstream `license.txt`.

## License

LÖVE is distributed under the zlib license; see [license.txt](license.txt).
