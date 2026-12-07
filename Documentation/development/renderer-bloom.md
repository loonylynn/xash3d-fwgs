# Renderer bloom

The renderer's optional bloom pass is disabled by default (`r_bloom 0`). It uses
two reduced-resolution color targets: one for bright-pixel extraction and one
for horizontal blur. A vertical blur returns to the first target, which is then
added to the completed scene. The blur is a five-tap separable kernel; this
keeps the cost bounded and avoids a full-resolution blur.

## Controls

- `r_bloom`: enable or disable the effect (default `0`).
- `r_bloom_threshold`: per-channel extraction threshold (default `0.78`).
- `r_bloom_intensity`: additive glow strength (default `0.20`).
- `r_bloom_resolution`: controls the reduced target height (default `320`, with
  the actual target height set to 75% of this value and clamped to the screen).
- `r_bloom_radius`: blur radius in reduced-resolution pixels (default `1.5`).

## Third-party attribution

The render-target workflow, downsampled bloom image, separable two-axis blur,
and additive composition are adapted from DarkPlaces Engine's
`R_Bloom_MakeTexture()` and `R_BlendView()` in `gl_rmain.c`:

<https://github.com/DarkPlacesEngine/DarkPlaces/blob/master/gl_rmain.c>

The upstream file carries the notice `Copyright (C) 1996-1997 Id Software, Inc.`
and permits distribution under the GNU General Public License version 2 or,
at the option of the recipient, any later version. This Xash adaptation retains
that attribution and is distributed as part of the engine under its applicable
GPL-3.0-or-later terms. The Xash implementation uses the existing Xash FBO
manager and GL2 shim rather than importing the DarkPlaces renderer framework.
