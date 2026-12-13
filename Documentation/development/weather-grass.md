# Weather and grass rendering

This feature adapts the rain/snow simulation and automatic BSP-surface grass
systems found in XashXT-FWGS and PrimeXT to the Xash3D FWGS C renderer.

## Upstream references and attribution

The weather simulation is adapted from:

- XashXT-FWGS: `client/render/r_weather.cpp`
- PrimeXT: `client/render/r_weather.cpp`
- PrimeXT map entities: `server/entities/env_rain.cpp` and
  `server/entities/env_rainmodify.cpp`

The original rain/snow work is credited in the source to BUzer (2004) and
Uncle Mike (2011).

The grass surface sampling and automatic placement approach is adapted from:

- XashXT-FWGS: `client/render/r_grass.cpp`
- PrimeXT: `client/render/gl_grass.cpp`

The original grass work is credited in the source to Uncle Mike and
SNMetamorph. The renderer adaptations retain GPLv3-or-later licensing and
upstream attribution in their source notices.

The map entity message bridge in the Half-Life SDK is new integration code;
it transfers map settings to the renderer's `r_weather_*` controls.

## 3D skybox camera

The SDK provides an `env_sky` point entity. Its renderer pass uses the
camera origin, angles, optional field of view, and scale to draw a remote BSP
view behind the normal player view. The SDK unions the player and camera PVS
so entities in the remote sky area can be transmitted to the client. Use one
active camera per map.

- `fov`: optional horizontal field of view; 0 keeps the player's view FOV.
- `scale`: skybox scale; defaults to 16.
- `angles`: camera angle offset.
- Spawnflag 1: start off. A target can turn the camera on or off.

Renderer control: `r_allow_3dsky 1` enables the feature; set it to 0 to
fall back to the ordinary 2D skybox.

## Weather

The renderer maintains camera-relative rain and snow particles. New particles
are emitted around the view, traced down through the world to determine a
collision height, moved by wind and random drift, then rendered as depth-tested
transparent quads. Rain and snow use separate generated particle textures.

Map entities:

- `env_rain`: establishes the map's initial weather type, emission rate,
  radius, spawn height, wind and random drift.
- `env_rainmodify`: applies a new weather configuration when triggered.
  Its `m_flTime` key interpolates the transition.

The server transmits the state using the `EnvWeather` user message. The client
updates renderer cvars and interpolates timed changes.

Console controls:

```cfg
r_weather 0                 // 0 off, 1 rain, 2 snow
r_weather_density 800       // particles emitted per second
r_weather_distance 1000     // horizontal simulation radius
r_weather_height 1024       // particle spawn height above the view
r_weather_wind_x 0
r_weather_wind_y 0
r_weather_random_x 12
r_weather_random_y 12
```

The particle pool is capped at 4096 particles. The current port uses collision
height to stop particles at world and brush surfaces. It does not yet create
the upstream water-impact ring effect.

## Grass

Grass is generated from upward-facing world BSP surfaces and stored as a
bounded list of static clumps. Each clump is made from two crossed alpha-tested
billboards, is lit from the surface light sample, fades with camera distance,
and sways using a low-frequency wind animation. Instances are batched by
texture during rendering; the implementation does not create one entity per
blade.

Grass material mapping is read from:

`gfx/grass/grassinfo.txt`

Each non-comment line has this format:

```text
BSP_TEXTURE_NAME  grass_texture_path  density  minimum_scale  maximum_scale  seed
```

Example:

```text
# Texture names must match the names stored in the BSP.
# Use - for the built-in blade texture.
GRASS01  -  3.5  0.65  1.45  5
GRASS02  -  3.0  0.60  1.35  8
```

A missing or unavailable custom grass texture falls back to a generated blade
texture. For quick setup, BSP texture names containing `grass` also use the
built-in blade texture when no exact mapping exists. This name-based fallback
is only a convenience; explicit mappings are preferred.

Console controls:

```cfg
r_grass 1
r_grass_density 1
r_grass_distance 1400
r_grass_wind 0.8
```

Grass generation is capped at 8192 clumps per map. Only upward-facing,
non-sky, non-warp, non-transparent, lightmapped world surfaces are considered.

## HDR and automatic exposure

The renderer can render the 3D scene into an RGBA16F floating-point target,
reduce weighted log luminance on the GPU to a 1x1 average, update a ping-pong
1x1 exposure history, and tone-map the result to the existing RGBA8 screen
target using PrimeXT's MGS5 curve. The exposure update uses PrimeXT's EV100
calculation and separate adaptation speeds when moving into darker and
brighter scenes. It performs no CPU pixel readback.

Controls:

```cfg
gl_hdr 1
r_hdr_adaptation 1
r_hdr_key 1
r_hdr_exposure_bias 1
r_hdr_exposure_min 0.01
r_hdr_exposure_max 1.0
r_hdr_adapt_dark 0.6
r_hdr_adapt_bright 1.6
```

`r_hdr_key` is a calibration multiplier; its default of 1 preserves PrimeXT's
EV100 calibration. `r_hdr_exposure_bias` is a manual exposure multiplier.
The adaptation rates are interpolation speeds, not frame-rate-independent
durations. HDR is automatically disabled and the renderer returns to RGBA8
when FP16 targets or the GLSL shader path are unavailable.

The current bloom implementation remains downstream of tone mapping and
therefore operates on the LDR screen image. This initial port does not yet
implement HDR-range bloom. The final image is tone-mapped for an ordinary
SDR display; it does not output HDR10 or require an HDR monitor.

### Comparison with Source

PrimeXT's luminance mip-chain and GPU exposure history are a good fit for
Xash3D's existing post-processing render-target pipeline. Source's HDR system
uses a more elaborate luminance histogram with asynchronous occlusion queries
and per-level exposure controls; that is a stronger metering/design system,
but porting its query lifecycle would add complexity and potential stalls to
our current renderer. This implementation keeps PrimeXT's GPU-only approach
and exposes practical calibration and exposure-limit controls.

HDR algorithm references:

- PrimeXT: `generate_luminance_fp.glsl`, `downscale_luminance_fp.glsl`,
  `generate_exposure_fp.glsl`, and `tonemap_fp.glsl`.
- Valve: [SIGGRAPH 2006, Shading in Valve's Source Engine](https://steamcdn-a.akamaihd.net/apps/valve/2006/SIGGRAPH06_Course_ShadingInValvesSourceEngine.pdf).

## Current scope and limitations

- Rain/snow and grass are rendered in normal world and `env_sky` views; they
  are not drawn in cubemap captures, overview renders or client-only views.
- The current grass implementation uses crossed billboards and simple sampled
  surface lighting; it does not import PrimeXT's material system, GLSL shader
  collection or VBO framework.
- Grass coverage depends on surface texture names and the map's
  `grassinfo.txt` configuration.
- The renderer-side source is not yet validated by a local 32-bit build or
  in-game test. Do not merge until both weather and grass have been built and
  visually checked.
