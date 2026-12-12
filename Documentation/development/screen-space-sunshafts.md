# Screen-space sun shafts

The renderer can optionally add screen-space sun shafts (godrays) after the completed 3D view and before bloom.

The implementation uses two reduced-resolution passes:

1. A bright-pixel mask weighted by the scene depth buffer. Distant bright geometry and sky contribute; nearer geometry suppresses the mask.
2. A 32-tap radial accumulation toward the projected sun direction.

The radial result is additively composited over the completed scene. The depth buffer is copied or resolved into a sampleable depth texture; multisampled scenes retain MSAA when framebuffer depth blitting is available.

## Console variables

| Variable | Default | Purpose |
| --- | ---: | --- |
| `r_sunshafts` | `0` | Enable the effect. Disabled by default. |
| `r_sunshafts_intensity` | `0.35` | Additive strength, from 0 to 1. |
| `r_sunshafts_threshold` | `0.68` | Minimum scene luminance contributing to the mask. |
| `r_sunshafts_depth` | `0.985` | Raw depth-buffer cutoff. Higher values restrict the mask to farther surfaces. |
| `r_sunshafts_resolution` | `192` | Reduced-resolution target height, clamped to 64–512 pixels. |

The sun direction uses the renderer's `r_shadowmap_sun_x`, `r_shadowmap_sun_y`, and `r_shadowmap_sun_z` settings. The incoming light direction is reversed to project the sun source into screen space. The source may remain off-screen by up to four viewport extents, allowing shafts to enter from above or from the sides instead of disappearing as soon as the source leaves the image. At these angles the radial rays approach a parallel screen-space approximation.

This is a screen-space scattering approximation, not volumetric lighting. As with other screen-space effects, off-screen occluders and geometry hidden from the depth buffer cannot contribute correctly.

## Implementation notes

The passes reuse FWGS render-target allocation, the GL2 shader shim and the existing additive composite helper. The approach is informed by PrimeXT's `genshafts_fp.glsl` and `drawshafts_fp.glsl`, but is integrated as a separate FWGS renderer feature.
