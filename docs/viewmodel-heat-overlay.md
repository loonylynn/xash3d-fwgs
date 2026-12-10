# Procedural first-person weapon heat field

Xash3D draws a procedural emissive field over the local first-person viewmodel.
The field is anchored to studio attachment 0 (the muzzle-flash attachment) and
travels backwards along the viewmodel's forward axis, toward the receiver and
hands. It is independent of the model's texture UVs, so no per-texture TGA
masks or painted heatmaps are required.

## Visual behavior

- The glow has a small onset delay: an isolated first shot does not immediately
  illuminate the weapon. Once accumulated heat passes the initial threshold,
  a faint glow appears around the muzzle.
- Brightness and propagation increase together as heat accumulates. The hot
  region spreads from the muzzle toward the receiver and hands.
- The effect reaches its maximum brightness and spread at the weapon's
  overheat cap, exactly when firing is locked.
- When firing stops, the glow remains as an afterglow and fades as the SDK's
  heat value cools toward zero. With the current MP5 profile (20 heat units
  cooled per second from a cap of 100), a fully heated weapon cools over about
  five seconds.
- A radial falloff keeps the effect localized to the weapon, while a smooth
  axial falloff prevents it from spilling onto the arms.
- The color progresses from deep red through orange and yellow to near-white
  as the weapon approaches overheat.

The renderer follows accumulated heat, not the firing-restart threshold. The
restart threshold controls when shooting can resume; it does not prematurely
turn off the thermal afterglow.

The SDK passes normalized heat through the existing `0x4854` viewmodel state
contract.

## Renderer controls

- `r_viewmodel_heat 0|1` disables or enables the effect.
- `r_viewmodel_heat_range` controls the maximum fraction of the muzzle-to-model
  depth reached at full heat (default `0.82`).
- `r_viewmodel_heat_radius` scales the barrel cross-section radius measured
  from posed geometry near the muzzle (default `1.35`).
- `r_viewmodel_heat_softness` controls the end fade width as a fraction of the
  viewmodel depth (default `0.12`).

## Rendering paths and diagnostics

The production/default path uses the CPU gradient fallback. It evaluates the
same procedural field at posed vertices and relies on smooth vertex-color
interpolation. This is the path currently confirmed to render correctly on
the tested GL2Shim/Mesa setup.

The optional GL2 shader path evaluates the field per fragment. It remains
under investigation and is not selected by default.

- `r_viewmodel_heat_debug 1`: solid red CPU diagnostic.
- `r_viewmodel_heat_debug 2`: real heat field through the CPU gradient fallback.
- `r_viewmodel_heat_debug 3`: solid diagnostic through the GL2 shader, isolating
  shader submission from heat-field coordinates and interpolation.
- `r_viewmodel_heat_debug 4`: real heat field through the GL2 shader.

The shader diagnostic modes suppress the CPU fallback if GL2 shader setup
fails, so they cannot silently appear successful by drawing the fallback.
The renderer prints which path was selected.

The original diffuse texture and lighting pass remain untouched; masked studio
materials retain their alpha cutouts in the normal rendering path. Third-person
and world weapon models are excluded.

The model's attachment 0 is used as the muzzle origin when it exists. Models
without attachments fall back to the forward-most point of their studio bounds.
