# Studio ambient lighting migration

This document tracks the renderer-side migration to a Source-style studio lighting
model: a six-direction ambient cube sampled from existing BSP lightmaps and
consumed by the CPU per-vertex studio shading path. The existing GoldSrc
directional and local dynamic-light contributions remain active. It does not
require BSP recompilation or a map format change.

## Current status

### Phase 1 — directional sampling and cache

The renderer maintains a render-side ambient cube cache and exposes sampling
diagnostics. The cache is indexed by client entity, is updated only for visible
studio models, and uses a point-sample fallback before directional refinement
has completed. The cache is now consumed by the per-vertex shading path in
Phase 2 below.

The directional sampler in `ref/common/ref_light.c` reuses the recursive
style-aware BSP lightmap lookup used by `R_LightPoint`. `R_LightPoint` itself
is unchanged for existing callers. The new `R_LightSampleDir` API reports
whether the ray hit a usable lightmap and whether the surface uses an animated
light style.

The OpenGL studio renderer collects candidates only after its existing studio
bounding-box/frustum check succeeds. The scheduler runs after solid and
translucent studio entities and the viewmodel have been drawn. Invisible entities
therefore do not use the sampling budget or update their cache timestamps.

The cache is a fixed array indexed by client entity index, with a reserved slot
for the viewmodel. Each entry stores six linear-space RGB values, the last
sampled center, six per-axis sample times, a staggered next-axis index, validity
and animation masks, motion state, model identity, and the local
`renderGeneration` used to invalidate reused edict slots. Cache state resets on
renderer initialization and map changes. A backwards client-time jump invalidates
the temporal state so the next scheduled sample snaps instead of blending across
a demo rewind.

A second, bounded spatial cache shares individual **successful directional
BSP samples** between nearby studio entities. It stores up to 512 samples; each
record belongs to one world-space sample origin, one of the six world axes, and
the non-solid BSP leaf reached by that direction's offset ray start (after any
inward solid-start correction). A lookup prepares the same axis-specific ray
start and considers up to the four nearest recent records from that same leaf,
blending them with inverse-square distance weights measured between the sample
origins. Keeping lookups within the same non-solid BSP leaf avoids reusing a
nearby room's samples through a wall or across a leaf boundary. Samples
from animated light styles expire after 0.25 seconds; static samples use a
bounded age based on the stationary-cache refresh interval. The cache uses an
LRU replacement policy when full and is cleared on renderer/map reset.

Only directly traced lightmap samples enter the shared cache. Point fallbacks,
solid-start fallback values, and directions synthesized by averaging other
axes are not promoted as source data. Each entity separately tracks directly
traced axes and spatially interpolated axes, so diagnostics can distinguish
local measurements from shared results. Spatial lookups do not consume the BSP
trace budget; only actual directional or point-light traces are counted.

The per-frame scheduler uses a bounded top-K selection rather than a full sort.
Its score combines projected-size approximation, velocity, and sample age.
Incomplete cubes receive an age bonus until all six directions have been
attempted, so a point-only initial fallback continues to receive staggered
directional refinement even for stationary entities. A cache is eligible for
the static refresh interval only after all six axes have been attempted.
Far-LOD entries use one downward `R_LightPoint` sample for all six directions;
they return to directional refinement when they re-enter the near range.

Rays scale their offset and length from the entity's bounds. A solid start is
nudged toward the entity origin and uses a point-light fallback if it remains
solid. The point sampler reports whether its downward ray reached a surface
with usable lightmap samples; no-lightdata returns, sky, unlightmapped surfaces,
and misses do not validate a point fallback. Sky, unlit surfaces, and misses
are rejected as directional samples; missing directions use the average of
valid directions or a separately tracked valid point fallback. If neither a
directional sample nor a point fallback is valid, the ambient cube remains
invalid and the legacy studio lighting path is used. Samples are squared into
linear space and blended with a time-based exponential interpolation.

### Diagnostic cvars

