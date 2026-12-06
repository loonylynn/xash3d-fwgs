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
| `r_studio_ambient_budget` | `12` | Maximum logical BSP light traces per rendered frame |
| `r_studio_ambient_far_dist` | `2048` | Distance beyond which one point sample is used for all six axes |
| `r_studio_ambient_static_interval` | `2.0` | Minimum refresh interval for completed stationary caches |
| `r_studio_ambient_cube` | `1` | Consume sampled ambient cubes in studio-model shading |
| `r_studio_lighting_debug` | `0` | Draw six sample rays and print scheduler/draw-lighting diagnostics |
| `r_studio_lighting_debug_entity` | `-1` | Entity index for detailed draw diagnostics; `-1` for all |

To inspect sampling and draw-time lighting, set `r_studio_lighting_debug 1`.
The console reports scheduler counters, scalar lighting values, carrier and
light-trace positions, the six cached RGB directions, and the actual ambient
cube enable/cache state used by the draw path. Set
`r_studio_lighting_debug_entity -1` to include all entity indices; non-studio
entities are labelled with their model type and draw pass.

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

### Later phases

- **Phase 4:** consider optional CPU light-warp ramp and rim-light controls,
  after the base lighting is validated.
- **Phase 5 (optional):** consider a shader implementation only after CPU output
  is stable and only if it can be kept in parity with the CPU path.

The GLSL compatibility shim exists, but it is not currently being used for the
mandatory lighting implementation. The CPU path remains the cross-backend
baseline.

## Verification status

The sampling/cache, CPU ambient-cube shading, and articulated ragdoll anchor
changes are present in the feature branch. They have not yet been built or
runtime-tested in this work session. Verify that the debug rays originate near
the ragdoll pelvis, follow the body as it settles or moves, and refresh lighting
without exceeding the configured trace budget. Also verify a model without a
recognizable pelvis falls back cleanly to its bounds center and that ordinary
NPCs and the viewmodel retain their previous behavior.
