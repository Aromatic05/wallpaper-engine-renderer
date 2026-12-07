# wallpaper-engine-renderer

`wallpaper-engine-renderer` is a session-oriented wallpaper runtime that is being
refactored from a scene-centric renderer into:

```text
WallpaperSession -> ContentBackend -> Output
```

Current status:

- `WallpaperSession` is the top-level API surface.
- `scene` is one backend, not the architectural center.
- `render` is responsible for how frames are drawn.
- `output` is responsible for where frames are presented.
- `host` provides platform capabilities to the runtime and backends.
- current architecture notes live in [`wpdoc/runtime-architecture.md`](./wpdoc/runtime-architecture.md).

The existing scene pipeline is still used internally through a scene backend
engine shim while the runtime contracts are being lifted to the top level.

Validation commands:

```bash
cmake -S . -B build-check -DBUILD_TESTING=ON
cmake --build build-check -j2
ctest --test-dir build-check --output-on-failure
cmake --build build-check -j2 --target sceneviewer
```

## Feature compatibility

### Scene renderer

- [x] Layer
  - [x] Image / Solid
  - [x] Composition / Fullscreen
  - [x] Text (FreeType layout, 300 DPI point scaling)
- [x] Effect & Post-Processing
  - [x] Basic effects & custom shaders (`#include`, combos, `_rt_*` targets)
  - [x] Mouse position with delay
  - [x] Parallax & Depth Parallax
  - [x] ColorBlendMode & blend modes
  - [x] Global bloom & MSAA
  - [x] PBR light & directional shadow cascades (`#require LightingV1`, 3-cascade `_rt_shadowAtlas` depth-compare passes & `castshadow`)
  - [x] Spotlight cookies (`_alias_lightCookie` dynamic resolution & projected cone attenuation)
- [x] Camera
  - [x] Zoom
  - [x] Shake
  - [x] 3D Model Camera Path
- [x] Audio
  - [x] Loop / Random / Queue playback
  - [x] Audio visualization (64-bin stereo FFT spectrum)
  - [x] 3D Spatial audio (`spatialization`: equal-power stereo panning & distance attenuation)
- [x] Particle System
  - [x] Renderers (Sprite, Rope, Spritetrail; `ropetrail` currently maps to `spritetrail`)
  - [x] Emitters (3/3: Box, Sphere, Layer Image `layerimage`, Warmup)
  - [x] Initializers (16/16: all official initializers incl. HSV color random, Color list, Position offset random, Position between CPs, Inherit CP velocity, Remap initial value, Inherit value from event)
  - [x] Operators (24/24: all official operators incl. Boids, Cap velocity, Maintain distance to/between CPs, Reduce movement near CP, Remap value, Inherit value from event, Vortex v2, Collision plane/sphere/bounds/quad/model)
  - [x] Control Points & Mouse Follow
  - [x] Children emitters
  - [x] Audio Response
- [x] Puppet & 3D
  - [x] 3D Models (`.mdl`)
  - [x] Mesh & Skeleton (`MDLS` / `MDLB`)
  - [x] Skeletal Animation & `ended` callbacks (`MDLA`)
  - [x] Attachments (`MDAT`)
  - [x] Mesh masks & bone opacity
  - [x] Shape / Morph Animations (`MDLA6`)
  - [x] Scripted click & cursor interactions
  - [x] Interactive puppet warps & translation springs (pointer-drag elastic pull, `maxdistance` clamp, spring rebound)
  - [x] Bone physics simulation (`MDLS` `simulation_json` spring/rigid rotational & translational solvers, gravity, angle/torque limits)
- [x] SceneScript (QuickJS: `engine`, `thisScene`, `thisLayer`, `shared`, `localStorage`, `WEMath`/`WEColor`/`WEVector`, `Mat3`/`Mat4`, MPRIS incl. `mediaStatusChanged`, audio buffers)
  - [x] `mediaTimelineChanged` (`position` / `duration`)
  - [x] `IModelData` (`createModelData` / `destroyModelData`) & `IVideoTexture` (`getVideoTexture()`)
- [x] User Properties (live in-place updates)

### Video renderer

- [x] GStreamer hardware-accelerated DMA-BUF zero-copy (`vapostproc` `DMA_DRM`)
- [x] GStreamer `< 1.24.3` compatibility export (`VAMemory` BGRA + `vaExportSurfaceHandle`)
- [x] Shared-memory (SHM) fallback
- [x] Volume, mute, playback speed, and looping

### Web renderer (CEF)

- [x] Off-screen rendering (OSR) via DMA-BUF shared texture (Linux `x86_64`)
- [x] `wallpaperPropertyListener` (`applyUserProperties`, `applyGeneralProperties`, `setPaused`, including late listener assignment replay)
- [x] `wallpaperRegisterAudioListener` (64-bin stereo spectrum)
- [x] `wallpaperRegisterMedia*Listener` (MPRIS status, properties, playback, and thumbnail colors)
- [x] Pointer/keyboard input forwarding, pause/resume, and volume
- [x] WebGL `mediump`/`lowp` → `highp` shader precision promotion on narrow GLES contexts & CEF 156+ AMD DCC guard
- [x] `userDirectoryFilesAddedOrChanged` / `userDirectoryFilesRemoved` (with directory property scan & late-listener replay)
- [x] Automatic CPU `OnPaint` / SHM fallback when GPU lacks DRM modifier support or DMA-BUF publish fails
