# Procedural first-person weapon heat field

Xash3D draws a procedural emissive field over the local first-person viewmodel.
The field is anchored to studio attachment 0 (the muzzle-flash attachment) and
travels backwards along the viewmodel's forward axis, toward the receiver and
hands. It is independent of the model's texture UVs, so no per-texture TGA
masks or painted heatmaps are required.

## Visual behavior

- At low heat, a short region around the muzzle begins to glow.
- As heat rises, the emissive region propagates toward the receiver.
- The maximum propagation stops before the rear of the viewmodel; a configurable
  smooth axial falloff prevents the glow from spilling onto the arms.
- A radial falloff around the muzzle-to-receiver axis keeps the effect localized
  to the weapon instead of tinting the full viewmodel.
- The color progresses from deep red through orange and yellow to near-white.
- Opacity is zero at the weapon's restart threshold and increases continuously
  toward maximum heat.

The SDK continues to pass normalized heat and restart threshold through the
existing `0x4854` viewmodel state contract.

## Renderer controls

- `r_viewmodel_heat 0|1` disables or enables the effect.
- `r_viewmodel_heat_range` controls the maximum fraction of the muzzle-to-model
  depth reached at full heat (default `0.82`).
- `r_viewmodel_heat_radius` scales the barrel cross-section radius measured
  from posed geometry near the muzzle (default `1.35`).
- `r_viewmodel_heat_softness` controls the end fade width as a fraction of the
  viewmodel depth (default `0.12`).

## Rendering paths

When GL2Shim is active, a dedicated GLSL vertex/fragment variant interpolates
the posed viewmodel position and evaluates the heat field per fragment. This
keeps the propagation boundary smooth even on low-poly models.

Without GL2Shim, the studio renderer evaluates the same field at its posed
vertices and relies on normal smooth color interpolation as a compatibility
fallback. The original diffuse texture and lighting pass remain untouched; masked studio materials retain their alpha cutouts during the heat pass;
the heat pass uses a white texture and additive blending. Third-person/world
weapon models are excluded.

The model's attachment 0 is used as the muzzle origin when it exists. Models
without attachments fall back to the forward-most point of their studio bounds.
