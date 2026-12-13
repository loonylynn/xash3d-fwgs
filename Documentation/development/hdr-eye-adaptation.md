# HDR and automatic eye adaptation

> HDR is currently disabled by default and is not exposed in the user-facing post-processing menu while its lighting and exposure calibration remain experimental. Set `gl_hdr 1` manually to opt into testing it.

The renderer can render the 3D scene into an RGBA16F floating-point target,
reduce weighted log luminance on the GPU to a 1x1 average, update a ping-pong
1x1 exposure history, and tone-map the result to the existing RGBA8 screen
target using PrimeXT's MGS5 curve. Exposure uses PrimeXT's EV100 calculation
and separate adaptation speeds when moving into darker and brighter scenes.
The pipeline performs no CPU pixel readback.

## Controls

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
Adaptation rates are interpolation speeds, not frame-rate-independent
durations.

HDR requires floating-point texture support, framebuffer objects, GLSL and
at least two texture units. If FP16 targets or the GLSL shader path are
unavailable, the renderer falls back to the existing RGBA8 path.

The image is tone-mapped for an ordinary SDR display. This implementation
does not output HDR10 and does not require an HDR monitor. Bloom remains
downstream of tone mapping and therefore operates in LDR; HDR-range bloom is
not included in this first iteration.

## Implementation notes

The pipeline uses a GPU luminance-reduction chain and ping-pong exposure
history textures. Cubemap, overview and client-only render passes are
excluded from exposure updates. The HDR resolve is performed once after the
completed 3D scene and before the remaining LDR post-effects.

The post-processing compositor can combine bloom and temporal history into
one full-screen pass when the GL2 shim is available. Its existing sequential
fallback remains available through `r_postfx_combine 0`.

## Validation

The source feature branch completed its 32-bit engine build. In-game validation is
still required for FP16 framebuffer completeness, shader compilation on the
target driver, exposure direction and transition rates, single tone-map
application, and RGBA8 fallback behavior.
