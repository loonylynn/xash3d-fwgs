# Runtime Trail3D effects

Trail3D is a client-side ribbon effect for transient geometry such as bullet trails, fast projectile streaks, and player/NPC melee swings. It is deliberately separate from the legacy GoldSrc/Xash beam system: R_BeamFollow, TE_BEAMFOLLOW, and other BEAM records retain their existing behavior and API.

## Design

- Each trail owns a fixed-capacity ring of 64 samples. Storage is bounded per trail.
- Samples store world-space position, optional up vector, timestamp, and accumulated distance.
- Accumulated distance is the basis for tiled UVs, avoiding frame-rate-dependent texture motion.
- min_section_length coalesces very short movements into the newest sample to avoid wasting ring slots.
- A trail can stop emitting while its existing samples remain visible until they expire.
- Width curves and RGBA gradients are evaluated along normalized head-to-tail distance.
- The intended default is a camera-facing ribbon; local orientation mode preserves a supplied up vector.
- ref_gl and ref_soft must render the same simulation samples. Renderers do not own simulation state.

## API lifecycle

Create with R_Trail3DCreate. Submit explicit positions with R_Trail3DAddPoint, or associate the trail with a client entity using R_Trail3DSetEntity. Set emitting to false to stop adding samples without immediately deleting the visible tail. Call R_Trail3DDestroy when the effect is no longer needed.

entityIndex == 0 selects explicit-point mode. For entity-follow mode, attachment == 0 means entity origin; positive indices refer to Studio attachments when available. Client code must destroy handles before changing maps or unloading.

## Example: manual projectile path

```c
trail3d_params_t params = { 0 };
params.modelIndex = gEngfuncs.pEventAPI->EV_FindModelIndex( "sprites/trail.spr" );
params.width = 1.5f;
params.lifetime = 0.18f;
params.min_section_length = 2.0f;
params.flags = TRAIL3D_F_TILE | TRAIL3D_F_PIN_UV;
params.tiling_multiplier = 0.08f;
params.color[0] = 0.8f;
params.color[1] = 0.9f;
params.color[2] = 1.0f;
params.color[3] = 1.0f;

TRAIL3D *trail = gEngfuncs.pEfxAPI->R_Trail3DCreate( &params );
gEngfuncs.pEfxAPI->R_Trail3DAddPoint( trail, start, NULL );
gEngfuncs.pEfxAPI->R_Trail3DAddPoint( trail, impact, NULL );
gEngfuncs.pEfxAPI->R_Trail3DSetEmitting( trail, 0 );
```

The example illustrates the call sequence; The sprite path passed to EV_FindModelIndex must be precached and resolve to a sprite model. Use the EFX table exposed by the target SDK and destroy the handle when finished.


## Example: NPC muzzle / attachment trail

```c
trail3d_params_t params = { 0 };
params.entityIndex = npcEntityIndex;
params.attachment = muzzleAttachment; // 0 uses entity origin
params.modelIndex = gEngfuncs.pEventAPI->EV_FindModelIndex( "sprites/trail.spr" );
params.width = 1.0f;
params.lifetime = 0.12f;
params.min_section_length = 3.0f;
params.flags = TRAIL3D_F_ADDITIVE | TRAIL3D_F_TILE;
TRAIL3D *muzzleTrail = gEngfuncs.pEfxAPI->R_Trail3DCreate( &params );
```

Use a separate handle per effect instance. For a one-shot muzzle streak, stop
emission after the desired interval and let the tail expire. For repeated
weapon swings, attach the trail to a suitable Studio attachment or submit
explicit world-space points from the weapon's animation each client frame.

## UV behavior

For non-tiled UVs, U runs monotonically from the tail to the head over current accumulated trail length. For tiled UVs, U is accumulated world distance multiplied by tiling_multiplier. Pinned-UV mode uses each sample's stored distance, preserving continuity as old samples are trimmed. Width and color keys use normalized tail-to-head distance and are independent of elapsed time.

## Compatibility and limits

Trail3D is not a replacement for beam entities or beam temp entities. Use the legacy beam API when a mod relies on beam-specific flags, established entity-follow behavior, or existing network temp-entity messages. Trail3D is for effects created and managed by client code; it is not a map compiler or editor tool.

The planned implementation uses CPU-generated ribbon vertices and sprite textures. Collision, lighting interaction, shadow casting, and GPU simulation are outside its scope.

## Upstream source and adaptation

This is an algorithm-level backport of Godot Engine's Trail3D implementation,
not a copy of Godot's scene-node or RenderingServer code. The Xash implementation
replaces Godot's dynamic mesh surface with fixed-capacity sample storage and
Triangle API ribbon submission so it can run in Xash's existing OpenGL and
software renderers.

Upstream sources:
- Godot: https://github.com/godotengine/godot/blob/master/scene/3d/trail_3d.cpp
- Godot: https://github.com/godotengine/godot/blob/master/scene/3d/trail_3d.h
- CozyCubeGames source acknowledged by Godot: https://codeberg.org/MajorMcDoom/cozy-cube-godot-addons

The relevant upstream code is MIT/Expat licensed. Copyright and license
notices are retained in engine/client/cl_trail3d.c. Godot's own Trail3D source
identifies CozyCubeGames as the source of its point calculation, line
construction, and shaders.