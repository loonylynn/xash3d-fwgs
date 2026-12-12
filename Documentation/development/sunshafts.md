# Depth-masked sunshafts

The optional sunshafts pass adds directional light scattering around the visible
sun. It is composited after the 3D scene has resolved and before bloom, temporal
feedback and film grain.

## Implementation

- The sun position is projected into screen space from the view direction and
  the configured directional-light vector.
- The completed screen image is copied to a full-resolution source texture.
- Scene depth is copied into a depth texture. With MSAA enabled, the depth
  buffer is resolved separately into a single-sample depth-only framebuffer.
- A low-resolution radial shader samples 24 positions from each fragment toward
  the sun. Samples contribute only when the scene depth indicates sky and the
  sampled scene luminance exceeds the configured threshold.
- The resulting shaft image is additively composited onto the scene.

The shader runs through the GL2 shim. The effect skips cubemap, overview and
client-only rendering passes. It requires framebuffer blits, depth textures and
at least two texture units. Static GL builds leave this effect disabled.

## Controls

```cfg
r_sunshafts 1
r_sunshafts_strength 0.35
r_sunshafts_density 0.85
r_sunshafts_threshold 0.35
r_sunshafts_resolution 192
```

The sun direction reuses `r_shadowmap_sun_x/y/z`, so the shafts and directional
shadow-map light remain aligned. The shaft pass is independent of whether
`r_shadowmap` is enabled.

The reduced-resolution target height controls the cost of the radial pass.
Lower values are faster and softer; increasing the value retains finer detail
at additional GPU cost.