| Cvar | Default | Purpose |
|---|---:|---|
| `r_studio_ambient_budget` | `12` | Maximum actual BSP light traces used for studio ambient sampling per rendered frame |
| `r_studio_ambient_far_dist` | `2048` | Distance beyond which one point sample is used for all six axes |
| `r_studio_ambient_static_interval` | `2.0` | Minimum refresh interval for completed stationary caches |
| `r_studio_ambient_spatial_cache` | `1` | Enable reuse of recent BSP-derived direction samples between nearby studio entities |
| `r_studio_ambient_spatial_dist` | `128` | Maximum world-unit distance for a shared spatial lookup |
| `r_studio_ambient_cube` | `1` | Consume sampled ambient cubes in studio-model shading |
| `r_studio_ambient_grid` | `0` | Enable sparse eight-corner trilinear interpolation over runtime probes |
| `r_studio_ambient_grid_spacing` | `128` | World-unit spacing of the sparse runtime probe lattice |
| `r_studio_rimlight` | `0` | Enable ambient Fresnel rim lighting |
| `r_studio_rimlight_strength` | `0.12` | Ambient rim-light contribution |
| `r_studio_specular` | `0` | Enable per-vertex studio specular highlights |
| `r_studio_specular_strength` | `0.15` | Specular highlight strength |
| `r_studio_specular_power` | `24` | Specular gloss exponent |
| `r_studio_specular_dlights` | `1` | Include selected local dynamic lights in specular highlights |
| `r_studio_lighting_debug` | `0` | Draw six sample rays and print scheduler/draw-lighting diagnostics |
| `r_studio_lighting_debug_entity` | `-1` | Entity index for detailed draw diagnostics; `-1` for all |

To inspect sampling and draw-time lighting, set `r_studio_lighting_debug 1`.
The console reports scheduler counters, spatial-cache hits/stores/entry count,
scalar lighting values, carrier and light-trace positions, the six cached RGB
directions, and the actual ambient cube enable/cache state used by the draw path.
The draw line's `valid-mask` identifies locally traced directions, while
`spatial-mask` identifies directions filled from the shared cache. The
scheduler line also reports spatial store attempts and insertion rejection
counts: `store-disabled`, `store-no-world`, `store-no-leaf`,
`store-solid-leaf`, and `store-no-slot`. `store-calls` counts successful
direct directional samples that reached the insertion function; comparing it
with these rejection counters and `spatial-stores` identifies why samples were
not retained. Set `r_studio_lighting_debug_entity -1` to include all entity
indices; non-studio entities are labelled with their model type and draw pass.

### Phase 2 — ambient-cube shading

The CPU per-vertex studio path now evaluates the six cached samples against a
world-space surface normal using Valve's squared-normal weighting. The cube
replaces the legacy scalar ambient term when its cache is valid. The existing
GoldSrc directional term (including its current Lambert response and light
colour) remains separate, and is combined with the cube in the renderer's
squared-gamma linear-light approximation. `R_LightLambert` continues to
apply local dynamic lights afterward. `STUDIO_NF_FULLBRIGHT` and
`STUDIO_NF_FLATSHADE` retain their legacy behavior; invalid caches and
`r_studio_ambient_cube 0` also fall back to the old shading path.

### Phase 3 — articulated ragdoll sample origin

The renderer now replaces the static bounds-center lighting anchor for Jolt
ragdolls with the final world-space bone position of the pelvis. Bone names are
matched case-insensitively; models without a pelvis use a hips, spine, torso, or
chest bone when available. If none of those names exist, the existing bounds
center remains the safe fallback.

The pose anchor is captured in `R_StudioSaveBones`, after the renderer has
built the interpolated bone transforms. It is stored both as a world-space
position and as an offset in entity-local space. On each collection pass, the
local offset is transformed by the current entity matrix before sampling. This
is important for client-owned ragdolls: their physics updates the entity
transform every frame, but their bone matrices do not pass through this
renderer-owned `R_StudioSaveBones` path. Reconstructing the anchor from the
current transform prevents the sampler from remaining at the position where
the ragdoll first entered the client-ragdoll renderer. The entity root remains
the inward target when a directional sample ray begins inside solid geometry.

Pose changes already detected by the bone-transform hash now update the
scheduler's candidate distance and priority. Large anchor jumps mark the cache
as teleported, causing the next scheduled sample to snap instead of blending
from a distant location. The existing per-frame trace budget and legacy
non-ragdoll path are unchanged.

Per-body-part cubes are not implemented; this phase intentionally uses one
stable pelvis-centered cube for the whole articulated model.

