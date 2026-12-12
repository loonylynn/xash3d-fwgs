# PrimeXT sunshafts / godrays

This renderer feature adapts PrimeXT's original sunshafts pipeline to Xash3D's
framebuffer targets and GL2 shim. The shader algorithms are based on these
PrimeXT files at commit
`2f0f1ad7c16d72ed2814c5bb0e78ef73ff817821`:

- `genshafts_fp.glsl`: depth-linearized luminance/sky mask.
- `gaussblur_fp.glsl`: separable Gaussian blur.
- `drawshafts_fp.glsl`: 32-sample radial gather and soft-light composition.

## Attribution and license

Copyright (C) 2014 Uncle Mike.

The adapted shader code is derived from the three PrimeXT shader files above
and is distributed under the GNU General Public License, version 3 or (at your
option) any later version. Their original copyright and GPL terms are retained
in the shader source notice in `ref/gl/gl2_shim/fragment.glsl.inc`.

The renderer-side integration is adapted for Xash3D: PrimeXT's shader uniforms
are provided by the GL2 shim, and its render sequence is scheduled through
Xash3D's render-target and scene-depth infrastructure.

Upstream sources:

- [PrimeXT genshafts shader](https://github.com/SNMetamorph/PrimeXT/blob/2f0f1ad7c16d72ed2814c5bb0e78ef73ff817821/game_dir/glsl/postfx/genshafts_fp.glsl)
- [PrimeXT Gaussian blur shader](https://github.com/SNMetamorph/PrimeXT/blob/2f0f1ad7c16d72ed2814c5bb0e78ef73ff817821/game_dir/glsl/postfx/gaussblur_fp.glsl)
- [PrimeXT radial draw shader](https://github.com/SNMetamorph/PrimeXT/blob/2f0f1ad7c16d72ed2814c5bb0e78ef73ff817821/game_dir/glsl/postfx/drawshafts_fp.glsl)
- [PrimeXT post-processing integration](https://github.com/SNMetamorph/PrimeXT/blob/2f0f1ad7c16d72ed2814c5bb0e78ef73ff817821/client/render/gl_postprocess.cpp)

## Render sequence

1. Resolve the finished scene and retain a full-resolution colour copy.
2. Copy the scene depth into a single-sample depth texture. With MSAA, depth
   is blitted separately from the multisample scene target.
3. Generate PrimeXT's mask using linearized scene depth and BT.709 luminance.
4. Apply PrimeXT's horizontal and vertical Gaussian blur passes at reduced
   resolution.
5. Run PrimeXT's 32-sample radial gather and soft-light composition at full
   resolution, using the original scene copy and the blurred mask.

The blur uses the upstream kernel weights and preserves its approximate
per-texel radius as the reduced target size changes. The strength cvar blends
the completed PrimeXT result with the original scene; strength 1 uses the
unmodified upstream composition.

## Controls

```cfg
r_sunshafts 1
r_sunshafts_strength 0.35
r_sunshafts_resolution 192
```

The sun position is projected from `r_shadowmap_sun_x/y/z`. Those cvars
describe the light's travel direction, so the sunshafts source is the opposite
direction. The effect does not depend on `r_shadowmap` being enabled.

The current Xash3D renderer interface provides that shared direction but does
not expose a PrimeXT-equivalent directional sun diffuse colour to this pass.
The port therefore starts with a restrained warm daylight tint; the strength
control adjusts the contribution of the completed effect.

`r_sunshafts_resolution` controls the reduced-resolution mask height; its
width preserves the screen aspect ratio. Lower values reduce GPU cost and
soften the mask. The effect requires framebuffer objects, framebuffer blits,
depth textures and at least two texture units. It runs through the non-static
GL2 shim path and skips cubemap, overview and client-only passes.
