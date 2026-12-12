# Studio model decals

The studio decal system is owned by the Xash3D renderer. The client DLL submits
an impact ray, a hit position and an already-loaded decal texture; the renderer
projects the mark onto the currently skinned model and stores clipped fragments
in barycentric form. This keeps the decal attached to the rendered triangles
when ordinary skeletal animation or a Jolt ragdoll pose changes.

The implementation preserves the existing ragdoll blood-mark entry points and
adds a separate textured-decal entry point for ordinary animated studio models.
It reuses the engine's existing decal texture index/name lookup, so standard
`{shot1`, `{shot2` and bulletproof decal materials use the same assets as
world-surface impacts.

Per-entity and global retirement are bounded by `r_studio_decals_per_entity`
and `r_studio_decals_limit`. Clipped fragments are triangulated into batches,
and per-vertex studio lighting is interpolated from the source triangle's
normal indices. Entity alpha is also applied when a model fades or is rendered
translucently.

## Attribution

The per-model decal lifecycle, bounded retirement and material-aware drawing
were developed after studying XashXT's
`client/render/r_studiodecal.cpp` by Uncle Mike (2018), distributed under
GPL-3.0. This Xash3D implementation does not import XashXT's pose-space
clipped-vertex representation: it retains barycentric fragments so clipped
marks continue to follow multi-bone deformation on ragdolls.

The ordinary impact names and texture lookup reuse the existing GoldSrc/Xash3D
decal path in `cl_dll/ev_hldm.cpp` and `engine/client/cl_tent.c`.


## Persistence, masked materials, and submodel changes

Studio decals now join the renderer's existing `decallist_t` save list. A record stores the entity, decal name (or generated-blood marker), impact position, surface normal, radius, and compact decal metadata. On load or demo decal restart, the renderer queues a fresh projection against the restored model. Barycentric fragments are rebuilt rather than serialized as raw vertex indices.

Masked studio meshes use the selected skin texture's original command UVs. On OpenGL 1.3+ multitexture hardware, decal alpha is multiplied by the base skin texture alpha, so cutout pixels do not receive decal marks. Single-stage / older contexts suppress decals on masked meshes rather than allowing marks to bleed through their transparent regions.

When a bodygroup or selected studio submodel changes, the renderer compares the stored fragment's bodypart/submodel selection and reprojects the original impact ray against the new submodel. This prevents a mark from remaining attached to a no-longer-selected mesh.