### Optional CPU rim and specular highlights

The CPU studio shading path supports an optional ambient Fresnel rim term
and Blinn-Phong specular highlights. The main specular term uses the
existing GoldSrc directional studio light. A second per-vertex pass can also add colored highlights from entity
lights and world dynamic lights. Entity lights reuse the renderer's selected
world-space positions, radii, and linear colors. World lights are read from
`gp_dlights` and evaluated against each vertex using their effective radius
and a smooth radial fade. This adds no BSP traces and does not provide
dynamic-light shadow occlusion. The master specular cvar remains disabled
by default, and the dynamic-light contribution can be independently disabled
with `r_studio_specular_dlights 0`.

### Phase 4 — sparse runtime 3D probe interpolation

The optional `r_studio_ambient_grid` path adapts the eight-corner trilinear
interpolation and invalid-probe weight renormalization used by Id Software's
Quake III Arena `R_SetupEntityLightingGrid()` in
`code/renderergl1/tr_light.c`. The source file carries Copyright (C) 1999-2005
Id Software, Inc. and a GNU GPL version 2-or-later notice. This adaptation
retains that attribution and is compatible with this repository's
GPLv3-or-later licensing.

GoldSrc BSP v30 has no Quake III light-grid lump. Xash therefore queues the
eight lattice coordinates surrounding each visible near-LOD studio entity.
Each node is sampled at its exact world-space lattice origin with the same six
directional BSP lightmap queries used by the ambient-cube sampler. Grid sampling
bypasses the nearby-entity spatial cache: a measurement from an entity is never
copied into a different lattice coordinate. A node records each axis result,
its BSP leaf, lightstyle animation state, and sample time. Solid or unlightmapped
node directions remain invalid; the renderer interpolates the eight surrounding
nodes, rejects missing, stale, or leaf-incompatible directions, and renormalizes
the remaining weights. The debug summary reports `grid-traces`, `grid-probes`,
`grid-hits`, and `grid-misses`. The resulting six-lobe cube is evaluated with
the existing world-space normal basis, preserving Xash's current ambient-cube
representation rather than reducing it to Quake III's compact ambient/directed
RGB plus dominant direction.

Grid work shares `r_studio_ambient_budget`: up to one quarter of the frame budget
(maximum four directional attempts) is reserved for exact grid probes, and any
entity-sampling budget left unused is available to the grid. The combined number
of light traces cannot exceed the cvar's frame limit. The 512-node cache uses a
fixed-size hash table and LRU replacement; only nodes requested by visible
entities are sampled. If the grid is not yet populated, the existing per-entity
ambient cube remains the fallback. The grid is disabled by default for initial
visual/performance comparison.

### Later phases

- **Phase 4:** consider an optional CPU light-warp ramp after the base
  ambient, rim, and specular lighting is validated.
- **Phase 5 (optional):** consider a shader implementation only after CPU output
  is stable and only if it can be kept in parity with the CPU path.

The GLSL compatibility shim exists, but it is not currently being used for the
mandatory lighting implementation. The CPU path remains the cross-backend
baseline.

## Verification status

The per-entity directional sampler, CPU ambient-cube shading, and articulated
ragdoll anchor have already been built and runtime-tested in the feature branch.
The shared spatial cache is the newest addition and still requires a local build
and runtime validation. Verify that nearby entities report nonzero
`spatial-hits`, that `spatial-mask` is populated when shared data is used, and
that the actual `traces` count stays within `r_studio_ambient_budget`. Compare
with `r_studio_ambient_spatial_cache 0` to confirm the direct-sampling baseline
still works. Also verify that ordinary NPCs, dropped items, and the viewmodel
retain their previous behavior.


### Runtime-grid validation

The sparse trilinear grid is experimental and requires a local build and runtime
validation. Compare `r_studio_ambient_grid 0` against `r_studio_ambient_grid 1`
with `r_studio_ambient_grid_spacing 128`; confirm that lighting transitions
smoothly as an NPC or ragdoll moves between grid cells, missing/solid corners
fall back cleanly, and the BSP trace count does not increase. Verify that
ordinary NPCs, dropped items, ragdolls, and the viewmodel retain their previous
behavior.
