# Directional shadow-map cascade fitting

The directional shadow-map path keeps Xash's two-square atlas and weighted 5x5 PCF,
but its cascade calculation follows the PSSM approach used by PrimeXT more closely.

## What changed

- Split selection is based on positive camera-forward depth, not radial distance from
  the camera. Objects at the same view depth therefore use the same cascade regardless
  of their horizontal offset.
- The split distance blends logarithmic and uniform distributions. The
  `r_shadowmap_split_weight` cvar controls this blend: 0 is uniform, 1 is logarithmic.
  The default is 0.9, matching PrimeXT's default weighting.
- Each cascade is fitted to the eight corners of its camera-frustum slice in light
  space. The near cascade covers the near slice; the far cascade covers the far slice.
- Their frusta overlap across the blend band, preserving Xash's smooth near/far
  transition.
- Each fitted projection is snapped to its own texel grid to retain the existing
  protection against shadow shimmer.

The PSSM split-distribution and per-slice fitting techniques are adapted from
PrimeXT's GPL-3.0-or-later implementation by Uncle Mike, particularly
`client/render/gl_rmain.cpp` and `client/render/gl_shadows.cpp`.
The Xash implementation is adapted to the existing two-tile atlas and renderer
interfaces; it does not copy PrimeXT's four-map allocation or its C++ draw-list
implementation verbatim.

## Current limitations

- The atlas still contains two cascades, not PrimeXT's four.
- Opaque brush entities, Studio models, and Alias models can cast into both cascades.
  Static BSP world geometry remains a non-caster.
- Visible BSP world polygons and opaque brush, Studio, and Alias entity surfaces
  receive the resulting shadows.
- Entity receivers use a camera-depth prepass and a shadow-only overlay pass. This
  keeps the nearest visible model surface from being darkened by hidden triangles.
- Light-space depth range remains conservative rather than being cropped from exact
  caster bounds. This avoids excluding off-screen entity casters.
- Omnidirectional point-light and projected spotlight shadow maps remain separate,
  unimplemented features.

## Controls

```cfg
r_shadowmap 1
r_shadowmap_size 2048
r_shadowmap_distance 1536
r_shadowmap_split_weight 0.9
r_shadowmap_strength 0.55
r_shadowmap_bias 0.0012
r_shadowmap_softness 1.5
```
