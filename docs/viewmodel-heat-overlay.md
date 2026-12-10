# First-person weapon heat overlay

Xash3D's studio renderer can draw an optional emissive heat overlay over the
local first-person viewmodel. The base studio material and its lighting pass
remain unchanged; the heat effect is a second pass over the same mesh using
the original model UVs.

## Heat-mask texture convention

For each viewmodel studio texture, an optional 32-bit TGA mask can be placed at:

`materials/<model path without .mdl>/<studio texture name>_heat.tga`

For example, a model named `models/v_example.mdl` with a studio texture named
`weapon` can use:

`materials/models/v_example/weapon_heat.tga`

The mask must use the exact same UV layout and dimensions as its corresponding
studio texture. Keep RGB white (255, 255, 255) and use the alpha channel to
paint where heat should appear:

- Alpha 0: no visible heat.
- Partial alpha: soft/weak heat response.
- Alpha 255: full heat response.

Use a smooth alpha falloff around heated areas. The heat mask is optional; if
one is absent, that material receives no heat overlay.

## Runtime behavior

The client DLL passes the active weapon's normalized heat and restart threshold
to the viewmodel entity. The renderer uses that data only while drawing the
local first-person viewmodel.

The overlay color follows a warm gradient from deep red through orange and
yellow to near-white at maximum heat. Opacity grows as the weapon approaches
100% heat and fades back to zero at its configured restart threshold. This
keeps the visual fade continuous when the weapon becomes usable again.

The effect uses the renderer's existing fixed-function studio mesh path and
does not require GLSL. The base weapon material, viewmodel depth, and world
weapon models are not recolored. Set `r_viewmodel_heat 0` to disable the
overlay globally, or `r_viewmodel_heat 1` to enable it.
