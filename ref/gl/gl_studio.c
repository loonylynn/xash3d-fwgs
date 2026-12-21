/*
gl_studio.c - studio model renderer
Copyright (C) 2010 Uncle Mike

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "gl_local.h"
#include "xash3d_mathlib.h"
#include "const.h"
#include "r_studioint.h"
#include "triangleapi.h"
#include "studio.h"
#include "pm_local.h"
#include <math.h>
#include <string.h>

#define EVENT_CLIENT	5000	// less than this value it's a server-side studio events
#define MAX_LOCALLIGHTS	4

typedef struct
{
	char		name[MAX_OSPATH];
	char		modelname[MAX_OSPATH];
	model_t		*model;
} player_model_t;

// never gonna change, just shut up const warning
CVAR_DEFINE_AUTO( r_shadows, "0", 0, "draw ugly shadows" );
static cvar_t *r_ragdoll_studio_decals_debug = NULL;

static const vec3_t hullcolor[8] =
{
{ 1.0f, 1.0f, 1.0f },
{ 1.0f, 0.5f, 0.5f },
{ 0.5f, 1.0f, 0.5f },
{ 1.0f, 1.0f, 0.5f },
{ 0.5f, 0.5f, 1.0f },
{ 1.0f, 0.5f, 1.0f },
{ 0.5f, 1.0f, 1.0f },
{ 1.0f, 1.0f, 1.0f },
};

typedef struct sortedmesh_s
{
	mstudiomesh_t	*mesh;
	int		flags;			// face flags
} sortedmesh_t;

typedef struct
{
	double		time;
	double		frametime;
	int		framecount;		// studio framecount
	qboolean		interpolate;
	int		rendermode;
	float		blend;			// blend value

	// bones
	matrix3x4		rotationmatrix;
	matrix3x4		bonestransform[MAXSTUDIOBONES];
	matrix3x4		lighttransform[MAXSTUDIOBONES];

	// boneweighting stuff
	matrix3x4		worldtransform[MAXSTUDIOBONES];

	// cached bones
	matrix3x4		cached_bonestransform[MAXSTUDIOBONES];
	matrix3x4		cached_lighttransform[MAXSTUDIOBONES];
	char		cached_bonenames[MAXSTUDIOBONES][32];
	int		cached_numbones;		// number of bones in cache

	sortedmesh_t	meshes[MAXSTUDIOMESHES];	// sorted meshes
	vec3_t		verts[MAXSTUDIOVERTS];
	vec3_t		norms[MAXSTUDIOVERTS];
	vec3_t		worldnorms[MAXSTUDIOVERTS];

	// lighting state
	float		ambientlight;
	float		shadelight;
	vec3_t		lightvec;			// averaging light direction
	vec3_t		lightspot;		// shadow spot
	vec3_t		lightcolor;		// averaging lightcolor
	vec3_t		blightvec[MAXSTUDIOBONES];	// bone light vecs
	vec3_t		lightvalues[MAXSTUDIOVERTS];	// precomputed lightvalues per each shared vertex of submodel

	// chrome stuff
	vec3_t		chrome_origin;
	vec2_t		chrome[MAXSTUDIOVERTS];	// texture coords for surface normals
	vec3_t		chromeright[MAXSTUDIOBONES];	// chrome vector "right" in bone reference frames
	vec3_t		chromeup[MAXSTUDIOBONES];	// chrome vector "up" in bone reference frames
	int		chromeage[MAXSTUDIOBONES];	// last time chrome vectors were updated

	// glowshell stuff
	int		normaltable[MAXSTUDIOVERTS];	// glowshell uses this

	// elights cache
	int		numlocallights;
	int		lightage[MAXSTUDIOBONES];
	dlight_t		*locallight[MAX_LOCALLIGHTS];
	int		locallightcolor[MAX_LOCALLIGHTS][3];
	vec4_t		lightpos[MAXSTUDIOVERTS][MAX_LOCALLIGHTS];
	vec3_t		lightbonepos[MAXSTUDIOBONES][MAX_LOCALLIGHTS];
	float		locallightR2[MAX_LOCALLIGHTS];

	// playermodels
	player_model_t  player_models[MAX_CLIENTS];

	// drawelements renderer
	vec3_t			arrayverts[MAXSTUDIOVERTS];
	vec2_t			arraycoord[MAXSTUDIOVERTS];
	unsigned short	arrayelems[MAXSTUDIOVERTS*6];
	GLubyte			arraycolor[MAXSTUDIOVERTS][4];
	uint			numverts;
	uint			numelems;
} studio_draw_state_t;

// studio-related cvars
CVAR_DEFINE_AUTO( r_studio_sort_textures, "0", FCVAR_GLCONFIG, "change draw order for additive meshes" );
CVAR_DEFINE_AUTO( r_studio_drawelements, "1", FCVAR_GLCONFIG, "use glDrawElements for studiomodels" );
CVAR_DEFINE_AUTO( r_studio_builtin_renderer, "1", 0, "use built-in studio model renderer instead of the one provided by client library" );
CVAR_DEFINE_AUTO( r_studio_ambient_budget, "12", FCVAR_GLCONFIG, "maximum directional lightmap rays used by studio ambient sampling per frame" );
CVAR_DEFINE_AUTO( r_studio_ambient_far_dist, "2048", FCVAR_GLCONFIG, "distance beyond which studio ambient sampling uses one downward light sample" );
CVAR_DEFINE_AUTO( r_studio_ambient_static_interval, "2.0", FCVAR_GLCONFIG, "refresh interval for stationary studio ambient caches" );
CVAR_DEFINE_AUTO( r_studio_ambient_spatial_cache, "1", FCVAR_GLCONFIG, "reuse nearby BSP-derived studio ambient direction samples" );
CVAR_DEFINE_AUTO( r_studio_ambient_spatial_dist, "128", FCVAR_GLCONFIG, "maximum distance for shared studio ambient spatial samples" );
CVAR_DEFINE_AUTO( r_studio_lighting_debug, "0", FCVAR_CHEAT, "draw studio ambient sample rays and print scheduler statistics" );
CVAR_DEFINE_AUTO( r_studio_lighting_debug_entity, "-1", FCVAR_CHEAT, "entity index for per-draw studio lighting diagnostics (-1 for all)" );
CVAR_DEFINE_AUTO( r_studio_lighting_debug_model, "", FCVAR_CHEAT, "case-insensitive model-name substring filter for studio lighting diagnostics" );
CVAR_DEFINE_AUTO( r_studio_ambient_cube, "1", FCVAR_GLCONFIG, "use sampled six-direction ambient cube for studio model ambient lighting" );
CVAR_DEFINE_AUTO( r_studio_ambient_grid, "0", FCVAR_GLCONFIG, "use sparse trilinear runtime grid interpolation for studio ambient lighting" );
CVAR_DEFINE_AUTO( r_studio_ambient_grid_spacing, "128", FCVAR_GLCONFIG, "world-unit spacing for sparse studio ambient grid probes" );
CVAR_DEFINE_AUTO( r_studio_rimlight, "0", FCVAR_GLCONFIG, "enable ambient Fresnel rim lighting on studio models" );
CVAR_DEFINE_AUTO( r_studio_rimlight_strength, "0.12", FCVAR_GLCONFIG, "strength of studio ambient Fresnel rim lighting" );
CVAR_DEFINE_AUTO( r_studio_specular, "0", FCVAR_GLCONFIG, "enable per-vertex studio specular highlights" );
CVAR_DEFINE_AUTO( r_studio_specular_strength, "0.15", FCVAR_GLCONFIG, "strength of studio specular highlights" );
CVAR_DEFINE_AUTO( r_studio_specular_power, "24", FCVAR_GLCONFIG, "gloss exponent for studio specular highlights" );
CVAR_DEFINE_AUTO( r_studio_specular_dlights, "1", FCVAR_GLCONFIG, "include local dynamic lights in studio specular highlights" );
CVAR_DEFINE_AUTO( r_viewmodel_heat, "1", FCVAR_GLCONFIG, "draw a procedural muzzle-originating heat field on the first-person viewmodel" );
CVAR_DEFINE_AUTO( r_viewmodel_heat_range, "0.82", FCVAR_GLCONFIG, "maximum fraction of the viewmodel depth reached by weapon heat" );
CVAR_DEFINE_AUTO( r_viewmodel_heat_radius, "1.35", FCVAR_GLCONFIG, "weapon heat field radial radius multiplier" );
CVAR_DEFINE_AUTO( r_viewmodel_heat_softness, "0.12", FCVAR_GLCONFIG, "weapon heat field end-fade width as a fraction of viewmodel depth" );
CVAR_DEFINE_AUTO( r_viewmodel_heat_debug, "0", 0, "1=solid CPU diagnostic; 2=real heat field CPU diagnostic" );
CVAR_DEFINE_AUTO( r_studio_decals, "1", FCVAR_GLCONFIG, "enable persistent decals on animated studio models" );
CVAR_DEFINE_AUTO( r_studio_decals_limit, "96", FCVAR_GLCONFIG, "maximum renderer-owned studio decals" );
CVAR_DEFINE_AUTO( r_studio_decals_per_entity, "32", FCVAR_GLCONFIG, "maximum studio decals retained per entity" );
static cvar_t			*cl_righthand = NULL;

static r_studio_interface_t	*pStudioDraw;

#define VIEWMODEL_HEAT_STATE_MARKER 0x4854

typedef struct studio_heat_field_s
{
	vec3_t origin;
	vec3_t axis;
	float params[4]; /* propagation length, radial limit, axial fade width, reserved */
	float color[4];  /* emissive RGB and overall heat opacity */
} studio_heat_field_t;

static qboolean g_studioHeatActive = false;
static studio_heat_field_t g_studioHeatField;
static int g_studioHeatDebugLastStateFrame = -1;
static int g_studioHeatDebugLastFieldFrame = -1;
static int g_studioHeatDebugLastRejectFrame = -1;

/* The client DLL owns authoritative RagdollPose snapshots and their freshness. */
qboolean R_StudioHasClientRagdollPose( const cl_entity_t *entity )
{
	return entity && entity->index > 0 && pStudioDraw &&
		pStudioDraw->StudioDrawModel && pStudioDraw->StudioHasRagdollPose &&
		pStudioDraw->StudioHasRagdollPose( entity->index );
}

static const char *R_StudioRendererName( const cl_entity_t *entity )
{
	if( R_StudioHasClientRagdollPose( entity ))
		return "client-ragdoll";
	return r_studio_builtin_renderer.value ? "builtin" : "client";
}
static studio_draw_state_t	g_studio;		// global studio state
static qboolean g_studioDepthOnly;

// global variables
static qboolean m_fDoRemap;
static mstudiomodel_t *m_pSubModel;
static mstudiobodyparts_t *m_pBodyPart;
static player_info_t *m_pPlayerInfo;
static studiohdr_t *m_pStudioHeader;
static float m_flGaitMovement;
static int g_nTopColor, g_nBottomColor;	// remap colors
static int g_nFaceFlags, g_nForceFaceFlags;

#define STUDIO_AMBIENT_CACHE_COUNT      (MAX_EDICTS + 1)
#define STUDIO_AMBIENT_VISIBLE_COUNT    (MAX_VISIBLE_PACKET * 2 + 1)
#define STUDIO_AMBIENT_TOPK_MAX         64
#define STUDIO_AMBIENT_SPATIAL_CACHE_COUNT 512
#define STUDIO_AMBIENT_GRID_COUNT         512
#define STUDIO_AMBIENT_GRID_HASH_SIZE     1024
#define STUDIO_AMBIENT_SPATIAL_NEAREST   4
#define STUDIO_AMBIENT_SPATIAL_MERGE_DIST 24.0f
#define STUDIO_AMBIENT_SPATIAL_ANIMATED_TTL 0.25f
#define STUDIO_AMBIENT_AXES             6
#define STUDIO_AMBIENT_VALID            BIT( 0 )
#define STUDIO_AMBIENT_ANIMATED         BIT( 1 )
#define STUDIO_AMBIENT_STATIC            BIT( 2 )
#define STUDIO_AMBIENT_TELEPORT          BIT( 3 )
#define STUDIO_AMBIENT_FAR_LOD           BIT( 4 )
#define STUDIO_AMBIENT_ALL_AXES          ((1U << STUDIO_AMBIENT_AXES) - 1U)

typedef struct cached_ambient_cube_s
{
	vec3_t cube[STUDIO_AMBIENT_AXES];
	vec3_t fallbackColor;
	vec3_t fallbackOrigin;
	vec3_t sampleOrigin;
	vec3_t lastSampleOrigin;
	vec3_t poseOrigin;
	vec3_t poseOriginLocal;
	vec3_t entityOrigin;
	vec3_t lastSeenOrigin;
	vec3_t lastSeenAngles;
	float motionSpeed;
	float rayLength;
	float rayOffset;
	float boundsRadius;
	double sampleTime;
	double firstVisibleTime;
	double lastSeenTime;
	double lastMotionTime;
	double axisSampleTime[STUDIO_AMBIENT_AXES];
	model_t *model;
	uint generation;
	uint lastSeenFrame;
	uint poseHash;
	uint poseFrame;
	int modelIndex;
	int nextAxis;
	uint validMask;
	uint spatialMask;
	uint animatedMask;
	uint sampledAxisMask;
	uint flags;
	qboolean seenMotion;
	qboolean poseOriginValid;
	qboolean fallbackValid;
	qboolean fallbackAnimated;
	vec3_t gridCube[STUDIO_AMBIENT_AXES];
	float gridSpacing;
	uint gridFrame;
	qboolean gridFrameValid;
	qboolean gridValid;
} cached_ambient_cube_t;

typedef struct studio_ambient_spatial_sample_s
{
	vec3_t origin;
	vec3_t color;
	mleaf_t *leaf;
	model_t *worldModel;
	double sampleTime;
	double lastUsedTime;
	int axis;
	qboolean animated;
	qboolean used;
} studio_ambient_spatial_sample_t;

typedef struct studio_ambient_grid_probe_s
{
	int coord[3];
	vec3_t origin;
	vec3_t cube[STUDIO_AMBIENT_AXES];
	mleaf_t *leaf[STUDIO_AMBIENT_AXES];
	double sampleTime[STUDIO_AMBIENT_AXES];
	double lastUsedTime;
	model_t *worldModel;
	uint requestFrame;
	uint validMask;
	uint attemptedMask;
	uint animatedMask;
	int nextAxis;
	qboolean used;
} studio_ambient_grid_probe_t;

typedef struct studio_ambient_candidate_s
{
	cl_entity_t *entity;
	int cacheIndex;
	float distance;
	float radius;
	float speed;
	float score;
	qboolean farLod;
} studio_ambient_candidate_t;

typedef struct studio_ambient_selection_s
{
	int candidateIndex;
	float score;
} studio_ambient_selection_t;

static const vec3_t g_studioAmbientDirections[STUDIO_AMBIENT_AXES] =
{
	{ 1.0f, 0.0f, 0.0f },
	{ -1.0f, 0.0f, 0.0f },
	{ 0.0f, 1.0f, 0.0f },
	{ 0.0f, -1.0f, 0.0f },
	{ 0.0f, 0.0f, 1.0f },
	{ 0.0f, 0.0f, -1.0f }
};

static cached_ambient_cube_t g_studioAmbientCache[STUDIO_AMBIENT_CACHE_COUNT];
static studio_ambient_spatial_sample_t g_studioAmbientSpatialCache[STUDIO_AMBIENT_SPATIAL_CACHE_COUNT];
static studio_ambient_grid_probe_t g_studioAmbientGridCache[STUDIO_AMBIENT_GRID_COUNT];
static int g_studioAmbientGridHash[STUDIO_AMBIENT_GRID_HASH_SIZE];
static float g_studioAmbientGridSpacingCurrent;
static int g_studioAmbientGridEntries;
static int g_studioAmbientGridHits;
static int g_studioAmbientGridMisses;
static int g_studioAmbientGridTraces;
static studio_ambient_candidate_t g_studioAmbientVisible[STUDIO_AMBIENT_VISIBLE_COUNT];
static int g_studioAmbientVisibleCount;
static int g_studioAmbientTested;
static int g_studioAmbientCulled;
static int g_studioAmbientStaticSkipped;
static int g_studioAmbientFarLod;
static int g_studioAmbientTraces;
static int g_studioAmbientSampled;
static int g_studioAmbientSpatialHits;
static int g_studioAmbientSpatialStores;
static int g_studioAmbientSpatialStoreCalls;
static int g_studioAmbientSpatialStoreDisabled;
static int g_studioAmbientSpatialStoreNoWorld;
static int g_studioAmbientSpatialStoreNoLeaf;
static int g_studioAmbientSpatialStoreSolidLeaf;
static int g_studioAmbientSpatialStoreNoSlot;
static int g_studioAmbientSpatialEntries;
static qboolean g_studioAmbientCollecting;
static double g_studioAmbientNow;
static double g_studioLightingLastDumpTime[STUDIO_AMBIENT_CACHE_COUNT];
static double g_studioLightingLastDrawDumpTime[STUDIO_AMBIENT_CACHE_COUNT];
static double g_studioLightingLastSetupDumpTime[STUDIO_AMBIENT_CACHE_COUNT];

/*
 * Renderer-owned studio decals. Both ordinary textured impacts and Jolt ragdoll
 * impacts are projected against g_studio.verts, the exact skinned vertices used
 * by this renderer. Clipped polygons are stored in barycentric form so they
 * follow every subsequent pose, including multi-bone deformation.
 *
 * Design reference: XashXT's client/render/r_studiodecal.cpp (Uncle Mike, 2018,
 * GPL-3.0) informed the per-model decal lifecycle, material-aware drawing and
 * bounded retirement. This implementation keeps its own barycentric fragment
 * representation rather than importing XashXT's pose-space clipped-vertex path.
 */
#define MAX_STUDIO_DECAL_RECORDS       96
#define MAX_STUDIO_DECAL_FRAGMENTS    64
#define MAX_STUDIO_DECAL_POLY_VERTS   12

#ifndef FDECAL_STUDIO
#define FDECAL_STUDIO (1U << 6)
#endif

typedef struct studio_decal_vertex_s
{
	float barycentric[3];
	float texcoord[2];
	float baseTexcoord[2];
} studio_decal_vertex_t;

typedef struct studio_decal_fragment_s
{
	int bodypartIndex;
	int submodelIndex;
	int meshIndex;
	int vertexIndex[3];
	int normalIndex[3];
	int numVerts;
	studio_decal_vertex_t verts[MAX_STUDIO_DECAL_POLY_VERTS];
} studio_decal_fragment_t;

typedef struct studio_decal_s
{
	qboolean used;
	qboolean projected;
	int entityIndex;
	int ragdollID;
	int boneIndex;
	int bloodColor;          // legacy ragdoll blood palette; -1 for textured decals
	int textureIndex;        // 0 selects the generated legacy blood texture
	int flags;               // retained for decal behavior/compatibility
	uint age;
	model_t *model;
	float rayStart[3];
	float impactPosition[3];
	float anchorPosition[3];
	float radius;
	float normal[3];
	int fragmentCount;
	int debugAttempts;
	qboolean debugDrawReported;
	studio_decal_fragment_t fragments[MAX_STUDIO_DECAL_FRAGMENTS];
} studio_decal_t;

static studio_decal_t g_StudioDecals[MAX_STUDIO_DECAL_RECORDS];
static uint g_StudioDecalClock;
static int m_nCurrentBodyPartIndex = -1;
static int m_nCurrentSubModelIndex = -1;
static int g_StudioBloodDecalTexture;


/*
====================
R_StudioInit

====================
*/
void R_StudioInit( void )
{
	// Register the engine-side decal diagnostics cvar during renderer initialization.
	r_ragdoll_studio_decals_debug = gEngfuncs.Cvar_Get(
		"r_ragdoll_studio_decals_debug", "0", FCVAR_REFDLL,
		"debug engine-side studio decal projection and drawing"
	);
	R_StudioAmbientReset();
	memset( g_StudioDecals, 0, sizeof( g_StudioDecals ));
	g_StudioDecalClock = 0;
	g_StudioBloodDecalTexture = 0;

#if XASH_PSVITA
	// don't do the same array-building work twice since that's what our FFP shim does anyway
	gEngfuncs.Cvar_FullSet( "r_studio_drawelements", "0", FCVAR_READ_ONLY );
#endif

	Matrix3x4_LoadIdentity( g_studio.rotationmatrix );

	g_studio.interpolate = true;
	g_studio.framecount = 0;
	m_fDoRemap = false;
}

/*
================
R_StudioSetupTimings

init current time for a given model
================
*/
static void R_StudioSetupTimings( void )
{
	if( FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))
	{
		// synchronize with server time
		g_studio.time = gp_cl->time;
		g_studio.frametime = gp_cl->time - gp_cl->oldtime;
	}
	else
	{
		// menu stuff
		g_studio.time = gp_host->realtime;
		g_studio.frametime = gp_host->frametime;
	}
}

/*
================
R_AllowFlipViewModel

should a flip the viewmodel if cl_righthand is set to 1
================
*/
static qboolean R_AllowFlipViewModel( cl_entity_t *e )
{
	if( cl_righthand && cl_righthand->value > 0 )
	{
		if( e == tr.viewent )
			return true;
	}

	return false;
}

/*
================
R_StudioComputeBBox

Compute a full bounding box for current sequence
================
*/
static qboolean R_StudioComputeBBox( vec3_t bbox[8] )
{
	cl_entity_t	*e = RI.currententity;

	if( !m_pStudioHeader )
		return false;

	vec3_t mins, maxs;
	// check if we have valid mins\maxs
	if( !VectorIsNull( RI.currentmodel->mins ) && !VectorIsNull( RI.currentmodel->maxs ))
	{
		// clipping bounding box
		VectorCopy( RI.currentmodel->mins, mins );
		VectorCopy( RI.currentmodel->maxs, maxs );
	}
	else
	{
		ClearBounds( mins, maxs );
	}

	// check sequence range
	if( e->curstate.sequence < 0 || e->curstate.sequence >= m_pStudioHeader->numseq )
		e->curstate.sequence = 0;

	mstudioseqdesc_t *pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + e->curstate.sequence;

	// add sequence box to the model box
	AddPointToBounds( pseqdesc->bbmin, mins, maxs );
	AddPointToBounds( pseqdesc->bbmax, mins, maxs );
	vec3_t studio_mins, studio_maxs;
	ClearBounds( studio_mins, studio_maxs );

	// compute a full bounding box
	for( int i = 0; i < 8; i++ )
	{
		vec3_t p1, p2;
  		p1[0] = ( i & 1 ) ? mins[0] : maxs[0];
  		p1[1] = ( i & 2 ) ? mins[1] : maxs[1];
  		p1[2] = ( i & 4 ) ? mins[2] : maxs[2];

		Matrix3x4_VectorTransform( g_studio.rotationmatrix, p1, p2 );
		AddPointToBounds( p2, studio_mins, studio_maxs );
		if( bbox ) VectorCopy( p2, bbox[i] );
	}

	if( !bbox && R_CullModel( e, studio_mins, studio_maxs ))
		return false; // model culled
	return true; // visible
}

static float R_StudioAmbientClamp( float value, float minimum, float maximum )
{
	if( value < minimum ) return minimum;
	if( value > maximum ) return maximum;
	return value;
}

static float R_StudioAmbientAngleDelta( float a, float b )
{
	float delta = fabsf( a - b );
	if( delta > 180.0f ) delta = 360.0f - delta;
	return delta;
}

static void R_StudioAmbientToLinear( const colorVec color, vec3_t out )
{
	const float inverse255 = 1.0f / 255.0f;
	float value;

	value = color.r * inverse255;
	out[0] = Q_max( value * value, 0.001f );
	value = color.g * inverse255;
	out[1] = Q_max( value * value, 0.001f );
	value = color.b * inverse255;
	out[2] = Q_max( value * value, 0.001f );
}

static void R_StudioAmbientPointCube( cached_ambient_cube_t *cache, const vec3_t origin, double now, qboolean snap )
{
	qboolean valid = false;
	qboolean animated = false;
	colorVec point = R_LightPointEx( origin, &valid, &animated );
	vec3_t target;

	/*
	 * A point fallback is only usable when the downward trace reached a
	 * surface with lightmap samples. In particular, the no-lightdata white
	 * return and sky/unlightmapped hits must not validate an ambient cube.
	 */
	if( !valid )
	{
		cache->fallbackValid = false;
		cache->fallbackAnimated = false;
		VectorClear( cache->fallbackColor );
		VectorClear( cache->fallbackOrigin );
		cache->validMask = 0;
		cache->spatialMask = 0;
		cache->animatedMask = 0;
		cache->sampledAxisMask = 0;
		cache->flags &= ~( STUDIO_AMBIENT_VALID | STUDIO_AMBIENT_ANIMATED |
			STUDIO_AMBIENT_STATIC | STUDIO_AMBIENT_FAR_LOD );
		cache->sampleTime = now;
		VectorCopy( origin, cache->lastSampleOrigin );
		return;
	}

	R_StudioAmbientToLinear( point, target );
	VectorCopy( target, cache->fallbackColor );
	VectorCopy( origin, cache->fallbackOrigin );
	cache->fallbackValid = true;
	cache->fallbackAnimated = animated ? true : false;
	cache->validMask = 0;
	cache->spatialMask = 0;
	cache->animatedMask = animated ? STUDIO_AMBIENT_ALL_AXES : 0;
	cache->sampledAxisMask = 0;
	cache->flags &= ~STUDIO_AMBIENT_FAR_LOD;
	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; axis++ )
	{
		if( snap || !( cache->flags & STUDIO_AMBIENT_VALID ))
			VectorCopy( target, cache->cube[axis] );
		else
		{
			float dt = (float)( now - cache->axisSampleTime[axis] );
			float blend = 1.0f - expf( -8.0f * R_StudioAmbientClamp( dt, 0.0f, 1.0f ));
			vec3_t result;
			VectorLerp( cache->cube[axis], blend, target, result );
			VectorCopy( result, cache->cube[axis] );
		}
		cache->axisSampleTime[axis] = now;
	}
	cache->flags |= STUDIO_AMBIENT_VALID;
	if( cache->animatedMask )
		cache->flags |= STUDIO_AMBIENT_ANIMATED;
	else
		cache->flags &= ~STUDIO_AMBIENT_ANIMATED;
	cache->sampleTime = now;
	VectorCopy( origin, cache->lastSampleOrigin );
}

static int R_StudioAmbientCacheIndex( const cl_entity_t *entity )
{
	if( !entity )
		return -1;
	if( entity == tr.viewent )
		return MAX_EDICTS;
	if( entity->index < 0 || entity->index >= MAX_EDICTS )
		return -1;
	return entity->index;
}

/*
 * Client render entities do not carry the server classname. A model-name
 * substring is the stable renderer-side equivalent (e.g. "scientist"), while
 * entity index -1 selects every studio entity, including every ragdoll.
 */
static qboolean R_StudioLightingDebugMatches( const cl_entity_t *entity )
{
	if( !entity )
		return false;

	const int selectedEntity = (int)r_studio_lighting_debug_entity.value;
	if( selectedEntity >= 0 && entity->index != selectedEntity )
		return false;

	const char *filter = r_studio_lighting_debug_model.string;
	if( filter && filter[0] )
	{
		const char *modelName = entity->model ? entity->model->name : NULL;
		if( !modelName )
			return false;

		int filterLength = 0;
		while( filter[filterLength] )
			filterLength++;
		qboolean found = false;
		for( const char *candidate = modelName; *candidate; ++candidate )
		{
			if( !Q_strnicmp( candidate, filter, filterLength ))
			{
				found = true;
				break;
			}
		}
		if( !found )
			return false;
	}
	return true;
}

/* Prove that an entity entered the studio draw path before investigating its
 * later lighting callbacks. This is intentionally separate from cube output. */
static void R_StudioAmbientDebugStudioDraw( const cl_entity_t *entity )
{
	if( !r_studio_lighting_debug.value || !R_StudioLightingDebugMatches( entity ))
		return;

	const int index = R_StudioAmbientCacheIndex( entity );
	if( index < 0 || index >= STUDIO_AMBIENT_CACHE_COUNT )
		return;
	if( g_studioAmbientNow - g_studioLightingLastDrawDumpTime[index] < 0.5 )
		return;
	g_studioLightingLastDrawDumpTime[index] = g_studioAmbientNow;

	gEngfuncs.Con_Printf(
		"[studio draw] ent=%d modelindex=%d model=%s renderer=%s movetype=%d rendermode=%d iuser=(%d,%d,%d,%d) sequence=%d frame=%.2f ragdoll-pose=%d origin=(%.2f %.2f %.2f).\n",
		entity->index,
		entity->curstate.modelindex,
		entity->model ? entity->model->name : "<null>",
		R_StudioRendererName( entity ),
		entity->curstate.movetype,
		entity->curstate.rendermode,
		entity->curstate.iuser1,
		entity->curstate.iuser2,
		entity->curstate.iuser3,
		entity->curstate.iuser4,
		entity->curstate.sequence,
		entity->curstate.frame,
		R_StudioHasClientRagdollPose( entity ) ? 1 : 0,
		entity->origin[0], entity->origin[1], entity->origin[2]
	);
}

static void R_StudioAmbientDebugLightingSetup( const cl_entity_t *entity, const studiohdr_t *header, const alight_t *light )
{
	if( !r_studio_lighting_debug.value || !R_StudioLightingDebugMatches( entity ))
		return;

	const int index = R_StudioAmbientCacheIndex( entity );
	if( index < 0 || index >= STUDIO_AMBIENT_CACHE_COUNT )
		return;
	if( g_studioAmbientNow - g_studioLightingLastSetupDumpTime[index] < 0.5 )
		return;
	g_studioLightingLastSetupDumpTime[index] = g_studioAmbientNow;

	gEngfuncs.Con_Printf(
		"[studio lighting] setup ent=%d model=%s header=%d light=%d renderer=%s.\n",
		entity->index,
		entity->model ? entity->model->name : "<null>",
		header ? 1 : 0,
		light ? 1 : 0,
		R_StudioRendererName( entity )
	);
}

static qboolean R_StudioGetScalarLightingOrigin( const cl_entity_t *entity, vec3_t origin );

/*
 * Dump the ambient-cube cache beside the scalar lighting state that the
 * current fixed-function studio path actually receives. With
 * r_studio_ambient_cube enabled, R_StudioLightingColor replaces scalar
 * ambientlight with the six-direction result while retaining direct lighting.
 */
static void R_StudioAmbientDumpDrawLighting( const cl_entity_t *entity )
{
	if( !r_studio_lighting_debug.value || !R_StudioLightingDebugMatches( entity ))
		return;

	const int index = R_StudioAmbientCacheIndex( entity );
	if( index < 0 || index >= STUDIO_AMBIENT_CACHE_COUNT )
		return;

	if( g_studioAmbientNow - g_studioLightingLastDumpTime[index] < 0.5 )
		return;
	g_studioLightingLastDumpTime[index] = g_studioAmbientNow;

	const cached_ambient_cube_t *cache = &g_studioAmbientCache[index];
	const qboolean cacheValid = ( cache->flags & STUDIO_AMBIENT_VALID ) != 0;
	const char *axisNames[STUDIO_AMBIENT_AXES] =
		{ "+X", "-X", "+Y", "-Y", "+Z", "-Z" };
	vec3_t scalarSampleStart;
	if( !R_StudioGetScalarLightingOrigin( entity, scalarSampleStart ))
		VectorCopy( entity->origin, scalarSampleStart );
	scalarSampleStart[2] +=
		FBitSet( entity->curstate.effects, EF_INVLIGHT ) ? -8.0f : 8.0f;

	gEngfuncs.Con_Printf(
		"[studio lighting] draw ent=%d modelindex=%d renderer=%s cube-enabled=%d ambient=%.2f shade=%.2f entity-origin=(%.2f %.2f %.2f) scalar-start=(%.2f %.2f %.2f) lightspot=(%.2f %.2f %.2f) lightvec=(%.3f %.3f %.3f) lightcolor=(%.3f %.3f %.3f) local-lights=%d cube-valid=%d valid-mask=0x%02x spatial-mask=0x%02x sampled-mask=0x%02x animated-mask=0x%02x flags=0x%02x sample-origin=(%.2f %.2f %.2f) fallback-valid=%d fallback-origin=(%.2f %.2f %.2f) fallback-linear=(%.4f %.4f %.4f).\n",
		entity->index,
		entity->curstate.modelindex,
		R_StudioRendererName( entity ),
		r_studio_ambient_cube.value ? 1 : 0,
		g_studio.ambientlight,
		g_studio.shadelight,
		entity->origin[0], entity->origin[1], entity->origin[2],
		scalarSampleStart[0], scalarSampleStart[1], scalarSampleStart[2],
		g_studio.lightspot[0], g_studio.lightspot[1], g_studio.lightspot[2],
		g_studio.lightvec[0], g_studio.lightvec[1], g_studio.lightvec[2],
		g_studio.lightcolor[0], g_studio.lightcolor[1], g_studio.lightcolor[2],
		g_studio.numlocallights,
		cacheValid ? 1 : 0,
		(unsigned int)cache->validMask,
		(unsigned int)cache->spatialMask,
		(unsigned int)cache->sampledAxisMask,
		(unsigned int)cache->animatedMask,
		(unsigned int)cache->flags,
		cache->sampleOrigin[0], cache->sampleOrigin[1], cache->sampleOrigin[2],
		cache->fallbackValid ? 1 : 0,
		cache->fallbackOrigin[0], cache->fallbackOrigin[1], cache->fallbackOrigin[2],
		cache->fallbackColor[0], cache->fallbackColor[1], cache->fallbackColor[2]
	);

	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; ++axis )
	{
		const float red = Q_max( cache->cube[axis][0], 0.0f );
		const float green = Q_max( cache->cube[axis][1], 0.0f );
		const float blue = Q_max( cache->cube[axis][2], 0.0f );
		gEngfuncs.Con_Printf(
			"[studio lighting] ent=%d cube[%s] linear=(%.5f %.5f %.5f) display=(%.3f %.3f %.3f) valid=%d animated=%d sampled=%d.\n",
			entity->index,
			axisNames[axis],
			red, green, blue,
			sqrtf( red ), sqrtf( green ), sqrtf( blue ),
			( cache->validMask & BIT( axis )) ? 1 : 0,
			( cache->animatedMask & BIT( axis )) ? 1 : 0,
			( cache->sampledAxisMask & BIT( axis )) ? 1 : 0
		);
	}
}

void R_StudioAmbientDebugEntityType( const cl_entity_t *entity, const char *pass )
{
	if( !r_studio_lighting_debug.value || !R_StudioLightingDebugMatches( entity ))
		return;
	if( entity->model && entity->model->type == mod_studio )
		return;

	const int index = R_StudioAmbientCacheIndex( entity );
	if( index < 0 || index >= STUDIO_AMBIENT_CACHE_COUNT )
		return;
	if( g_studioAmbientNow - g_studioLightingLastDumpTime[index] < 0.5 )
		return;
	g_studioLightingLastDumpTime[index] = g_studioAmbientNow;

	const char *modelType = "none";
	if( entity->model )
	{
		switch( entity->model->type )
		{
		case mod_brush: modelType = "brush"; break;
		case mod_alias: modelType = "alias"; break;
		case mod_sprite: modelType = "sprite"; break;
		case mod_studio: modelType = "studio"; break;
		default: modelType = "other"; break;
		}
	}

	gEngfuncs.Con_Printf(
		"[entity draw] pass=%s ent=%d modelindex=%d model-type=%s movetype=%d rendermode=%d origin=(%.2f %.2f %.2f).\n",
		pass ? pass : "unknown",
		entity->index,
		entity->curstate.modelindex,
		modelType,
		entity->curstate.movetype,
		entity->curstate.rendermode,
		entity->origin[0], entity->origin[1], entity->origin[2]
	);
}

static void R_StudioAmbientEntityBounds( const cl_entity_t *entity, vec3_t mins, vec3_t maxs, float *radius )
{
	VectorCopy( entity->curstate.mins, mins );
	VectorCopy( entity->curstate.maxs, maxs );
	if( VectorIsNull( mins ) && VectorIsNull( maxs ) && entity->model )
	{
		VectorCopy( entity->model->mins, mins );
		VectorCopy( entity->model->maxs, maxs );
	}
	vec3_t size;
	VectorSubtract( maxs, mins, size );
	*radius = Q_max( VectorLength( size ) * 0.5f, 1.0f );
}

/*
 * Jolt NPC ragdolls mark their frozen GoldSrc carrier with iuser4 = 1.
 * Use the same transformed bounds center as the ambient-cube sampler so
 * the legacy scalar floor/ceiling trace starts at the articulated body,
 * rather than at the carrier origin near the floor.
 */
static qboolean R_StudioGetScalarLightingOrigin( const cl_entity_t *entity, vec3_t origin )
{
	if( !entity || ( entity->curstate.iuser4 != 1 && !R_StudioHasClientRagdollPose( entity )))
		return false;

	vec3_t mins, maxs, centerOffset;
	float radius;
	R_StudioAmbientEntityBounds( entity, mins, maxs, &radius );
	VectorAdd( mins, maxs, centerOffset );
	VectorScale( centerOffset, 0.5f, centerOffset );
	Matrix3x4_VectorTransform( g_studio.rotationmatrix, centerOffset, origin );
	return true;
}

static void R_StudioEntityDynamicLight( cl_entity_t *entity, alight_t *lighting, qboolean drawWorld, double time, vec3_t lightspot, vec3_t lightvec )
{
	vec3_t sampleOrigin;
	if( R_StudioGetScalarLightingOrigin( entity, sampleOrigin ))
		R_EntityDynamicLightAtOrigin( entity, lighting, drawWorld, time, lightspot, lightvec, sampleOrigin );
	else
		R_EntityDynamicLight( entity, lighting, drawWorld, time, lightspot, lightvec );
}

static void R_StudioAmbientGridQueueAround( const vec3_t origin );

static void R_StudioAmbientCollect( cl_entity_t *entity )
{
	if( !g_studioAmbientCollecting || !entity || g_studioAmbientVisibleCount >= STUDIO_AMBIENT_VISIBLE_COUNT )
		return;

	const int index = R_StudioAmbientCacheIndex( entity );
	if( index < 0 )
		return;

	cached_ambient_cube_t *cache = &g_studioAmbientCache[index];
	if( cache->lastSeenFrame == (uint)tr.framecount )
		return;

	vec3_t entityOrigin, sampleOrigin, mins, maxs, centerOffset;
	float radius;
	R_StudioAmbientEntityBounds( entity, mins, maxs, &radius );
	Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, entityOrigin );
	VectorAdd( mins, maxs, centerOffset );
	VectorScale( centerOffset, 0.5f, centerOffset );
	// Match the studio renderer's real entity transform (including its
	// GoldSrc pitch correction and viewmodel handedness) for the bounds center.
	Matrix3x4_VectorTransform( g_studio.rotationmatrix, centerOffset, sampleOrigin );

	// The viewmodel is sampled from the camera, not its weapon-model origin.
	if( entity == tr.viewent )
	{
		VectorCopy( RI.rvp.vieworigin, entityOrigin );
		VectorCopy( RI.rvp.vieworigin, sampleOrigin );
	}

	const int modelIndex = entity->curstate.modelindex;
	if( cache->model != entity->model ||
		cache->modelIndex != modelIndex ||
		cache->generation != entity->renderGeneration )
	{
		memset( cache, 0, sizeof( *cache ));
		cache->model = entity->model;
		cache->modelIndex = modelIndex;
		cache->generation = entity->renderGeneration;
	}
	else if( cache->seenMotion && g_studioAmbientNow < cache->lastSeenTime )
	{
		// Demo seeking/time rewinds invalidate temporal blends just like a
		// teleport; the next scheduled point sample will snap the cube.
		cache->flags &= ~( STUDIO_AMBIENT_VALID | STUDIO_AMBIENT_ANIMATED |
			STUDIO_AMBIENT_STATIC | STUDIO_AMBIENT_TELEPORT | STUDIO_AMBIENT_FAR_LOD );
		cache->validMask = 0;
		cache->spatialMask = 0;
		cache->animatedMask = 0;
		cache->sampledAxisMask = 0;
		cache->nextAxis = 0;
		cache->motionSpeed = 0.0f;
		cache->seenMotion = false;
	}

	/*
	 * Keep the articulated anchor in entity-local space. Client-owned ragdolls
	 * update their entity transform every frame, but their bone matrices are
	 * not saved through this renderer's R_StudioSaveBones path. Reconstruct
	 * the world-space pelvis anchor from the current entity transform instead
	 * of reusing the last world-space position captured before physics moved it.
	 */
	if(( entity->curstate.iuser4 == 1 || R_StudioHasClientRagdollPose( entity )) && cache->poseOriginValid )
	{
		Matrix3x4_VectorTransform( g_studio.rotationmatrix, cache->poseOriginLocal, sampleOrigin );
		VectorCopy( sampleOrigin, cache->poseOrigin );
	}

	float speed = 0.0f;
	if( cache->seenMotion )
	{
		vec3_t movement;
		VectorSubtract( entityOrigin, cache->lastSeenOrigin, movement );
		float moved = VectorLength( movement );
		float dt = (float)( g_studioAmbientNow - cache->lastSeenTime );
		dt = Q_max( dt, 0.001f );
		float angleDelta = Q_max(
			Q_max( R_StudioAmbientAngleDelta( entity->angles[0], cache->lastSeenAngles[0] ),
				R_StudioAmbientAngleDelta( entity->angles[1], cache->lastSeenAngles[1] )),
			R_StudioAmbientAngleDelta( entity->angles[2], cache->lastSeenAngles[2] ));
		float moveThreshold = Q_max( radius * 0.001f, 0.05f );

		if( moved > moveThreshold || angleDelta > 0.1f )
		{
			cache->motionSpeed = moved / dt;
			cache->lastMotionTime = g_studioAmbientNow;
			cache->flags &= ~STUDIO_AMBIENT_STATIC;
			if( moved > radius * 4.0f + 1.0f )
				cache->flags |= STUDIO_AMBIENT_TELEPORT;
		}
		else
		{
			cache->motionSpeed *= expf( -4.0f * R_StudioAmbientClamp( dt, 0.0f, 1.0f ));
			if( g_studioAmbientNow - cache->lastMotionTime > 0.25 )
				cache->flags |= STUDIO_AMBIENT_STATIC;
		}
	}
	else
	{
		cache->firstVisibleTime = g_studioAmbientNow;
		cache->lastMotionTime = g_studioAmbientNow;
		cache->seenMotion = true;
		cache->flags &= ~STUDIO_AMBIENT_STATIC;
	}
	speed = cache->motionSpeed;
	VectorCopy( entityOrigin, cache->lastSeenOrigin );
	VectorCopy( entity->angles, cache->lastSeenAngles );
	cache->lastSeenTime = g_studioAmbientNow;
	cache->lastSeenFrame = tr.framecount;

	cache->boundsRadius = radius;
	cache->rayOffset = Q_max( radius * 0.08f, 0.1f );
	cache->rayLength = Q_max( radius * 6.0f, cache->rayOffset * 2.0f );

	/* A point fallback belongs to the position where it was sampled. Do not
	 * reuse it after the articulated anchor has moved into another lighting
	 * region; directional samples remain independently valid while refreshed. */
	if( cache->fallbackValid )
	{
		vec3_t fallbackMovement;
		VectorSubtract( sampleOrigin, cache->fallbackOrigin, fallbackMovement );
		if( VectorLength( fallbackMovement ) > Q_max( cache->rayOffset * 2.0f, 4.0f ))
		{
			cache->fallbackValid = false;
			cache->fallbackAnimated = false;
			VectorClear( cache->fallbackColor );
			VectorClear( cache->fallbackOrigin );
			if( !cache->validMask && !cache->spatialMask )
				cache->flags &= ~( STUDIO_AMBIENT_VALID | STUDIO_AMBIENT_ANIMATED | STUDIO_AMBIENT_STATIC );
		}
	}

	if( cache->flags & STUDIO_AMBIENT_VALID )
	{
		vec3_t sampleMovement;
		VectorSubtract( sampleOrigin, cache->lastSampleOrigin, sampleMovement );
		if( VectorLength( sampleMovement ) > radius * 4.0f + 1.0f )
			cache->flags |= STUDIO_AMBIENT_TELEPORT;
	}
	VectorCopy( sampleOrigin, cache->sampleOrigin );
	/* The inward ray correction target must follow the current entity root. */
	VectorCopy( entityOrigin, cache->entityOrigin );

	vec3_t toViewer;
	VectorSubtract( sampleOrigin, RI.rvp.vieworigin, toViewer );
	float distance = VectorLength( toViewer );
	float farDistance = r_studio_ambient_far_dist.value;
	qboolean farLod = farDistance > 0.0f && distance > farDistance;
	if( farLod )
		g_studioAmbientFarLod++;
	else if( cache->flags & STUDIO_AMBIENT_FAR_LOD )
	{
		// A formerly distant point-sampled cube becomes eligible for the six
		// directional refinements again when it enters the near LOD.
		cache->sampledAxisMask = 0;
		cache->flags &= ~STUDIO_AMBIENT_FAR_LOD;
	}

	studio_ambient_candidate_t *candidate = &g_studioAmbientVisible[g_studioAmbientVisibleCount++];
	candidate->entity = entity;
	candidate->cacheIndex = index;
	candidate->distance = distance;
	candidate->radius = radius;
	candidate->speed = Q_max( speed, VectorLength( entity->curstate.velocity ));
	candidate->farLod = farLod;

	float age = ( cache->flags & STUDIO_AMBIENT_VALID ) ?
		(float)( g_studioAmbientNow - cache->sampleTime ) :
		(float)( g_studioAmbientNow - cache->firstVisibleTime );
	if( cache->sampledAxisMask != STUDIO_AMBIENT_ALL_AXES )
		age += 8.0f;
	float screenFactor = radius / ( distance + radius + 1.0f );
	float velocityFactor = R_StudioAmbientClamp( candidate->speed / 200.0f, 0.0f, 3.0f );
	// The age multiplier has a nonzero floor, so bounded screen/velocity
	// factors can never permanently starve a visible cache entry.
	candidate->score = age * ( 0.25f + screenFactor * 4.0f ) * ( 1.0f + velocityFactor );
	if( farLod )
		candidate->score *= 0.15f;
	else if( r_studio_ambient_grid.value )
		R_StudioAmbientGridQueueAround( cache->sampleOrigin );
}

/*
 * Sparse exact-position runtime probe grid.
 *
 * The eight-corner interpolation and invalid-probe weight renormalization are
 * adapted from Id Software's Quake III Arena R_SetupEntityLightingGrid() in
 * code/renderergl1/tr_light.c (Copyright (C) 1999-2005 Id Software, Inc.;
 * GNU GPL version 2 or, at your option, any later version).
 *
 * GoldSrc BSP v30 has no Quake III baked light-grid lump. Xash queues the exact
 * lattice nodes needed by visible studio entities and samples each node with
 * direct BSP light queries under the existing per-frame ambient trace budget.
 */
static uint R_StudioAmbientGridHashKey( int x, int y, int z )
{
	uint hash = (uint)x * 73856093u;
	hash ^= (uint)y * 19349663u;
	hash ^= (uint)z * 83492791u;
	return hash & ( STUDIO_AMBIENT_GRID_HASH_SIZE - 1 );
}

static void R_StudioAmbientGridResetCache( void )
{
	memset( g_studioAmbientGridCache, 0, sizeof( g_studioAmbientGridCache ));
	memset( g_studioAmbientGridHash, 0, sizeof( g_studioAmbientGridHash ));
	g_studioAmbientGridSpacingCurrent = 0.0f;
	g_studioAmbientGridEntries = 0;
}

static void R_StudioAmbientGridEnsureSpacing( float spacing )
{
	if( g_studioAmbientGridSpacingCurrent <= 0.0f ||
		fabsf( g_studioAmbientGridSpacingCurrent - spacing ) > 0.01f )
	{
		R_StudioAmbientGridResetCache();
		g_studioAmbientGridSpacingCurrent = spacing;
	}
}

static void R_StudioAmbientGridRebuildHash( void )
{
	memset( g_studioAmbientGridHash, 0, sizeof( g_studioAmbientGridHash ));

	for( int i = 0; i < STUDIO_AMBIENT_GRID_COUNT; ++i )
	{
		studio_ambient_grid_probe_t *entry = &g_studioAmbientGridCache[i];
		if( !entry->used )
			continue;

		uint slot = R_StudioAmbientGridHashKey( entry->coord[0], entry->coord[1], entry->coord[2] );
		for( int probe = 0; probe < STUDIO_AMBIENT_GRID_HASH_SIZE; ++probe )
		{
			if( !g_studioAmbientGridHash[slot] )
			{
				g_studioAmbientGridHash[slot] = i + 1;
				break;
			}
			slot = ( slot + 1 ) & ( STUDIO_AMBIENT_GRID_HASH_SIZE - 1 );
		}
	}
}

static void R_StudioAmbientGridInsertHash( int index )
{
	studio_ambient_grid_probe_t *entry = &g_studioAmbientGridCache[index];
	uint slot = R_StudioAmbientGridHashKey( entry->coord[0], entry->coord[1], entry->coord[2] );

	for( int probe = 0; probe < STUDIO_AMBIENT_GRID_HASH_SIZE; ++probe )
	{
		if( !g_studioAmbientGridHash[slot] )
		{
			g_studioAmbientGridHash[slot] = index + 1;
			return;
		}
		slot = ( slot + 1 ) & ( STUDIO_AMBIENT_GRID_HASH_SIZE - 1 );
	}
}

static studio_ambient_grid_probe_t *R_StudioAmbientGridFind( model_t *worldModel, const int coord[3] )
{
	if( !worldModel )
		return NULL;

	uint slot = R_StudioAmbientGridHashKey( coord[0], coord[1], coord[2] );
	for( int probe = 0; probe < STUDIO_AMBIENT_GRID_HASH_SIZE; ++probe )
	{
		const int stored = g_studioAmbientGridHash[slot];
		if( !stored )
			return NULL;

		studio_ambient_grid_probe_t *entry = &g_studioAmbientGridCache[stored - 1];
		if( entry->used && entry->worldModel == worldModel &&
			entry->coord[0] == coord[0] && entry->coord[1] == coord[1] && entry->coord[2] == coord[2] )
		{
			entry->lastUsedTime = g_studioAmbientNow;
			return entry;
		}

		slot = ( slot + 1 ) & ( STUDIO_AMBIENT_GRID_HASH_SIZE - 1 );
	}
	return NULL;
}

static studio_ambient_grid_probe_t *R_StudioAmbientGridFindOrAlloc( model_t *worldModel, const int coord[3], float spacing )
{
	studio_ambient_grid_probe_t *entry = R_StudioAmbientGridFind( worldModel, coord );
	if( entry )
		return entry;

	int selected = -1;
	int freeSlot = -1;
	int oldestSlot = -1;
	double oldestTime = 1.0e30;

	for( int i = 0; i < STUDIO_AMBIENT_GRID_COUNT; ++i )
	{
		studio_ambient_grid_probe_t *candidate = &g_studioAmbientGridCache[i];
		if( !candidate->used )
		{
			if( freeSlot < 0 )
				freeSlot = i;
			continue;
		}
		if( candidate->lastUsedTime < oldestTime )
		{
			oldestTime = candidate->lastUsedTime;
			oldestSlot = i;
		}
	}

	selected = freeSlot >= 0 ? freeSlot : oldestSlot;
	if( selected < 0 )
		return NULL;

	entry = &g_studioAmbientGridCache[selected];
	const qboolean replacing = entry->used;
	if( !replacing )
		g_studioAmbientGridEntries++;
	memset( entry, 0, sizeof( *entry ));
	for( int axis = 0; axis < 3; ++axis )
	{
		entry->coord[axis] = coord[axis];
		entry->origin[axis] = coord[axis] * spacing;
	}
	entry->worldModel = worldModel;
	entry->lastUsedTime = g_studioAmbientNow;
	entry->used = true;
	if( replacing )
		R_StudioAmbientGridRebuildHash();
	else
		R_StudioAmbientGridInsertHash( selected );
	return entry;
}

static void R_StudioAmbientGridQueueAround( const vec3_t origin )
{
	if( !r_studio_ambient_grid.value || !origin || !tr.worldmodel || !tr.worldmodel->nodes )
		return;

	const float spacing = Q_min( 4096.0f, Q_max( 32.0f, r_studio_ambient_grid_spacing.value ));
	R_StudioAmbientGridEnsureSpacing( spacing );

	int base[3];
	float fraction[3];
	for( int axis = 0; axis < 3; ++axis )
	{
		const float gridPosition = origin[axis] / spacing;
		base[axis] = (int)floorf( gridPosition );
		fraction[axis] = gridPosition - base[axis];
	}

	for( int corner = 0; corner < 8; ++corner )
	{
		int coord[3];
		float factor = 1.0f;
		for( int axis = 0; axis < 3; ++axis )
		{
			if( corner & ( 1 << axis ))
			{
				coord[axis] = base[axis] + 1;
				factor *= fraction[axis];
			}
			else
			{
				coord[axis] = base[axis];
				factor *= 1.0f - fraction[axis];
			}
		}
		if( factor <= 0.000001f )
			continue;

		studio_ambient_grid_probe_t *probe =
			R_StudioAmbientGridFindOrAlloc( tr.worldmodel, coord, spacing );
		if( probe )
		{
			probe->requestFrame = (uint)tr.framecount;
			probe->lastUsedTime = g_studioAmbientNow;
		}
	}
}

static void R_StudioAmbientSpatialStore( const cached_ambient_cube_t *cache, int axis, mleaf_t *leaf, const vec3_t color, qboolean animated )
{
	// The entity anchor can lie inside solid geometry even when the offset
	// directional ray starts in a valid leaf. Store against the leaf actually
	// used by the successful ray, not the unoffset sample origin.
	g_studioAmbientSpatialStoreCalls++;
	if( !r_studio_ambient_spatial_cache.value )
	{
		g_studioAmbientSpatialStoreDisabled++;
		return;
	}
	if( !tr.worldmodel || !tr.worldmodel->nodes )
	{
		g_studioAmbientSpatialStoreNoWorld++;
		return;
	}
	if( !leaf )
	{
		g_studioAmbientSpatialStoreNoLeaf++;
		return;
	}
	if( leaf->contents == CONTENTS_SOLID )
	{
		g_studioAmbientSpatialStoreSolidLeaf++;
		return;
	}

	const float mergeDistanceSquared =
		STUDIO_AMBIENT_SPATIAL_MERGE_DIST * STUDIO_AMBIENT_SPATIAL_MERGE_DIST;
	float nearestDistanceSquared = mergeDistanceSquared;
	int selected = -1;
	int freeSlot = -1;
	int oldestSlot = -1;
	double oldestTime = 1.0e30;

	for( int i = 0; i < STUDIO_AMBIENT_SPATIAL_CACHE_COUNT; ++i )
	{
		studio_ambient_spatial_sample_t *entry = &g_studioAmbientSpatialCache[i];
		if( !entry->used )
		{
			if( freeSlot < 0 )
				freeSlot = i;
			continue;
		}

		if( entry->lastUsedTime < oldestTime )
		{
			oldestTime = entry->lastUsedTime;
			oldestSlot = i;
		}

		if( entry->worldModel != tr.worldmodel || entry->leaf != leaf || entry->axis != axis )
			continue;

		vec3_t delta;
		VectorSubtract( cache->sampleOrigin, entry->origin, delta );
		const float distanceSquared = DotProduct( delta, delta );
		if( distanceSquared <= nearestDistanceSquared )
		{
			nearestDistanceSquared = distanceSquared;
			selected = i;
		}
	}

	if( selected < 0 )
	{
		selected = freeSlot >= 0 ? freeSlot : oldestSlot;
		if( selected < 0 )
		{
			g_studioAmbientSpatialStoreNoSlot++;
			return;
		}
		if( !g_studioAmbientSpatialCache[selected].used )
			g_studioAmbientSpatialEntries++;
	}

	studio_ambient_spatial_sample_t *entry = &g_studioAmbientSpatialCache[selected];
	VectorCopy( cache->sampleOrigin, entry->origin );
	VectorCopy( color, entry->color );
	entry->leaf = leaf;
	entry->worldModel = tr.worldmodel;
	entry->sampleTime = g_studioAmbientNow;
	entry->lastUsedTime = g_studioAmbientNow;
	entry->axis = axis;
	entry->animated = animated ? true : false;
	entry->used = true;
	g_studioAmbientSpatialStores++;
}

static qboolean R_StudioAmbientSpatialLookup( const cached_ambient_cube_t *cache, int axis, mleaf_t *leaf, vec3_t color, qboolean *animated )
{
	if( animated )
		*animated = false;
	if( !r_studio_ambient_spatial_cache.value || !tr.worldmodel || !tr.worldmodel->nodes ||
		!leaf || leaf->contents == CONTENTS_SOLID )
		return false;

	const float maximumDistance = Q_max( r_studio_ambient_spatial_dist.value, 0.0f );
	if( maximumDistance <= 0.0f )
		return false;

	int bestIndex[STUDIO_AMBIENT_SPATIAL_NEAREST];
	float bestDistanceSquared[STUDIO_AMBIENT_SPATIAL_NEAREST];
	for( int i = 0; i < STUDIO_AMBIENT_SPATIAL_NEAREST; ++i )
	{
		bestIndex[i] = -1;
		bestDistanceSquared[i] = 1.0e30f;
	}

	const float maximumDistanceSquared = maximumDistance * maximumDistance;
	const float staticAgeLimit = Q_max( 2.0f, r_studio_ambient_static_interval.value * 3.0f );

	for( int i = 0; i < STUDIO_AMBIENT_SPATIAL_CACHE_COUNT; ++i )
	{
		studio_ambient_spatial_sample_t *entry = &g_studioAmbientSpatialCache[i];
		if( !entry->used || entry->worldModel != tr.worldmodel ||
			entry->leaf != leaf || entry->axis != axis )
			continue;

		const double age = g_studioAmbientNow - entry->sampleTime;
		const double ageLimit = entry->animated ?
			STUDIO_AMBIENT_SPATIAL_ANIMATED_TTL : staticAgeLimit;
		if( age < 0.0 || age > ageLimit )
			continue;

		vec3_t delta;
		VectorSubtract( cache->sampleOrigin, entry->origin, delta );
		const float distanceSquared = DotProduct( delta, delta );
		if( distanceSquared > maximumDistanceSquared )
			continue;

		for( int slot = 0; slot < STUDIO_AMBIENT_SPATIAL_NEAREST; ++slot )
		{
			if( distanceSquared >= bestDistanceSquared[slot] )
				continue;

			for( int move = STUDIO_AMBIENT_SPATIAL_NEAREST - 1; move > slot; --move )
			{
				bestIndex[move] = bestIndex[move - 1];
				bestDistanceSquared[move] = bestDistanceSquared[move - 1];
			}
			bestIndex[slot] = i;
			bestDistanceSquared[slot] = distanceSquared;
			break;
		}
	}

	if( bestIndex[0] < 0 )
		return false;

	if( bestDistanceSquared[0] <= 1.0f )
	{
		studio_ambient_spatial_sample_t *entry = &g_studioAmbientSpatialCache[bestIndex[0]];
		VectorCopy( entry->color, color );
		if( animated )
			*animated = entry->animated;
		entry->lastUsedTime = g_studioAmbientNow;
		g_studioAmbientSpatialHits++;
		return true;
	}

	vec3_t accumulated = { 0.0f, 0.0f, 0.0f };
	float totalWeight = 0.0f;
	qboolean hasAnimatedSample = false;
	for( int slot = 0; slot < STUDIO_AMBIENT_SPATIAL_NEAREST; ++slot )
	{
		if( bestIndex[slot] < 0 )
			break;

		studio_ambient_spatial_sample_t *entry = &g_studioAmbientSpatialCache[bestIndex[slot]];
		const float weight = 1.0f / ( bestDistanceSquared[slot] + 16.0f );
		for( int channel = 0; channel < 3; ++channel )
			accumulated[channel] += entry->color[channel] * weight;
		totalWeight += weight;
		hasAnimatedSample = hasAnimatedSample || entry->animated;
		entry->lastUsedTime = g_studioAmbientNow;
	}

	if( totalWeight <= 0.0f )
		return false;

	VectorScale( accumulated, 1.0f / totalWeight, color );
	if( animated )
		*animated = hasAnimatedSample;
	g_studioAmbientSpatialHits++;
	return true;
}

static qboolean R_StudioAmbientPrepareRay( const cached_ambient_cube_t *cache, int axis, vec3_t start, mleaf_t **rayLeaf )
{
	if( rayLeaf )
		*rayLeaf = NULL;
	VectorMA( cache->sampleOrigin, cache->rayOffset, g_studioAmbientDirections[axis], start );

	if( tr.worldmodel && tr.worldmodel->nodes )
	{
		mleaf_t *leaf = gEngfuncs.Mod_PointInLeaf( start, tr.worldmodel->nodes, tr.worldmodel );
		if( leaf && leaf->contents == CONTENTS_SOLID )
		{
			vec3_t towardOrigin;
			VectorSubtract( cache->entityOrigin, start, towardOrigin );
			float length = VectorNormalizeLength2( towardOrigin, towardOrigin );
			if( length > 0.0f )
			{
				VectorMA( start, Q_min( length, cache->boundsRadius * 0.5f ), towardOrigin, start );
				leaf = gEngfuncs.Mod_PointInLeaf( start, tr.worldmodel->nodes, tr.worldmodel );
			}
			if( leaf && leaf->contents == CONTENTS_SOLID )
			{
				if( rayLeaf )
					*rayLeaf = leaf;
				return false;
			}
		}
		if( rayLeaf )
			*rayLeaf = leaf;
	}

	return true;
}

static qboolean R_StudioAmbientGridAxisNeedsSample(
	const studio_ambient_grid_probe_t *probe, int axis, double staticAgeLimit )
{
	const uint axisBit = BIT( axis );
	if( !( probe->attemptedMask & axisBit ))
		return true;

	const double age = g_studioAmbientNow - probe->sampleTime[axis];
	const double ageLimit = ( probe->validMask & axisBit ) && ( probe->animatedMask & axisBit ) ?
		STUDIO_AMBIENT_SPATIAL_ANIMATED_TTL : staticAgeLimit;
	return age < 0.0 || age > ageLimit;
}

static int R_StudioAmbientGridUpdate( int workBudget )
{
	if( !r_studio_ambient_grid.value || workBudget <= 0 ||
		!tr.worldmodel || !tr.worldmodel->nodes )
		return 0;

	const float spacing = Q_min( 4096.0f, Q_max( 32.0f, r_studio_ambient_grid_spacing.value ));
	const double staticAgeLimit = Q_max( 2.0, r_studio_ambient_static_interval.value * 3.0 );
	const float rayOffset = Q_max( spacing * 0.02f, 0.1f );
	const float boundsRadius = spacing * 0.25f;
	const float rayLength = Q_max( spacing * 1.5f, rayOffset * 2.0f );
	int workUsed = 0;
	int tracesUsed = 0;

	while( workUsed < workBudget )
	{
		int selected = -1;
		int selectedAxis = -1;
		double newestRequest = -1.0e30;

		for( int i = 0; i < STUDIO_AMBIENT_GRID_COUNT; ++i )
		{
			studio_ambient_grid_probe_t *candidate = &g_studioAmbientGridCache[i];
			if( !candidate->used || candidate->worldModel != tr.worldmodel ||
				candidate->requestFrame != (uint)tr.framecount )
				continue;

			int axis = -1;
			for( int offset = 0; offset < STUDIO_AMBIENT_AXES; ++offset )
			{
				const int testAxis = ( candidate->nextAxis + offset ) % STUDIO_AMBIENT_AXES;
				if( R_StudioAmbientGridAxisNeedsSample( candidate, testAxis, staticAgeLimit ))
				{
					axis = testAxis;
					break;
				}
			}
			if( axis < 0 )
				continue;

			if( selected < 0 || candidate->lastUsedTime > newestRequest )
			{
				selected = i;
				selectedAxis = axis;
				newestRequest = candidate->lastUsedTime;
			}
		}

		if( selected < 0 )
			break;

		studio_ambient_grid_probe_t *probe = &g_studioAmbientGridCache[selected];
		const int axis = selectedAxis;
		const uint axisBit = BIT( axis );
		probe->nextAxis = ( axis + 1 ) % STUDIO_AMBIENT_AXES;
		probe->attemptedMask |= axisBit;
		probe->validMask &= ~axisBit;
		probe->animatedMask &= ~axisBit;
		probe->leaf[axis] = NULL;
		probe->sampleTime[axis] = g_studioAmbientNow;
		probe->lastUsedTime = g_studioAmbientNow;
		workUsed++;

		cached_ambient_cube_t rayCache;
		memset( &rayCache, 0, sizeof( rayCache ));
		VectorCopy( probe->origin, rayCache.sampleOrigin );
		VectorCopy( probe->origin, rayCache.entityOrigin );
		rayCache.rayOffset = rayOffset;
		rayCache.boundsRadius = boundsRadius;
		rayCache.rayLength = rayLength;

		vec3_t start;
		mleaf_t *rayLeaf = NULL;
		if( !R_StudioAmbientPrepareRay( &rayCache, axis, start, &rayLeaf ) ||
			!rayLeaf || rayLeaf->contents == CONTENTS_SOLID )
			continue;

		colorVec sample;
		qboolean animated = false;
		tracesUsed++;
		if( R_LightSampleDir( start, g_studioAmbientDirections[axis], rayLength, &sample, &animated ))
		{
			R_StudioAmbientToLinear( sample, probe->cube[axis] );
			probe->leaf[axis] = rayLeaf;
			probe->validMask |= axisBit;
			if( animated )
				probe->animatedMask |= axisBit;
		}
	}

	g_studioAmbientGridTraces += tracesUsed;
	return tracesUsed;
}

static int R_StudioAmbientTraceAxis( cached_ambient_cube_t *cache, int axis, vec3_t color, qboolean *animated, qboolean *traced )
{
	if( animated )
		*animated = false;
	if( traced )
		*traced = false;

	vec3_t start;
	mleaf_t *rayLeaf = NULL;
	if( !R_StudioAmbientPrepareRay( cache, axis, start, &rayLeaf ))
	{
		qboolean fallbackValid = false;
		qboolean fallbackAnimated = false;
		if( traced )
			*traced = true;
		colorVec point = R_LightPointEx( cache->sampleOrigin, &fallbackValid, &fallbackAnimated );
		if( !fallbackValid )
			return 0;
		R_StudioAmbientToLinear( point, color );
		if( animated ) *animated = fallbackAnimated;
		return 2; // valid point fallback, not a valid directional ray
	}

	if( R_StudioAmbientSpatialLookup( cache, axis, rayLeaf, color, animated ))
		return 3; // interpolated from recent, same-ray-leaf BSP samples

	colorVec sample;
	if( traced )
		*traced = true;
	if( R_LightSampleDir( start, g_studioAmbientDirections[axis], cache->rayLength, &sample, animated ))
	{
		R_StudioAmbientToLinear( sample, color );
		R_StudioAmbientSpatialStore( cache, axis, rayLeaf, color, animated ? *animated : false );
		return 1;
	}
	return 0;
}

static void R_StudioAmbientAverageValid( const cached_ambient_cube_t *cache, int excludedAxis, vec3_t average )
{
	VectorClear( average );
	int count = 0;
	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; axis++ )
	{
		if( axis == excludedAxis || !( ( cache->validMask | cache->spatialMask ) & BIT( axis )))
			continue;
		VectorAdd( average, cache->cube[axis], average );
		count++;
	}
	if( count )
		VectorScale( average, 1.0f / count, average );
	else if( cache->fallbackValid )
		VectorCopy( cache->fallbackColor, average );
	else
		VectorClear( average );
}

static int R_StudioAmbientSampleAxis( cached_ambient_cube_t *cache, int axis, double now, qboolean snap )
{
	vec3_t fresh, target, result;
	qboolean animated = false;
	qboolean traced = false;
	int status = R_StudioAmbientTraceAxis( cache, axis, fresh, &animated, &traced );

	if( status == 2 )
	{
		VectorCopy( fresh, cache->fallbackColor );
		VectorCopy( cache->sampleOrigin, cache->fallbackOrigin );
		cache->fallbackValid = true;
		cache->fallbackAnimated = animated;
	}

	cache->sampledAxisMask |= BIT( axis );
	cache->flags &= ~STUDIO_AMBIENT_FAR_LOD;
	if( status == 1 )
	{
		cache->validMask |= BIT( axis );
		cache->spatialMask &= ~BIT( axis );
		VectorCopy( fresh, target );
		if( animated )
			cache->animatedMask |= BIT( axis );
		else
			cache->animatedMask &= ~BIT( axis );
	}
	else if( status == 3 )
	{
		cache->validMask &= ~BIT( axis );
		cache->spatialMask |= BIT( axis );
		VectorCopy( fresh, target );
		if( animated )
			cache->animatedMask |= BIT( axis );
		else
			cache->animatedMask &= ~BIT( axis );
	}
	else if( status == 2 )
	{
		// The start point was still solid after the inward nudge. Keep the
		// explicit R_LightPoint fallback for this direction.
		cache->validMask &= ~BIT( axis );
		cache->spatialMask &= ~BIT( axis );
		VectorCopy( fresh, target );
		if( animated )
			cache->animatedMask |= BIT( axis );
		else
			cache->animatedMask &= ~BIT( axis );
	}
	else
	{
		cache->validMask &= ~BIT( axis );
		cache->spatialMask &= ~BIT( axis );
		R_StudioAmbientAverageValid( cache, axis, target );
		if( cache->fallbackAnimated )
			cache->animatedMask |= BIT( axis );
		else
			cache->animatedMask &= ~BIT( axis );
	}

	float dt = R_StudioAmbientClamp( (float)( now - cache->axisSampleTime[axis] ), 0.0f, 1.0f );
	float blend = snap ? 1.0f : 1.0f - expf( -8.0f * dt );
	VectorLerp( cache->cube[axis], blend, target, result );
	VectorCopy( result, cache->cube[axis] );
	cache->axisSampleTime[axis] = now;
	cache->sampleTime = now;
	VectorCopy( cache->sampleOrigin, cache->lastSampleOrigin );
	if( cache->validMask || cache->spatialMask || cache->fallbackValid )
		cache->flags |= STUDIO_AMBIENT_VALID;
	else
		cache->flags &= ~( STUDIO_AMBIENT_VALID | STUDIO_AMBIENT_STATIC );
	if( cache->animatedMask )
		cache->flags |= STUDIO_AMBIENT_ANIMATED;
	else
		cache->flags &= ~STUDIO_AMBIENT_ANIMATED;

	return traced ? 1 : 0;
}

static int R_StudioAmbientSampleAll( cached_ambient_cube_t *cache, double now, qboolean snap )
{
	vec3_t fresh[STUDIO_AMBIENT_AXES];
	int status[STUDIO_AMBIENT_AXES];
	uint validMask = 0;
	uint spatialMask = 0;
	uint fallbackMask = 0;
	uint animatedMask = 0;
	int tracesUsed = 0;

	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; axis++ )
	{
		qboolean animated = false;
		qboolean traced = false;
		status[axis] = R_StudioAmbientTraceAxis( cache, axis, fresh[axis], &animated, &traced );
		if( traced )
			tracesUsed++;
		if( status[axis] == 1 )
		{
			validMask |= BIT( axis );
			if( animated ) animatedMask |= BIT( axis );
		}
		else if( status[axis] == 3 )
		{
			spatialMask |= BIT( axis );
			if( animated ) animatedMask |= BIT( axis );
		}
		else if( status[axis] == 2 )
		{
			fallbackMask |= BIT( axis );
			VectorCopy( fresh[axis], cache->fallbackColor );
			VectorCopy( cache->sampleOrigin, cache->fallbackOrigin );
			cache->fallbackValid = true;
			cache->fallbackAnimated = animated;
			if( animated ) animatedMask |= BIT( axis );
		}
	}

	vec3_t average = { 0.0f, 0.0f, 0.0f };
	int validCount = 0;
	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; axis++ )
	{
		if(( validMask | spatialMask ) & BIT( axis ))
		{
			VectorAdd( average, fresh[axis], average );
			validCount++;
		}
	}
	if( validCount )
		VectorScale( average, 1.0f / validCount, average );
	else if( cache->fallbackValid )
		VectorCopy( cache->fallbackColor, average );
	else
		VectorClear( average );

	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; axis++ )
	{
		vec3_t target, result;
		if(( validMask | spatialMask ) & BIT( axis ))
			VectorCopy( fresh[axis], target );
		else if( fallbackMask & BIT( axis ))
			VectorCopy( fresh[axis], target );
		else
		{
			VectorCopy( average, target );
			if( cache->fallbackAnimated )
				animatedMask |= BIT( axis );
		}
		float dt = R_StudioAmbientClamp( (float)( now - cache->axisSampleTime[axis] ), 0.0f, 1.0f );
		float blend = snap ? 1.0f : 1.0f - expf( -8.0f * dt );
		VectorLerp( cache->cube[axis], blend, target, result );
		VectorCopy( result, cache->cube[axis] );
		cache->axisSampleTime[axis] = now;
	}
	cache->validMask = validMask;
	cache->spatialMask = spatialMask;
	cache->animatedMask = animatedMask;
	cache->sampledAxisMask = STUDIO_AMBIENT_ALL_AXES;
	cache->flags &= ~STUDIO_AMBIENT_FAR_LOD;
	cache->sampleTime = now;
	VectorCopy( cache->sampleOrigin, cache->lastSampleOrigin );
	if( validMask || spatialMask || fallbackMask || cache->fallbackValid )
		cache->flags |= STUDIO_AMBIENT_VALID;
	else
		cache->flags &= ~( STUDIO_AMBIENT_VALID | STUDIO_AMBIENT_STATIC );
	if( animatedMask )
		cache->flags |= STUDIO_AMBIENT_ANIMATED;
	else
		cache->flags &= ~STUDIO_AMBIENT_ANIMATED;

	return tracesUsed;
}

void R_StudioAmbientReset( void )
{
	memset( g_studioAmbientCache, 0, sizeof( g_studioAmbientCache ));
	memset( g_studioAmbientSpatialCache, 0, sizeof( g_studioAmbientSpatialCache ));
	R_StudioAmbientGridResetCache();
	g_studioAmbientSpatialEntries = 0;
	memset( g_studioLightingLastDumpTime, 0, sizeof( g_studioLightingLastDumpTime ));
	memset( g_studioLightingLastDrawDumpTime, 0, sizeof( g_studioLightingLastDrawDumpTime ));
	memset( g_studioLightingLastSetupDumpTime, 0, sizeof( g_studioLightingLastSetupDumpTime ));
	g_studioAmbientVisibleCount = 0;
	g_studioAmbientTested = 0;
	g_studioAmbientCulled = 0;
	g_studioAmbientStaticSkipped = 0;
	g_studioAmbientFarLod = 0;
	g_studioAmbientTraces = 0;
	g_studioAmbientSampled = 0;
	g_studioAmbientSpatialHits = 0;
	g_studioAmbientSpatialStores = 0;
	g_studioAmbientSpatialStoreCalls = 0;
	g_studioAmbientSpatialStoreDisabled = 0;
	g_studioAmbientSpatialStoreNoWorld = 0;
	g_studioAmbientSpatialStoreNoLeaf = 0;
	g_studioAmbientSpatialStoreSolidLeaf = 0;
	g_studioAmbientSpatialStoreNoSlot = 0;
	g_studioAmbientGridHits = 0;
	g_studioAmbientGridMisses = 0;
	g_studioAmbientGridTraces = 0;
	g_studioAmbientCollecting = false;
	g_studioAmbientNow = 0.0;
}

void R_StudioAmbientBeginFrame( void )
{
	g_studioAmbientVisibleCount = 0;
	g_studioAmbientTested = 0;
	g_studioAmbientCulled = 0;
	g_studioAmbientStaticSkipped = 0;
	g_studioAmbientFarLod = 0;
	g_studioAmbientTraces = 0;
	g_studioAmbientSampled = 0;
	g_studioAmbientSpatialHits = 0;
	g_studioAmbientSpatialStores = 0;
	g_studioAmbientSpatialStoreCalls = 0;
	g_studioAmbientSpatialStoreDisabled = 0;
	g_studioAmbientSpatialStoreNoWorld = 0;
	g_studioAmbientSpatialStoreNoLeaf = 0;
	g_studioAmbientSpatialStoreSolidLeaf = 0;
	g_studioAmbientSpatialStoreNoSlot = 0;
	g_studioAmbientGridHits = 0;
	g_studioAmbientGridMisses = 0;
	g_studioAmbientGridTraces = 0;
	g_studioAmbientNow = FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) ? gp_cl->time : gp_host->realtime;
	g_studioAmbientCollecting = true;
}

static void R_StudioAmbientDrawDebug( void )
{
	if( !r_studio_lighting_debug.value || !g_studioAmbientVisibleCount )
		return;

	TriBegin( TRI_LINES );
	for( int i = 0; i < g_studioAmbientVisibleCount; i++ )
	{
		const studio_ambient_candidate_t *candidate = &g_studioAmbientVisible[i];
		const cached_ambient_cube_t *cache = &g_studioAmbientCache[candidate->cacheIndex];
		if( !( cache->flags & STUDIO_AMBIENT_VALID ))
			continue;
		for( int axis = 0; axis < STUDIO_AMBIENT_AXES; axis++ )
		{
			vec3_t start, end;
			VectorMA( cache->sampleOrigin, cache->rayOffset, g_studioAmbientDirections[axis], start );
			VectorMA( cache->sampleOrigin, cache->rayLength, g_studioAmbientDirections[axis], end );
			TriColor4f(
				sqrtf( cache->cube[axis][0] ),
				sqrtf( cache->cube[axis][1] ),
				sqrtf( cache->cube[axis][2] ),
				1.0f
			);
			TriVertex3fv( start );
			TriVertex3fv( end );
		}
	}
	TriEnd();
}

void R_StudioAmbientUpdate( void )
{
	g_studioAmbientCollecting = false;
	int budget = (int)R_StudioAmbientClamp( r_studio_ambient_budget.value, 0.0f, 64.0f );
	int gridBudget = 0;
	if( r_studio_ambient_grid.value && budget >= 4 )
	{
		gridBudget = Q_min( 4, Q_max( 1, budget / 4 ));
		budget -= gridBudget;
	}
	float staticInterval = Q_max( r_studio_ambient_static_interval.value, 0.1f );
	float staleThreshold = Q_max( 2.0f, staticInterval * 3.0f );
	studio_ambient_selection_t selected[STUDIO_AMBIENT_TOPK_MAX];
	int selectedCount = 0;
	int topK = Q_min( budget, STUDIO_AMBIENT_TOPK_MAX );

	for( int i = 0; i < g_studioAmbientVisibleCount; i++ )
	{
		studio_ambient_candidate_t *candidate = &g_studioAmbientVisible[i];
		cached_ambient_cube_t *cache = &g_studioAmbientCache[candidate->cacheIndex];
		float age = ( cache->flags & STUDIO_AMBIENT_VALID ) ?
			(float)( g_studioAmbientNow - cache->sampleTime ) :
			(float)( g_studioAmbientNow - cache->firstVisibleTime ) + 8.0f;

		if(( cache->flags & STUDIO_AMBIENT_VALID ) &&
			cache->sampledAxisMask == STUDIO_AMBIENT_ALL_AXES &&
			( cache->flags & STUDIO_AMBIENT_STATIC ) &&
			!( cache->flags & STUDIO_AMBIENT_ANIMATED ) &&
			age < staticInterval )
		{
			g_studioAmbientStaticSkipped++;
			continue;
		}
		if( candidate->farLod && ( cache->flags & STUDIO_AMBIENT_VALID ) &&
			age < Q_max( 1.0f, staticInterval ))
			continue;
		if( topK <= 0 )
			continue;

		int insertAt = selectedCount;
		if( insertAt >= topK )
		{
			if( candidate->score <= selected[topK - 1].score )
				continue;
			insertAt = topK - 1;
		}
		else selectedCount++;

		while( insertAt > 0 && selected[insertAt - 1].score < candidate->score )
		{
			if( insertAt < topK )
				selected[insertAt] = selected[insertAt - 1];
			insertAt--;
		}
		selected[insertAt].candidateIndex = i;
		selected[insertAt].score = candidate->score;
	}

	int fullFills = 0;
	for( int i = 0; i < selectedCount && budget > 0; i++ )
	{
		studio_ambient_candidate_t *candidate =
			&g_studioAmbientVisible[selected[i].candidateIndex];
		cached_ambient_cube_t *cache = &g_studioAmbientCache[candidate->cacheIndex];
		float age = ( cache->flags & STUDIO_AMBIENT_VALID ) ?
			(float)( g_studioAmbientNow - cache->sampleTime ) :
			(float)( g_studioAmbientNow - cache->firstVisibleTime ) + 8.0f;
		qboolean snap = !( cache->flags & STUDIO_AMBIENT_VALID ) ||
			( cache->flags & STUDIO_AMBIENT_TELEPORT ) || age > staleThreshold;

		if( candidate->farLod )
		{
			if( snap )
			{
				if( budget < 1 ) continue;
				R_StudioAmbientPointCube( cache, cache->sampleOrigin, g_studioAmbientNow, true );
				cache->sampledAxisMask = STUDIO_AMBIENT_ALL_AXES;
				cache->flags |= STUDIO_AMBIENT_FAR_LOD;
				budget--;
				g_studioAmbientTraces++;
				g_studioAmbientSampled++;
				cache->flags &= ~STUDIO_AMBIENT_TELEPORT;
			}
			else if( age >= Q_max( 1.0f, staticInterval ))
			{
				if( budget < 1 ) continue;
				R_StudioAmbientPointCube( cache, cache->sampleOrigin, g_studioAmbientNow, false );
				cache->sampledAxisMask = STUDIO_AMBIENT_ALL_AXES;
				cache->flags |= STUDIO_AMBIENT_FAR_LOD;
				budget--;
				g_studioAmbientTraces++;
				g_studioAmbientSampled++;
			}
			continue;
		}

		if( snap )
		{
			if( budget < 1 ) continue;
			R_StudioAmbientPointCube( cache, cache->sampleOrigin, g_studioAmbientNow, true );
			budget--;
			g_studioAmbientTraces++;
			if( budget >= 6 && fullFills < 2 )
			{
				const int tracesUsed = R_StudioAmbientSampleAll( cache, g_studioAmbientNow, true );
				budget -= tracesUsed;
				g_studioAmbientTraces += tracesUsed;
				fullFills++;
			}
			g_studioAmbientSampled++;
			cache->flags &= ~STUDIO_AMBIENT_TELEPORT;
			continue;
		}

		if(( cache->flags & STUDIO_AMBIENT_STATIC ) &&
			age >= staticInterval && budget >= 6 && fullFills < 2 )
		{
			const int tracesUsed = R_StudioAmbientSampleAll( cache, g_studioAmbientNow, false );
			budget -= tracesUsed;
			g_studioAmbientTraces += tracesUsed;
			fullFills++;
			g_studioAmbientSampled++;
			continue;
		}

		int axis = cache->nextAxis;
		const int tracesUsed = R_StudioAmbientSampleAxis( cache, axis, g_studioAmbientNow, false );
		cache->nextAxis = ( axis + 1 ) % STUDIO_AMBIENT_AXES;
		budget -= tracesUsed;
		g_studioAmbientTraces += tracesUsed;
		g_studioAmbientSampled++;
	}

	if( r_studio_ambient_grid.value )
	{
		// Give the grid its reserved share plus any entity-sampling budget left unused.
		const int gridTraces = R_StudioAmbientGridUpdate( gridBudget + budget );
		g_studioAmbientTraces += gridTraces;
	}

	g_studioAmbientCulled = Q_max( g_studioAmbientTested - g_studioAmbientVisibleCount, 0 );
	if( r_studio_lighting_debug.value )
	{
		gEngfuncs.Con_Printf(
			"[studio ambient] traces %d/%d, visible %d, culled %d, static-skipped %d, far-LOD %d, sampled %d, spatial-hits %d, spatial-stores %d, spatial-entries %d, grid-traces %d, grid-probes %d, grid-hits %d, grid-misses %d, store-calls %d, store-disabled %d, store-no-world %d, store-no-leaf %d, store-solid-leaf %d, store-no-slot %d\n",
			g_studioAmbientTraces,
			(int)r_studio_ambient_budget.value,
			g_studioAmbientVisibleCount,
			g_studioAmbientCulled,
			g_studioAmbientStaticSkipped,
			g_studioAmbientFarLod,
			g_studioAmbientSampled,
			g_studioAmbientSpatialHits,
			g_studioAmbientSpatialStores,
			g_studioAmbientSpatialEntries,
			g_studioAmbientGridTraces,
					g_studioAmbientGridEntries,
			g_studioAmbientGridHits,
			g_studioAmbientGridMisses,
			g_studioAmbientSpatialStoreCalls,
			g_studioAmbientSpatialStoreDisabled,
			g_studioAmbientSpatialStoreNoWorld,
			g_studioAmbientSpatialStoreNoLeaf,
			g_studioAmbientSpatialStoreSolidLeaf,
			g_studioAmbientSpatialStoreNoSlot
		);
		R_StudioAmbientDrawDebug();
	}
}

static void R_StudioComputeSkinMatrix( mstudioboneweight_t *boneweights, matrix3x4 result )
{
	int	numbones = 0;

	for( int i = 0; i < MAXSTUDIOBONEWEIGHTS; i++ )
	{
		if( boneweights->bone[i] != -1 )
			numbones++;
	}

	if( numbones == 4 )
	{
		vec4_t *boneMat0 = (vec4_t *)g_studio.worldtransform[boneweights->bone[0]];
		vec4_t *boneMat1 = (vec4_t *)g_studio.worldtransform[boneweights->bone[1]];
		vec4_t *boneMat2 = (vec4_t *)g_studio.worldtransform[boneweights->bone[2]];
		vec4_t *boneMat3 = (vec4_t *)g_studio.worldtransform[boneweights->bone[3]];
		float flWeight0 = boneweights->weight[0] / 255.0f;
		float flWeight1 = boneweights->weight[1] / 255.0f;
		float flWeight2 = boneweights->weight[2] / 255.0f;
		float flWeight3 = boneweights->weight[3] / 255.0f;
		float flTotal = flWeight0 + flWeight1 + flWeight2 + flWeight3;

		if( flTotal < 1.0f ) flWeight0 += 1.0f - flTotal;	// compensate rounding error

		result[0][0] = boneMat0[0][0] * flWeight0 + boneMat1[0][0] * flWeight1 + boneMat2[0][0] * flWeight2 + boneMat3[0][0] * flWeight3;
		result[0][1] = boneMat0[0][1] * flWeight0 + boneMat1[0][1] * flWeight1 + boneMat2[0][1] * flWeight2 + boneMat3[0][1] * flWeight3;
		result[0][2] = boneMat0[0][2] * flWeight0 + boneMat1[0][2] * flWeight1 + boneMat2[0][2] * flWeight2 + boneMat3[0][2] * flWeight3;
		result[0][3] = boneMat0[0][3] * flWeight0 + boneMat1[0][3] * flWeight1 + boneMat2[0][3] * flWeight2 + boneMat3[0][3] * flWeight3;
		result[1][0] = boneMat0[1][0] * flWeight0 + boneMat1[1][0] * flWeight1 + boneMat2[1][0] * flWeight2 + boneMat3[1][0] * flWeight3;
		result[1][1] = boneMat0[1][1] * flWeight0 + boneMat1[1][1] * flWeight1 + boneMat2[1][1] * flWeight2 + boneMat3[1][1] * flWeight3;
		result[1][2] = boneMat0[1][2] * flWeight0 + boneMat1[1][2] * flWeight1 + boneMat2[1][2] * flWeight2 + boneMat3[1][2] * flWeight3;
		result[1][3] = boneMat0[1][3] * flWeight0 + boneMat1[1][3] * flWeight1 + boneMat2[1][3] * flWeight2 + boneMat3[1][3] * flWeight3;
		result[2][0] = boneMat0[2][0] * flWeight0 + boneMat1[2][0] * flWeight1 + boneMat2[2][0] * flWeight2 + boneMat3[2][0] * flWeight3;
		result[2][1] = boneMat0[2][1] * flWeight0 + boneMat1[2][1] * flWeight1 + boneMat2[2][1] * flWeight2 + boneMat3[2][1] * flWeight3;
		result[2][2] = boneMat0[2][2] * flWeight0 + boneMat1[2][2] * flWeight1 + boneMat2[2][2] * flWeight2 + boneMat3[2][2] * flWeight3;
		result[2][3] = boneMat0[2][3] * flWeight0 + boneMat1[2][3] * flWeight1 + boneMat2[2][3] * flWeight2 + boneMat3[2][3] * flWeight3;
	}
	else if( numbones == 3 )
	{
		vec4_t *boneMat0 = (vec4_t *)g_studio.worldtransform[boneweights->bone[0]];
		vec4_t *boneMat1 = (vec4_t *)g_studio.worldtransform[boneweights->bone[1]];
		vec4_t *boneMat2 = (vec4_t *)g_studio.worldtransform[boneweights->bone[2]];
		float flWeight0 = boneweights->weight[0] / 255.0f;
		float flWeight1 = boneweights->weight[1] / 255.0f;
		float flWeight2 = boneweights->weight[2] / 255.0f;
		float flTotal = flWeight0 + flWeight1 + flWeight2;

		if( flTotal < 1.0f ) flWeight0 += 1.0f - flTotal;	// compensate rounding error

		result[0][0] = boneMat0[0][0] * flWeight0 + boneMat1[0][0] * flWeight1 + boneMat2[0][0] * flWeight2;
		result[0][1] = boneMat0[0][1] * flWeight0 + boneMat1[0][1] * flWeight1 + boneMat2[0][1] * flWeight2;
		result[0][2] = boneMat0[0][2] * flWeight0 + boneMat1[0][2] * flWeight1 + boneMat2[0][2] * flWeight2;
		result[0][3] = boneMat0[0][3] * flWeight0 + boneMat1[0][3] * flWeight1 + boneMat2[0][3] * flWeight2;
		result[1][0] = boneMat0[1][0] * flWeight0 + boneMat1[1][0] * flWeight1 + boneMat2[1][0] * flWeight2;
		result[1][1] = boneMat0[1][1] * flWeight0 + boneMat1[1][1] * flWeight1 + boneMat2[1][1] * flWeight2;
		result[1][2] = boneMat0[1][2] * flWeight0 + boneMat1[1][2] * flWeight1 + boneMat2[1][2] * flWeight2;
		result[1][3] = boneMat0[1][3] * flWeight0 + boneMat1[1][3] * flWeight1 + boneMat2[1][3] * flWeight2;
		result[2][0] = boneMat0[2][0] * flWeight0 + boneMat1[2][0] * flWeight1 + boneMat2[2][0] * flWeight2;
		result[2][1] = boneMat0[2][1] * flWeight0 + boneMat1[2][1] * flWeight1 + boneMat2[2][1] * flWeight2;
		result[2][2] = boneMat0[2][2] * flWeight0 + boneMat1[2][2] * flWeight1 + boneMat2[2][2] * flWeight2;
		result[2][3] = boneMat0[2][3] * flWeight0 + boneMat1[2][3] * flWeight1 + boneMat2[2][3] * flWeight2;
	}
	else if( numbones == 2 )
	{
		vec4_t *boneMat0 = (vec4_t *)g_studio.worldtransform[boneweights->bone[0]];
		vec4_t *boneMat1 = (vec4_t *)g_studio.worldtransform[boneweights->bone[1]];
		float flWeight0 = boneweights->weight[0] / 255.0f;
		float flWeight1 = boneweights->weight[1] / 255.0f;
		float flTotal = flWeight0 + flWeight1;

		if( flTotal < 1.0f ) flWeight0 += 1.0f - flTotal;	// compensate rounding error

		result[0][0] = boneMat0[0][0] * flWeight0 + boneMat1[0][0] * flWeight1;
		result[0][1] = boneMat0[0][1] * flWeight0 + boneMat1[0][1] * flWeight1;
		result[0][2] = boneMat0[0][2] * flWeight0 + boneMat1[0][2] * flWeight1;
		result[0][3] = boneMat0[0][3] * flWeight0 + boneMat1[0][3] * flWeight1;
		result[1][0] = boneMat0[1][0] * flWeight0 + boneMat1[1][0] * flWeight1;
		result[1][1] = boneMat0[1][1] * flWeight0 + boneMat1[1][1] * flWeight1;
		result[1][2] = boneMat0[1][2] * flWeight0 + boneMat1[1][2] * flWeight1;
		result[1][3] = boneMat0[1][3] * flWeight0 + boneMat1[1][3] * flWeight1;
		result[2][0] = boneMat0[2][0] * flWeight0 + boneMat1[2][0] * flWeight1;
		result[2][1] = boneMat0[2][1] * flWeight0 + boneMat1[2][1] * flWeight1;
		result[2][2] = boneMat0[2][2] * flWeight0 + boneMat1[2][2] * flWeight1;
		result[2][3] = boneMat0[2][3] * flWeight0 + boneMat1[2][3] * flWeight1;
	}
	else
	{
		Matrix3x4_Copy( result, g_studio.worldtransform[boneweights->bone[0]] );
	}
}

/*
===============
pfnGetCurrentEntity

===============
*/
static cl_entity_t *pfnGetCurrentEntity( void )
{
	return RI.currententity;
}

/*
===============
pfnPlayerInfo

===============
*/
player_info_t *pfnPlayerInfo( int index )
{
	if( !FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))
		index = -1;

	return gEngfuncs.pfnPlayerInfo( index );
}

/*
===============
pfnGetPlayerState

===============
*/
static entity_state_t *R_StudioGetPlayerState( int index )
{
	if( !FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) && RI.currententity )
		return &RI.currententity->curstate;

	return gEngfuncs.pfnGetPlayerState( index );
}

/*
===============
pfnGetEngineTimes

===============
*/
static void pfnGetEngineTimes( int *framecount, double *current, double *old )
{
	if( framecount ) *framecount = tr.realframecount;
	if( current ) *current = gp_cl->time;
	if( old ) *old =   gp_cl->oldtime;
}

/*
===============
pfnGetViewInfo

===============
*/
static void pfnGetViewInfo( float *origin, float *upv, float *rightv, float *forwardv )
{
	if( origin ) VectorCopy( RI.rvp.vieworigin, origin );
	if( forwardv ) VectorCopy( RI.vforward, forwardv );
	if( rightv ) VectorCopy( RI.vright, rightv );
	if( upv ) VectorCopy( RI.vup, upv );
}

/*
===============
pfnGetModelCounters

===============
*/
static void pfnGetModelCounters( int **s, int **a )
{
	*s = &g_studio.framecount;
	*a = &r_stats.c_studio_models_drawn;
}

/*
===============
pfnStudioGetBoneTransform

===============
*/
static float ****pfnStudioGetBoneTransform( void )
{
	return (float ****)g_studio.bonestransform;
}

/*
===============
pfnStudioGetLightTransform

===============
*/
static float ****pfnStudioGetLightTransform( void )
{
	return (float ****)g_studio.lighttransform;
}

/*
===============
pfnStudioGetRotationMatrix

===============
*/
static float ***pfnStudioGetRotationMatrix( void )
{
	return (float ***)g_studio.rotationmatrix;
}

/*
====================
StudioPlayerBlend

====================
*/
static void R_StudioPlayerBlend( mstudioseqdesc_t *pseqdesc, int *pBlend, float *pPitch )
{
	// calc up/down pointing
	*pBlend = (*pPitch * 3.0f);

	if( *pBlend < pseqdesc->blendstart[0] )
	{
		*pPitch -= pseqdesc->blendstart[0] / 3.0f;
		*pBlend = 0;
	}
	else if( *pBlend > pseqdesc->blendend[0] )
	{
		*pPitch -= pseqdesc->blendend[0] / 3.0f;
		*pBlend = 255;
	}
	else
	{
		if( pseqdesc->blendend[0] - pseqdesc->blendstart[0] < 0.1f ) // catch qc error
			*pBlend = 127;
		else *pBlend = 255 * (*pBlend - pseqdesc->blendstart[0]) / (pseqdesc->blendend[0] - pseqdesc->blendstart[0]);
		*pPitch = 0.0f;
	}
}

/*
====================
R_StudioLerpMovement

====================
*/
void R_StudioLerpMovement( cl_entity_t *e, double time, vec3_t origin, vec3_t angles )
{
	float	f = 1.0f;

	// don't do it if the goalstarttime hasn't updated in a while.
	// NOTE: Because we need to interpolate multiplayer characters, the interpolation time limit
	// was increased to 1.0 s., which is 2x the max lag we are accounting for.
	if( g_studio.interpolate && ( time < e->curstate.animtime + 1.0f ) && ( e->curstate.animtime != e->latched.prevanimtime ))
		f = ( time - e->curstate.animtime ) / ( e->curstate.animtime - e->latched.prevanimtime );

	// Con_Printf( "%4.2f %.2f %.2f\n", f, e->curstate.animtime, g_studio.time );
	VectorLerp( e->latched.prevorigin, f, e->curstate.origin, origin );

	if( !VectorCompareEpsilon( e->curstate.angles, e->latched.prevangles, ON_EPSILON ))
	{
		vec4_t	q, q1, q2;
		AngleQuaternion( e->curstate.angles, q1, false );
		AngleQuaternion( e->latched.prevangles, q2, false );
		QuaternionSlerp( q2, q1, f, q );
		QuaternionAngle( q, angles );
	}
	else VectorCopy( e->curstate.angles, angles );
}

/*
====================
StudioSetUpTransform

====================
*/
static void R_StudioSetUpTransform( cl_entity_t *e )
{
	vec3_t origin = Vec3( e->origin );
	vec3_t angles = Vec3( e->angles );

	// The view entity is not a normal world entity. Some legacy client DLLs
	// update the viewmodel's render origin only on selected refdef paths; if
	// that leaves it at its default/map-origin position, the built-in studio
	// renderer would otherwise draw the weapon in the world. Keep valid client
	// offsets, but recover a stale or non-finite transform from the active camera.
	if( e == tr.viewent )
	{
		vec3_t viewDelta;
		VectorSubtract( origin, RI.rvp.vieworigin, viewDelta );
		if( !isfinite( origin[0] ) || !isfinite( origin[1] ) ||
			!isfinite( origin[2] ) || VectorLength( viewDelta ) > 64.0f )
		{
			VectorCopy( RI.rvp.vieworigin, origin );
		}
	}

	// interpolate monsters position (moved into UpdateEntityFields by user request)
	if( e->curstate.movetype == MOVETYPE_STEP && !FBitSet( gp_host->features, ENGINE_COMPUTE_STUDIO_LERP ))
	{
		R_StudioLerpMovement( e, g_studio.time, origin, angles );
	}

	if( !FBitSet( gp_host->features, ENGINE_COMPENSATE_QUAKE_BUG ))
		angles[PITCH] = -angles[PITCH]; // stupid quake bug

	// don't rotate clients, only aim
	if( e->player ) angles[PITCH] = 0.0f;

	Matrix3x4_CreateFromEntity( g_studio.rotationmatrix, angles, origin, 1.0f );

	if( tr.fFlipViewModel )
	{
		g_studio.rotationmatrix[0][1] = -g_studio.rotationmatrix[0][1];
		g_studio.rotationmatrix[1][1] = -g_studio.rotationmatrix[1][1];
		g_studio.rotationmatrix[2][1] = -g_studio.rotationmatrix[2][1];
	}
}

/*
====================
StudioEstimateFrame

====================
*/
float R_StudioEstimateFrame( cl_entity_t *e, mstudioseqdesc_t *pseqdesc, double time )
{
	double	dfdt, f;

	if( g_studio.interpolate )
	{
		if( time < e->curstate.animtime ) dfdt = 0.0;
		else dfdt = (time - e->curstate.animtime) * e->curstate.framerate * pseqdesc->fps;
	}
	else dfdt = 0;

	if( pseqdesc->numframes <= 1 ) f = 0.0;
	else f = (e->curstate.frame * (pseqdesc->numframes - 1)) / 256.0f;

	f += dfdt;

	if( pseqdesc->flags & STUDIO_LOOPING )
	{
		if( pseqdesc->numframes > 1 )
			f -= (int)(f / (pseqdesc->numframes - 1)) *  (pseqdesc->numframes - 1);
		if( f < 0 ) f += (pseqdesc->numframes - 1);
	}
	else
	{
		if( f >= pseqdesc->numframes - 1.001 )
			f = pseqdesc->numframes - 1.001;
		if( f < 0.0 )  f = 0.0;
	}
	return f;
}

/*
====================
StudioEstimateInterpolant

====================
*/
static float R_StudioEstimateInterpolant( cl_entity_t *e )
{
	float	dadt = 1.0f;

	if( g_studio.interpolate && ( e->curstate.animtime >= e->latched.prevanimtime + 0.01f ))
	{
		dadt = ( g_studio.time - e->curstate.animtime ) / 0.1f;
		if( dadt > 2.0f ) dadt = 2.0f;
	}

	return dadt;
}

/*
====================
StudioFxTransform

====================
*/
static void R_StudioFxTransform( cl_entity_t *ent, matrix3x4 transform )
{
	switch( ent->curstate.renderfx )
	{
	case kRenderFxDistort:
	case kRenderFxHologram:
		if( !gEngfuncs.COM_RandomLong( 0, 49 ))
		{
			int	axis = gEngfuncs.COM_RandomLong( 0, 1 );

			if( axis == 1 ) axis = 2; // choose between x & z
			VectorScale( transform[axis], gEngfuncs.COM_RandomFloat( 1.0f, 1.484f ), transform[axis] );
		}
		else if( !gEngfuncs.COM_RandomLong( 0, 49 ))
		{
			int	axis = gEngfuncs.COM_RandomLong( 0, 1 );

			if( axis == 1 ) axis = 2; // choose between x & z
			float offset = gEngfuncs.COM_RandomFloat( -10.0f, 10.0f );
			transform[gEngfuncs.COM_RandomLong( 0, 2 )][3] += offset;
		}
		break;
	case kRenderFxExplode:
		{
			float scale = 1.0f + ( g_studio.time - ent->curstate.animtime ) * 10.0f;
			if( scale > 2.0f ) scale = 2.0f; // don't blow up more than 200%

			transform[0][1] *= scale;
			transform[1][1] *= scale;
			transform[2][1] *= scale;
		}
		break;
	}
}

/*
====================
StudioCalcBoneAdj

====================
*/
static void R_StudioCalcBoneAdj( float dadt, float *adj, const byte *pcontroller1, const byte *pcontroller2, byte mouthopen )
{
	mstudiobonecontroller_t	*pbonecontroller = (mstudiobonecontroller_t *)((byte *)m_pStudioHeader + m_pStudioHeader->bonecontrollerindex);

	for( int j = 0; j < m_pStudioHeader->numbonecontrollers; j++ )
	{
		float value = 0.0f;
		int i = pbonecontroller[j].index;

		if( i == STUDIO_MOUTH )
		{
			// mouth hardcoded at controller 4
			value = (float)mouthopen / 64.0f;
			value = bound( 0.0f, value, 1.0f );
			value = (1.0f - value) * pbonecontroller[j].start + value * pbonecontroller[j].end;
		}
		else if( i < 4 )
		{
			// check for 360% wrapping
			if( FBitSet( pbonecontroller[j].type, STUDIO_RLOOP ))
			{
				if( abs( pcontroller1[i] - pcontroller2[i] ) > 128 )
				{
					int a = (pcontroller1[i] + 128) % 256;
					int b = (pcontroller2[i] + 128) % 256;
					value = (( a * dadt ) + ( b * ( 1.0f - dadt )) - 128) * (360.0f / 256.0f) + pbonecontroller[j].start;
				}
				else
				{
					value = ((pcontroller1[i] * dadt + (pcontroller2[i]) * (1.0f - dadt))) * (360.0f / 256.0f) + pbonecontroller[j].start;
				}
			}
			else
			{
				value = (pcontroller1[i] * dadt + pcontroller2[i] * (1.0f - dadt)) / 255.0f;
				value = bound( 0.0f, value, 1.0f );
				value = (1.0f - value) * pbonecontroller[j].start + value * pbonecontroller[j].end;
			}
		}

		switch( pbonecontroller[j].type & STUDIO_TYPES )
		{
		case STUDIO_XR:
		case STUDIO_YR:
		case STUDIO_ZR:
			adj[j] = DEG2RAD( value );
			break;
		case STUDIO_X:
		case STUDIO_Y:
		case STUDIO_Z:
			adj[j] = value;
			break;
		}
	}
}

/*
====================
StudioCalcRotations

====================
*/
static void R_StudioCalcRotations( cl_entity_t *e, float pos[][3], vec4_t *q, mstudioseqdesc_t *pseqdesc, mstudioanim_t *panim, float f )
{
	float adj[MAXSTUDIOCONTROLLERS];

	// bah, fix this bug with changing sequences too fast
	if( f > pseqdesc->numframes - 1 )
	{
		f = 0.0f;
	}
	else if( f < -0.01f )
	{
		// BUG ( somewhere else ) but this code should validate this data.
		// This could cause a crash if the frame # is negative, so we'll go ahead
		// and clamp it here
		f = -0.01f;
	}

	int frame = (int)f;
	float dadt = R_StudioEstimateInterpolant( e );
	float s = (f - frame);

	// add in programtic controllers
	mstudiobone_t *pbone = (mstudiobone_t *)((byte *)m_pStudioHeader + m_pStudioHeader->boneindex);

	R_StudioCalcBoneAdj( dadt, adj, e->curstate.controller, e->latched.prevcontroller, e->mouth.mouthopen );

	for( int i = 0; i < m_pStudioHeader->numbones; i++, pbone++, panim++ )
		R_StudioCalcBones( frame, s, pbone, panim, adj, pos[i], q[i] );

	if( pseqdesc->motiontype & STUDIO_X ) pos[pseqdesc->motionbone][0] = 0.0f;
	if( pseqdesc->motiontype & STUDIO_Y ) pos[pseqdesc->motionbone][1] = 0.0f;
	if( pseqdesc->motiontype & STUDIO_Z ) pos[pseqdesc->motionbone][2] = 0.0f;
}

/*
====================
StudioMergeBones

====================
*/
static void R_StudioMergeBones( cl_entity_t *e, model_t *m_pSubModel )
{
	static vec4_t	q[MAXSTUDIOBONES];
	static float	pos[MAXSTUDIOBONES][3];

	if( e->curstate.sequence >=  m_pStudioHeader->numseq )
		e->curstate.sequence = 0;

	mstudioseqdesc_t *pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + e->curstate.sequence;
	float f = R_StudioEstimateFrame( e, pseqdesc, g_studio.time );

	mstudioanim_t *panim = gEngfuncs.R_StudioGetAnim( m_pStudioHeader, m_pSubModel, pseqdesc );
	R_StudioCalcRotations( e, pos, q, pseqdesc, panim, f );
	mstudiobone_t *pbones = (mstudiobone_t *)((byte *)m_pStudioHeader + m_pStudioHeader->boneindex);

	for( int i = 0; i < m_pStudioHeader->numbones; i++ )
	{
		int j;
		for( j = 0; j < g_studio.cached_numbones; j++ )
		{
			if( !Q_stricmp( pbones[i].name, g_studio.cached_bonenames[j] ))
			{
				Matrix3x4_Copy( g_studio.bonestransform[i], g_studio.cached_bonestransform[j] );
				Matrix3x4_Copy( g_studio.lighttransform[i], g_studio.cached_lighttransform[j] );
				break;
			}
		}

		if( j >= g_studio.cached_numbones )
		{
			matrix3x4 bonematrix;
			Matrix3x4_FromOriginQuat( bonematrix, q[i], pos[i] );
			if( pbones[i].parent == -1 )
			{
				Matrix3x4_ConcatTransforms( g_studio.bonestransform[i], g_studio.rotationmatrix, bonematrix );
				Matrix3x4_Copy( g_studio.lighttransform[i], g_studio.bonestransform[i] );

				// apply client-side effects to the transformation matrix
				R_StudioFxTransform( e, g_studio.bonestransform[i] );
			}
			else
			{
				Matrix3x4_ConcatTransforms( g_studio.bonestransform[i], g_studio.bonestransform[pbones[i].parent], bonematrix );
				Matrix3x4_ConcatTransforms( g_studio.lighttransform[i], g_studio.lighttransform[pbones[i].parent], bonematrix );
			}
		}
	}
}

/*
====================
StudioSetupBones

====================
*/
static void R_StudioSetupBones( cl_entity_t *e )
{
	static vec3_t	pos[MAXSTUDIOBONES];
	static vec4_t	q[MAXSTUDIOBONES];
	static vec3_t	pos2[MAXSTUDIOBONES];
	static vec4_t	q2[MAXSTUDIOBONES];
	static vec3_t	pos3[MAXSTUDIOBONES];
	static vec4_t	q3[MAXSTUDIOBONES];
	static vec3_t	pos4[MAXSTUDIOBONES];
	static vec4_t	q4[MAXSTUDIOBONES];

	if( e->curstate.sequence >= m_pStudioHeader->numseq )
		e->curstate.sequence = 0;

	mstudioseqdesc_t *pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + e->curstate.sequence;
	float f = R_StudioEstimateFrame( e, pseqdesc, g_studio.time );

	mstudioanim_t *panim = gEngfuncs.R_StudioGetAnim( m_pStudioHeader, RI.currentmodel, pseqdesc );
	R_StudioCalcRotations( e, pos, q, pseqdesc, panim, f );

	if( pseqdesc->numblends > 1 )
	{
		panim += m_pStudioHeader->numbones;
		R_StudioCalcRotations( e, pos2, q2, pseqdesc, panim, f );

		float dadt = R_StudioEstimateInterpolant( e );
		float s = (e->curstate.blending[0] * dadt + e->latched.prevblending[0] * (1.0f - dadt)) / 255.0f;

		R_StudioSlerpBones( m_pStudioHeader->numbones, q, pos, q2, pos2, s );

		if( pseqdesc->numblends == 4 )
		{
			panim += m_pStudioHeader->numbones;
			R_StudioCalcRotations( e, pos3, q3, pseqdesc, panim, f );

			panim += m_pStudioHeader->numbones;
			R_StudioCalcRotations( e, pos4, q4, pseqdesc, panim, f );

			s = (e->curstate.blending[0] * dadt + e->latched.prevblending[0] * (1.0f - dadt)) / 255.0f;
			R_StudioSlerpBones( m_pStudioHeader->numbones, q3, pos3, q4, pos4, s );

			s = (e->curstate.blending[1] * dadt + e->latched.prevblending[1] * (1.0f - dadt)) / 255.0f;
			R_StudioSlerpBones( m_pStudioHeader->numbones, q, pos, q3, pos3, s );
		}
	}

	if( g_studio.interpolate && e->latched.sequencetime && ( e->latched.sequencetime + 0.2f > g_studio.time ) && ( e->latched.prevsequence < m_pStudioHeader->numseq ))
	{
		// blend from last sequence
		static vec3_t	pos1b[MAXSTUDIOBONES];
		static vec4_t	q1b[MAXSTUDIOBONES];

		pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + e->latched.prevsequence;
		panim = gEngfuncs.R_StudioGetAnim( m_pStudioHeader, RI.currentmodel, pseqdesc );

		// clip prevframe
		R_StudioCalcRotations( e, pos1b, q1b, pseqdesc, panim, e->latched.prevframe );

		if( pseqdesc->numblends > 1 )
		{
			panim += m_pStudioHeader->numbones;
			R_StudioCalcRotations( e, pos2, q2, pseqdesc, panim, e->latched.prevframe );

			float s = (e->latched.prevseqblending[0]) / 255.0f;
			R_StudioSlerpBones( m_pStudioHeader->numbones, q1b, pos1b, q2, pos2, s );

			if( pseqdesc->numblends == 4 )
			{
				panim += m_pStudioHeader->numbones;
				R_StudioCalcRotations( e, pos3, q3, pseqdesc, panim, e->latched.prevframe );

				panim += m_pStudioHeader->numbones;
				R_StudioCalcRotations( e, pos4, q4, pseqdesc, panim, e->latched.prevframe );

				s = (e->latched.prevseqblending[0]) / 255.0f;
				R_StudioSlerpBones( m_pStudioHeader->numbones, q3, pos3, q4, pos4, s );

				s = (e->latched.prevseqblending[1]) / 255.0f;
				R_StudioSlerpBones( m_pStudioHeader->numbones, q1b, pos1b, q3, pos3, s );
			}
		}

		float s = 1.0f - ( g_studio.time - e->latched.sequencetime ) / 0.2f;
		R_StudioSlerpBones( m_pStudioHeader->numbones, q, pos, q1b, pos1b, s );
	}
	else
	{
		// store prevframe otherwise
		e->latched.prevframe = f;
	}

	mstudiobone_t *pbones = (mstudiobone_t *)((byte *)m_pStudioHeader + m_pStudioHeader->boneindex);

	// calc gait animation
	if( m_pPlayerInfo && m_pPlayerInfo->gaitsequence != 0 )
	{
		qboolean	copy_bones = true;

		if( m_pPlayerInfo->gaitsequence >= m_pStudioHeader->numseq )
			m_pPlayerInfo->gaitsequence = 0;

		pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + m_pPlayerInfo->gaitsequence;

		panim = gEngfuncs.R_StudioGetAnim( m_pStudioHeader, RI.currentmodel, pseqdesc );
		R_StudioCalcRotations( e, pos2, q2, pseqdesc, panim, m_pPlayerInfo->gaitframe );

		for( int i = 0; i < m_pStudioHeader->numbones; i++ )
		{
			if( !Q_strcmp( pbones[i].name, "Bip01 Spine" ))
				copy_bones = false;
			else if( !Q_strcmp( pbones[pbones[i].parent].name, "Bip01 Pelvis" ))
				copy_bones = true;

			if( !copy_bones ) continue;

			VectorCopy( pos2[i], pos[i] );
			Vector4Copy( q2[i], q[i] );
		}
	}

	for( int i = 0; i < m_pStudioHeader->numbones; i++ )
	{
		matrix3x4 bonematrix;
		Matrix3x4_FromOriginQuat( bonematrix, q[i], pos[i] );

		if( pbones[i].parent == -1 )
		{
			Matrix3x4_ConcatTransforms( g_studio.bonestransform[i], g_studio.rotationmatrix, bonematrix );
			Matrix3x4_Copy( g_studio.lighttransform[i], g_studio.bonestransform[i] );

			// apply client-side effects to the transformation matrix
			R_StudioFxTransform( e, g_studio.bonestransform[i] );
		}
		else
		{
			Matrix3x4_ConcatTransforms( g_studio.bonestransform[i], g_studio.bonestransform[pbones[i].parent], bonematrix );
			Matrix3x4_ConcatTransforms( g_studio.lighttransform[i], g_studio.lighttransform[pbones[i].parent], bonematrix );
		}
	}
}

/*
====================
Studio ambient pose tracking

====================
*/

/*
 * Prefer the pelvis/hips joint as the environmental lighting anchor for
 * articulated ragdolls. Bone transforms are already in world space here,
 * after the renderer has applied the final interpolated client/Jolt pose.
 * Models without a recognizable pelvis fall back to the existing bounds
 * center rather than guessing from arbitrary limb positions.
 */
static qboolean R_StudioAmbientBoneNameContains( const char *name, const char *token )
{
	if( !name || !token || !*token )
		return false;

	const size_t tokenLength = strlen( token );
	for( const char *cursor = name; *cursor; ++cursor )
	{
		if( !Q_strnicmp( cursor, token, tokenLength ))
			return true;
	}
	return false;
}

static qboolean R_StudioAmbientPoseOrigin( int numBones, vec3_t origin )
{
	if( !m_pStudioHeader || numBones <= 0 )
		return false;

	mstudiobone_t *bones = (mstudiobone_t *)((byte *)m_pStudioHeader + m_pStudioHeader->boneindex);
	int pelvis = -1;
	int hips = -1;
	int torso = -1;

	for( int i = 0; i < numBones; ++i )
	{
		const char *name = bones[i].name;
		if( R_StudioAmbientBoneNameContains( name, "pelvis" ))
		{
			pelvis = i;
			break;
		}
		if( hips < 0 && ( R_StudioAmbientBoneNameContains( name, "hips" ) ||
			R_StudioAmbientBoneNameContains( name, "hip" )))
			hips = i;
		if( torso < 0 && ( R_StudioAmbientBoneNameContains( name, "spine" ) ||
			R_StudioAmbientBoneNameContains( name, "torso" ) ||
			R_StudioAmbientBoneNameContains( name, "chest" )))
			torso = i;
	}

	const int anchor = pelvis >= 0 ? pelvis : ( hips >= 0 ? hips : torso );
	if( anchor < 0 )
		return false;

	Matrix3x4_OriginFromMatrix( g_studio.bonestransform[anchor], origin );
	return true;
}

static uint R_StudioAmbientHashPose( int numBones )
{
	uint hash = 2166136261u;
	for( int bone = 0; bone < numBones; ++bone )
	{
		for( int row = 0; row < 3; ++row )
		{
			for( int column = 0; column < 4; ++column )
			{
				/* Quantize translation to 1/8 unit and rotation to 1/256. */
				const float scale = column == 3 ? 8.0f : 256.0f;
				const int quantized = (int)lrintf( g_studio.bonestransform[bone][row][column] * scale );
				hash ^= (uint)quantized;
				hash *= 16777619u;
			}
		}
	}
	return hash ? hash : 1u;
}

static void R_StudioAmbientObservePose( const cl_entity_t *entity, int numBones )
{
	if( !entity || numBones <= 0 )
		return;

	const int index = R_StudioAmbientCacheIndex( entity );
	if( index < 0 || index >= STUDIO_AMBIENT_CACHE_COUNT )
		return;

	cached_ambient_cube_t *cache = &g_studioAmbientCache[index];
	/* Ignore off-screen/event-only poses that were not collected this frame. */
	if( cache->lastSeenFrame != (uint)tr.framecount || ( cache->poseHash && cache->poseFrame == (uint)tr.framecount ) )
		return;

	const uint poseHash = R_StudioAmbientHashPose( numBones );
	const qboolean poseChanged = cache->poseHash && cache->poseHash != poseHash;

	if(( entity->curstate.iuser4 == 1 || R_StudioHasClientRagdollPose( entity )) )
	{
		vec3_t poseOrigin;
		if( R_StudioAmbientPoseOrigin( numBones, poseOrigin ))
		{
			vec3_t movement;
			VectorSubtract( poseOrigin, cache->poseOrigin, movement );
			const float moved = cache->poseOriginValid ? VectorLength( movement ) : 0.0f;
			if( !cache->poseOriginValid || moved > 0.125f )
			{
				if( cache->poseOriginValid && moved > cache->boundsRadius * 4.0f + 1.0f )
					cache->flags |= STUDIO_AMBIENT_TELEPORT;

				VectorCopy( poseOrigin, cache->poseOrigin );
				/* Preserve the pelvis offset relative to the entity transform. */
				Matrix3x4_VectorITransform( g_studio.rotationmatrix, poseOrigin, cache->poseOriginLocal );
				VectorCopy( poseOrigin, cache->sampleOrigin );
				cache->poseOriginValid = true;
			}
		}
	}

	if( poseChanged )
	{
		/* The model root can remain fixed while a physics-driven skeleton moves. */
		cache->lastMotionTime = g_studioAmbientNow;
		cache->motionSpeed = Q_max( cache->motionSpeed, 32.0f );
		cache->flags &= ~STUDIO_AMBIENT_STATIC;

		/* R_StudioAmbientCollect has already scored this entity. Raise its
		 * scheduler priority using the newly observed bone motion. */
		for( int i = 0; i < g_studioAmbientVisibleCount; ++i )
		{
			studio_ambient_candidate_t *candidate = &g_studioAmbientVisible[i];
			if( candidate->cacheIndex != index )
				continue;
			candidate->speed = Q_max( candidate->speed, cache->motionSpeed );
			vec3_t toViewer;
			VectorSubtract( cache->sampleOrigin, RI.rvp.vieworigin, toViewer );
			candidate->distance = VectorLength( toViewer );
			float age = ( cache->flags & STUDIO_AMBIENT_VALID ) ?
				(float)( g_studioAmbientNow - cache->sampleTime ) :
				(float)( g_studioAmbientNow - cache->firstVisibleTime );
			if( cache->sampledAxisMask != STUDIO_AMBIENT_ALL_AXES )
				age += 8.0f;
			const float screenFactor = candidate->radius / ( candidate->distance + candidate->radius + 1.0f );
			const float velocityFactor = R_StudioAmbientClamp( candidate->speed / 200.0f, 0.0f, 3.0f );
			candidate->score = age * ( 0.25f + screenFactor * 4.0f ) * ( 1.0f + velocityFactor );
			if( candidate->farLod )
				candidate->score *= 0.15f;
			break;
		}
	}

	cache->poseHash = poseHash;
	cache->poseFrame = tr.framecount;
}

/*
================
StudioSaveBones

================
*/
static void R_StudioSaveBones( void )
{
	mstudiobone_t *pbones = (mstudiobone_t *)((byte *)m_pStudioHeader + m_pStudioHeader->boneindex);
	g_studio.cached_numbones = m_pStudioHeader->numbones;

	for( int i = 0; i < m_pStudioHeader->numbones; i++ )
	{
		Matrix3x4_Copy( g_studio.cached_bonestransform[i], g_studio.bonestransform[i] );
		Matrix3x4_Copy( g_studio.cached_lighttransform[i], g_studio.lighttransform[i] );
		Q_strncpy( g_studio.cached_bonenames[i], pbones[i].name, 32 );
	}
	R_StudioAmbientObservePose( RI.currententity, m_pStudioHeader->numbones );
}

/*
====================
StudioBuildNormalTable

NOTE: m_pSubModel must be set
====================
*/
static void R_StudioBuildNormalTable( void )
{
	cl_entity_t	*e = RI.currententity;

	Assert( m_pSubModel != NULL );

	// reset chrome cache
	for( int i = 0; i < m_pStudioHeader->numbones; i++ )
		g_studio.chromeage[i] = 0;

	for( int i = 0; i < m_pSubModel->numverts; i++ )
		g_studio.normaltable[i] = -1;

	for( int j = 0; j < m_pSubModel->nummesh; j++ )
	{
		mstudiomesh_t *pmesh = (mstudiomesh_t *)((byte *)m_pStudioHeader + m_pSubModel->meshindex) + j;
		short *ptricmds = (short *)((byte *)m_pStudioHeader + pmesh->triindex);

		int i;
		while(( i = *( ptricmds++ )))
		{
			if( i < 0 ) i = -i;

			for( ; i > 0; i--, ptricmds += 4 )
			{
				if( g_studio.normaltable[ptricmds[0]] < 0 )
					g_studio.normaltable[ptricmds[0]] = ptricmds[1];
			}
		}
	}

	g_studio.chrome_origin[0] = cos( r_glowshellfreq->value * g_studio.time ) * 4000.0f;
	g_studio.chrome_origin[1] = sin( r_glowshellfreq->value * g_studio.time ) * 4000.0f;
	g_studio.chrome_origin[2] = cos( r_glowshellfreq->value * g_studio.time * 0.33f ) * 4000.0f;

	if( e->curstate.rendercolor.r || e->curstate.rendercolor.g || e->curstate.rendercolor.b )
		TriColor4ub( e->curstate.rendercolor.r, e->curstate.rendercolor.g, e->curstate.rendercolor.b, 255 );
	else TriColor4ub( 255, 255, 255, 255 );
}

/*
====================
StudioGenerateNormals

NOTE: m_pSubModel must be set
g_studio.verts must be computed
====================
*/
static void R_StudioGenerateNormals( void )
{
	Assert( m_pSubModel != NULL );

	for( int i = 0; i < m_pSubModel->numverts; i++ )
		VectorClear( g_studio.norms[i] );

	for( int j = 0; j < m_pSubModel->nummesh; j++ )
	{
		mstudiomesh_t *pmesh = (mstudiomesh_t *)((byte *)m_pStudioHeader + m_pSubModel->meshindex) + j;
		short *ptricmds = (short *)((byte *)m_pStudioHeader + pmesh->triindex);

		int i;
		while(( i = *( ptricmds++ )))
		{
			if( i < 0 )
			{
				i = -i;

				if( i > 2 )
				{
					vec3_t e0, e1, norm;
					int v0 = ptricmds[0]; ptricmds += 4;
					int v1 = ptricmds[0]; ptricmds += 4;

					for( i -= 2; i > 0; i--, ptricmds += 4 )
					{
						int v2 = ptricmds[0];

						VectorSubtract( g_studio.verts[v1], g_studio.verts[v0], e0 );
						VectorSubtract( g_studio.verts[v2], g_studio.verts[v0], e1 );
						CrossProduct( e1, e0, norm );

						VectorAdd( g_studio.norms[v0], norm, g_studio.norms[v0] );
						VectorAdd( g_studio.norms[v1], norm, g_studio.norms[v1] );
						VectorAdd( g_studio.norms[v2], norm, g_studio.norms[v2] );

						v1 = v2;
					}
				}
				else
				{
					ptricmds += i;
				}
			}
			else
			{
				if( i > 2 )
				{
					qboolean	odd = false;
					vec3_t e0, e1, norm;
					int v0 = ptricmds[0]; ptricmds += 4;
					int v1 = ptricmds[0]; ptricmds += 4;

					for( i -= 2; i > 0; i--, ptricmds += 4 )
					{
						int v2 = ptricmds[0];

						VectorSubtract( g_studio.verts[v1], g_studio.verts[v0], e0 );
						VectorSubtract( g_studio.verts[v2], g_studio.verts[v0], e1 );
						CrossProduct( e1, e0, norm );

						VectorAdd( g_studio.norms[v0], norm, g_studio.norms[v0] );
						VectorAdd( g_studio.norms[v1], norm, g_studio.norms[v1] );
						VectorAdd( g_studio.norms[v2], norm, g_studio.norms[v2] );

						if( odd ) v1 = v2;
						else v0 = v2;

						odd = !odd;
					}
				}
				else
				{
					ptricmds += i;
				}
			}
		}
	}

	for( int i = 0; i < m_pSubModel->numverts; i++ )
		VectorNormalize( g_studio.norms[i] );
}

/*
====================
StudioSetupChrome

====================
*/
static void R_StudioSetupChrome( float *pchrome, int bone, vec3_t normal )
{
	if( g_studio.chromeage[bone] != g_studio.framecount )
	{
		// calculate vectors from the viewer to the bone. This roughly adjusts for position
		vec3_t	chromeupvec;	// g_studio.chrome t vector in world reference frame
		vec3_t	chromerightvec;	// g_studio.chrome s vector in world reference frame
		vec3_t	tmp;		// vector pointing at bone in world reference frame

		VectorNegate( g_studio.chrome_origin, tmp );
		tmp[0] += g_studio.lighttransform[bone][0][3];
		tmp[1] += g_studio.lighttransform[bone][1][3];
		tmp[2] += g_studio.lighttransform[bone][2][3];

		VectorNormalize( tmp );
		CrossProduct( tmp, RI.vright, chromeupvec );
		VectorNormalize( chromeupvec );
		CrossProduct( chromeupvec, tmp, chromerightvec );
		VectorNormalize( chromerightvec );

		Matrix3x4_VectorIRotate( g_studio.lighttransform[bone], chromeupvec, g_studio.chromeup[bone] );
		Matrix3x4_VectorIRotate( g_studio.lighttransform[bone], chromerightvec, g_studio.chromeright[bone] );

		g_studio.chromeage[bone] = g_studio.framecount;
	}

	// calc s coord
	float n = DotProduct( normal, g_studio.chromeright[bone] );
	pchrome[0] = (n + 1.0f) * 32.0f;

	// calc t coord
	n = DotProduct( normal, g_studio.chromeup[bone] );
	pchrome[1] = (n + 1.0f) * 32.0f;
}

/*
====================
StudioCalcAttachments

====================
*/
static void R_StudioCalcAttachments( void )
{
	// calculate attachment points
	mstudioattachment_t *pAtt = (mstudioattachment_t *)((byte *)m_pStudioHeader + m_pStudioHeader->attachmentindex);

	for( int i = 0; i < Q_min( MAXSTUDIOATTACHMENTS, m_pStudioHeader->numattachments ); i++ )
	{
		Matrix3x4_VectorTransform( g_studio.lighttransform[pAtt[i].bone], pAtt[i].org, RI.currententity->attachment[i] );
	}
}

/*
===============
pfnStudioSetupModel

===============
*/
static void R_StudioSetupModel( int bodypart, void **ppbodypart, void **ppsubmodel )
{
	if( bodypart < 0 || bodypart >= m_pStudioHeader->numbodyparts )
		bodypart = 0;

	m_nCurrentBodyPartIndex = bodypart;
	m_pBodyPart = (mstudiobodyparts_t *)((byte *)m_pStudioHeader + m_pStudioHeader->bodypartindex) + bodypart;

	if( m_pBodyPart->nummodels <= 0 || m_pBodyPart->base <= 0 )
	{
		m_pSubModel = NULL;
		m_nCurrentSubModelIndex = -1;
		if( ppbodypart ) *ppbodypart = m_pBodyPart;
		if( ppsubmodel ) *ppsubmodel = NULL;
		return;
	}

	int index = RI.currententity->curstate.body / m_pBodyPart->base;
	index = index % m_pBodyPart->nummodels;
	m_nCurrentSubModelIndex = index;

	m_pSubModel = (mstudiomodel_t *)((byte *)m_pStudioHeader + m_pBodyPart->modelindex) + index;

	if( ppbodypart ) *ppbodypart = m_pBodyPart;
	if( ppsubmodel ) *ppsubmodel = m_pSubModel;
}

typedef void (*studio_decal_triangle_callback_t)(
	int meshIndex, int i0, int i1, int i2, int n0, int n1, int n2,
	const float baseTexcoords[3][2], void *context );

typedef struct studio_decal_clip_vertex_s
{
	float barycentric[3];
	float u, v, depth;
} studio_decal_clip_vertex_t;

static float R_StudioDecalDot3( const float *a, const float *b )
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void R_StudioDecalCross3( const float *a, const float *b, float *out )
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static qboolean R_StudioDecalFinite3( const float *v )
{
	return v[0] == v[0] && v[1] == v[1] && v[2] == v[2] &&
		fabsf( v[0] ) < 1.0e20f && fabsf( v[1] ) < 1.0e20f &&
		fabsf( v[2] ) < 1.0e20f;
}

static float R_StudioDecalNormalize3( float *v )
{
	float length = sqrtf( R_StudioDecalDot3( v, v ));
	if( length > 0.000001f )
	{
		float inverse = 1.0f / length;
		v[0] *= inverse;
		v[1] *= inverse;
		v[2] *= inverse;
	}
	return length;
}

/*
 * Resolve the active skin texture through the selected skin family. Player
 * remapping is respected so dimensions and UV flags match the drawn texture.
 */
static mstudiotexture_t *R_StudioGetDecalMeshTexture( const mstudiomesh_t *mesh )
{
	if( !mesh || !m_pStudioHeader || !RI.currententity )
		return NULL;

	const int headerLength = m_pStudioHeader->length;
	const int numSkinRefs = m_pStudioHeader->numskinref;
	const int numSkinFamilies = m_pStudioHeader->numskinfamilies;
	if( headerLength <= 0 || numSkinRefs <= 0 || numSkinFamilies <= 0 ||
		mesh->skinref < 0 || mesh->skinref >= numSkinRefs ||
		m_pStudioHeader->skinindex <= 0 ||
		m_pStudioHeader->skinindex >= headerLength )
		return NULL;

	const int skin = ( RI.currententity->curstate.skin >= 0 &&
		RI.currententity->curstate.skin < numSkinFamilies ) ?
		RI.currententity->curstate.skin : 0;
	const int skinRef = skin * numSkinRefs + mesh->skinref;
	const int availableSkinRefs =
		( headerLength - m_pStudioHeader->skinindex ) / (int)sizeof( short );
	if( skinRef < 0 || skinRef >= availableSkinRefs )
		return NULL;

	const short *skinRefs =
		(const short *)((const byte *)m_pStudioHeader + m_pStudioHeader->skinindex);
	const int textureIndex = skinRefs[skinRef];
	if( textureIndex < 0 || textureIndex >= m_pStudioHeader->numtextures )
		return NULL;

	mstudiotexture_t *textures = R_StudioGetTexture( RI.currententity );
	if( !textures )
	{
		if( m_pStudioHeader->textureindex <= 0 ||
			m_pStudioHeader->textureindex >= headerLength ||
			m_pStudioHeader->numtextures >
				( headerLength - m_pStudioHeader->textureindex ) / (int)sizeof( mstudiotexture_t ))
			return NULL;
		textures = (mstudiotexture_t *)((byte *)m_pStudioHeader + m_pStudioHeader->textureindex);
	}
	return &textures[textureIndex];
}

/*
 * Walk exactly the same four-short studio command records as the renderer.
 * The vertex indices are therefore the ones used by R_StudioSubmitMesh.
 */
static void R_StudioForEachSubModelTriangle(
	studio_decal_triangle_callback_t callback, void *context )
{
	if( !callback || !m_pStudioHeader || !m_pSubModel )
		return;

	const int headerLength = m_pStudioHeader->length;
	if( headerLength <= 0 ||
		m_pSubModel->numverts <= 0 ||
		m_pSubModel->numverts > MAXSTUDIOVERTS ||
		m_pSubModel->nummesh <= 0 ||
		m_pSubModel->nummesh > MAXSTUDIOMESHES ||
		m_pSubModel->meshindex <= 0 ||
		m_pSubModel->meshindex > headerLength ||
		m_pSubModel->nummesh >
			( headerLength - m_pSubModel->meshindex ) / (int)sizeof( mstudiomesh_t ) )
		return;

	const byte *headerBytes = (const byte *)m_pStudioHeader;
	const mstudiomesh_t *meshes =
		(const mstudiomesh_t *)( headerBytes + m_pSubModel->meshindex );

	for( int meshIndex = 0; meshIndex < m_pSubModel->nummesh; ++meshIndex )
	{
		const mstudiomesh_t *mesh = &meshes[meshIndex];
		if( mesh->numtris <= 0 ||
			mesh->triindex <= 0 || mesh->triindex > headerLength - (int)sizeof( short ) ||
			mesh->numtris > ( headerLength - mesh->triindex ) / (int)( 4 * sizeof( short ) ) )
			continue;

		mstudiotexture_t *meshTexture = R_StudioGetDecalMeshTexture( mesh );
		const qboolean floatUV = meshTexture &&
			FBitSet( meshTexture->flags, STUDIO_NF_UV_COORDS );
		const float inverseWidth = meshTexture && meshTexture->width > 0 ?
			1.0f / meshTexture->width : 0.0f;
		const float inverseHeight = meshTexture && meshTexture->height > 0 ?
			1.0f / meshTexture->height : 0.0f;
		const short *command = (const short *)( headerBytes + mesh->triindex );
		const short *commandEnd =
			(const short *)( headerBytes + headerLength );
		int trianglesVisited = 0;

		while( command < commandEnd && trianglesVisited < mesh->numtris )
		{
			int signedVertexCount = *command++;
			if( signedVertexCount == 0 )
				break;

			qboolean isFan = signedVertexCount < 0;
			int vertexCount = isFan ? -signedVertexCount : signedVertexCount;
			if( vertexCount < 3 || vertexCount > MAXSTUDIOVERTS ||
				commandEnd - command < vertexCount * 4 )
				break;

			for( int vertex = 2;
				vertex < vertexCount && trianglesVisited < mesh->numtris;
				++vertex )
			{
				int a, b, c;
				if( isFan )
				{
					a = 0;
					b = vertex - 1;
					c = vertex;
				}
				else if( vertex & 1 )
				{
					a = vertex - 1;
					b = vertex - 2;
					c = vertex;
				}
				else
				{
					a = vertex - 2;
					b = vertex - 1;
					c = vertex;
				}

				int i0 = command[a * 4];
				int i1 = command[b * 4];
				int i2 = command[c * 4];
				int n0 = command[a * 4 + 1];
				int n1 = command[b * 4 + 1];
				int n2 = command[c * 4 + 1];
				float baseTexcoords[3][2] = { { 0.0f, 0.0f }, { 0.0f, 0.0f }, { 0.0f, 0.0f } };
				const int sourceCorners[3] = { a, b, c };
				for( int corner = 0; corner < 3; ++corner )
				{
					const short *source = &command[sourceCorners[corner] * 4];
					if( floatUV )
					{
						baseTexcoords[corner][0] = HalfToFloat( source[2] );
						baseTexcoords[corner][1] = HalfToFloat( source[3] );
					}
					else
					{
						baseTexcoords[corner][0] = source[2] * inverseWidth;
						baseTexcoords[corner][1] = source[3] * inverseHeight;
					}
				}
				if( i0 >= 0 && i0 < m_pSubModel->numverts &&
					i1 >= 0 && i1 < m_pSubModel->numverts &&
					i2 >= 0 && i2 < m_pSubModel->numverts &&
					n0 >= 0 && n0 < m_pSubModel->numnorms &&
					n1 >= 0 && n1 < m_pSubModel->numnorms &&
					n2 >= 0 && n2 < m_pSubModel->numnorms )
					callback( meshIndex, i0, i1, i2, n0, n1, n2,
						baseTexcoords, context );

				++trianglesVisited;
			}

			command += vertexCount * 4;
		}
	}
}

static qboolean R_StudioDecalRayTriangle(
	const float origin[3], const float direction[3],
	const float a[3], const float b[3], const float c[3],
	float *distance )
{
	float edge1[3], edge2[3], p[3], tvec[3], q[3];
	for( int i = 0; i < 3; ++i )
	{
		edge1[i] = b[i] - a[i];
		edge2[i] = c[i] - a[i];
	}
	R_StudioDecalCross3( direction, edge2, p );
	float determinant = R_StudioDecalDot3( edge1, p );
	if( fabsf( determinant ) < 0.00001f )
		return false;

	float inverse = 1.0f / determinant;
	for( int i = 0; i < 3; ++i )
		tvec[i] = origin[i] - a[i];
	float u = R_StudioDecalDot3( tvec, p ) * inverse;
	if( u < 0.0f || u > 1.0f )
		return false;

	R_StudioDecalCross3( tvec, edge1, q );
	float v = R_StudioDecalDot3( direction, q ) * inverse;
	if( v < 0.0f || u + v > 1.0f )
		return false;

	float t = R_StudioDecalDot3( edge2, q ) * inverse;
	if( t < 0.0f )
		return false;

	*distance = t;
	return true;
}

static void R_StudioDecalClosestPointOnSegment(
	const float p[3], const float a[3], const float b[3],
	const float baryA[3], const float baryB[3],
	float closest[3], float bary[3] )
{
	float ab[3], ap[3];
	for( int i = 0; i < 3; ++i )
	{
		ab[i] = b[i] - a[i];
		ap[i] = p[i] - a[i];
	}
	float denominator = R_StudioDecalDot3( ab, ab );
	float t = denominator > 0.000001f ?
		R_StudioDecalDot3( ap, ab ) / denominator : 0.0f;
	if( t < 0.0f ) t = 0.0f;
	if( t > 1.0f ) t = 1.0f;
	for( int i = 0; i < 3; ++i )
	{
		closest[i] = a[i] + ab[i] * t;
		bary[i] = baryA[i] + ( baryB[i] - baryA[i] ) * t;
	}
}

/* Closest point and barycentrics, from the Voronoi-region triangle test. */
static void R_StudioDecalClosestPoint(
	const float p[3], const float a[3], const float b[3], const float c[3],
	float closest[3], float bary[3] )
{
	float ab[3], ac[3], ap[3], areaNormal[3], bp[3], cp[3];
	float d1, d2, d3, d4, d5, d6, vc, vb, va, denominator;
	float v, w;
	for( int i = 0; i < 3; ++i )
	{
		ab[i] = b[i] - a[i];
		ac[i] = c[i] - a[i];
		ap[i] = p[i] - a[i];
	}

	R_StudioDecalCross3( ab, ac, areaNormal );
	if( R_StudioDecalDot3( areaNormal, areaNormal ) < 0.00000001f )
	{
		const float baryA[3] = { 1.0f, 0.0f, 0.0f };
		const float baryB[3] = { 0.0f, 1.0f, 0.0f };
		const float baryC[3] = { 0.0f, 0.0f, 1.0f };
		float candidate[3], candidateBary[3], delta[3];
		float bestDistance = 1.0e30f;

		R_StudioDecalClosestPointOnSegment(
			p, a, b, baryA, baryB, candidate, candidateBary );
		for( int i = 0; i < 3; ++i ) delta[i] = candidate[i] - p[i];
		bestDistance = R_StudioDecalDot3( delta, delta );
		for( int i = 0; i < 3; ++i )
		{
			closest[i] = candidate[i];
			bary[i] = candidateBary[i];
		}

		R_StudioDecalClosestPointOnSegment(
			p, b, c, baryB, baryC, candidate, candidateBary );
		for( int i = 0; i < 3; ++i ) delta[i] = candidate[i] - p[i];
		float distance = R_StudioDecalDot3( delta, delta );
		if( distance < bestDistance )
		{
			bestDistance = distance;
			for( int i = 0; i < 3; ++i )
			{
				closest[i] = candidate[i];
				bary[i] = candidateBary[i];
			}
		}

		R_StudioDecalClosestPointOnSegment(
			p, c, a, baryC, baryA, candidate, candidateBary );
		for( int i = 0; i < 3; ++i ) delta[i] = candidate[i] - p[i];
		distance = R_StudioDecalDot3( delta, delta );
		if( distance < bestDistance )
		{
			for( int i = 0; i < 3; ++i )
			{
				closest[i] = candidate[i];
				bary[i] = candidateBary[i];
			}
		}
		return;
	}
	d1 = R_StudioDecalDot3( ab, ap );
	d2 = R_StudioDecalDot3( ac, ap );
	if( d1 <= 0.0f && d2 <= 0.0f )
	{
		bary[0] = 1.0f; bary[1] = bary[2] = 0.0f;
		goto finish;
	}

	for( int i = 0; i < 3; ++i ) bp[i] = p[i] - b[i];
	d3 = R_StudioDecalDot3( ab, bp );
	d4 = R_StudioDecalDot3( ac, bp );
	if( d3 >= 0.0f && d4 <= d3 )
	{
		bary[0] = 0.0f; bary[1] = 1.0f; bary[2] = 0.0f;
		goto finish;
	}

	vc = d1 * d4 - d3 * d2;
	if( vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f )
	{
		v = d1 / ( d1 - d3 );
		bary[0] = 1.0f - v; bary[1] = v; bary[2] = 0.0f;
		goto finish;
	}

	for( int i = 0; i < 3; ++i ) cp[i] = p[i] - c[i];
	d5 = R_StudioDecalDot3( ab, cp );
	d6 = R_StudioDecalDot3( ac, cp );
	if( d6 >= 0.0f && d5 <= d6 )
	{
		bary[0] = 0.0f; bary[1] = 0.0f; bary[2] = 1.0f;
		goto finish;
	}

	vb = d5 * d2 - d1 * d6;
	if( vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f )
	{
		w = d2 / ( d2 - d6 );
		bary[0] = 1.0f - w; bary[1] = 0.0f; bary[2] = w;
		goto finish;
	}

	va = d3 * d6 - d5 * d4;
	if( va <= 0.0f && ( d4 - d3 ) >= 0.0f && ( d5 - d6 ) >= 0.0f )
	{
		w = ( d4 - d3 ) / (( d4 - d3 ) + ( d5 - d6 ));
		bary[0] = 0.0f; bary[1] = 1.0f - w; bary[2] = w;
		goto finish;
	}

	denominator = 1.0f / ( va + vb + vc );
	bary[1] = vb * denominator;
	bary[2] = vc * denominator;
	bary[0] = 1.0f - bary[1] - bary[2];

finish:
	for( int i = 0; i < 3; ++i )
		closest[i] = bary[0] * a[i] + bary[1] * b[i] + bary[2] * c[i];
}

typedef struct studio_decal_anchor_context_s
{
	studio_decal_t *decal;
	float direction[3];
	float rayLength;
	float bestRayDistance;
	qboolean rayFound;
	float bestClosestDistanceSquared;
	float closestPoint[3];
	float closestNormal[3];
	int hitBoneIndex;
} studio_decal_anchor_context_t;

static qboolean R_StudioDecalTriangleTouchesBone(
	int hitBoneIndex, int i0, int i1, int i2 )
{
	// A negative bone index denotes a normal animated studio-model impact,
	// for which any triangle in the target model is eligible.
	if( hitBoneIndex < 0 )
		return true;
	if( hitBoneIndex >= m_pStudioHeader->numbones ||
		m_pStudioHeader->numbones <= 0 ||
		m_pStudioHeader->numbones > MAXSTUDIOBONES )
		return false;

	const int headerLength = m_pStudioHeader->length;
	if( m_pStudioHeader->boneindex <= 0 ||
		m_pStudioHeader->boneindex > headerLength ||
		m_pStudioHeader->numbones >
			( headerLength - m_pStudioHeader->boneindex ) / (int)sizeof( mstudiobone_t ) ||
		m_pSubModel->vertinfoindex <= 0 ||
		m_pSubModel->vertinfoindex > headerLength ||
		m_pSubModel->numverts > headerLength - m_pSubModel->vertinfoindex )
		return false;

	const mstudiobone_t *bones =
		(const mstudiobone_t *)((const byte *)m_pStudioHeader + m_pStudioHeader->boneindex);
	const byte *vertexBones =
		(const byte *)m_pStudioHeader + m_pSubModel->vertinfoindex;
	const int hitParent = bones[hitBoneIndex].parent;
	const int indices[3] = { i0, i1, i2 };

	for( int corner = 0; corner < 3; ++corner )
	{
		const int vertexBone = vertexBones[indices[corner]];
		if( vertexBone >= m_pStudioHeader->numbones )
			continue;
		if( vertexBone == hitBoneIndex || vertexBone == hitParent ||
			bones[vertexBone].parent == hitBoneIndex )
			return true;
	}

	return false;
}

static void R_StudioFindDecalAnchorTriangle(
	int meshIndex, int i0, int i1, int i2, int n0, int n1, int n2,
	const float baseTexcoords[3][2], void *opaque )
{
	(void)meshIndex; (void)n0; (void)n1; (void)n2; (void)baseTexcoords;
	studio_decal_anchor_context_t *context =
		(studio_decal_anchor_context_t *)opaque;
	const float *a = g_studio.verts[i0];
	const float *b = g_studio.verts[i1];
	const float *c = g_studio.verts[i2];
	if( !R_StudioDecalFinite3( a ) || !R_StudioDecalFinite3( b ) ||
		!R_StudioDecalFinite3( c ) )
		return;

	float distance;
	if( R_StudioDecalRayTriangle(
			context->decal->rayStart, context->direction,
			a, b, c, &distance ) &&
		distance <= context->rayLength &&
		( !context->rayFound || distance < context->bestRayDistance ) )
	{
		context->rayFound = true;
		context->bestRayDistance = distance;
	}

	// Ray intersections above are authoritative regardless of skinning
	// ownership. The coarse-hull fallback is restricted to the hit bone and
	// its immediate hierarchy so a nearby overlapping body part cannot steal it.
	if( !R_StudioDecalTriangleTouchesBone( context->hitBoneIndex, i0, i1, i2 ) )
		return;

	float closest[3], bary[3], delta[3], edge1[3], edge2[3], normal[3];
	R_StudioDecalClosestPoint(
		context->decal->impactPosition, a, b, c, closest, bary );
	for( int i = 0; i < 3; ++i )
	{
		delta[i] = closest[i] - context->decal->impactPosition[i];
		edge1[i] = b[i] - a[i];
		edge2[i] = c[i] - a[i];
	}
	R_StudioDecalCross3( edge1, edge2, normal );
	if( R_StudioDecalNormalize3( normal ) < 0.0001f )
		return;

	float distanceSquared = R_StudioDecalDot3( delta, delta );
	if( distanceSquared < context->bestClosestDistanceSquared )
	{
		context->bestClosestDistanceSquared = distanceSquared;
		for( int i = 0; i < 3; ++i )
		{
			context->closestPoint[i] = closest[i];
			context->closestNormal[i] = normal[i];
		}
	}
}



static float R_StudioDecalClipDistance(
	const studio_decal_clip_vertex_t *vertex,
	int plane, float radius, float depthTolerance )
{
	switch( plane )
	{
	case 0: return vertex->u + radius;
	case 1: return radius - vertex->u;
	case 2: return vertex->v + radius;
	case 3: return radius - vertex->v;
	case 4: return vertex->depth + depthTolerance;
	default: return depthTolerance - vertex->depth;
	}
}

static studio_decal_clip_vertex_t R_StudioDecalInterpolateClipVertex(
	const studio_decal_clip_vertex_t *a,
	const studio_decal_clip_vertex_t *b, float fraction )
{
	studio_decal_clip_vertex_t result;
	for( int i = 0; i < 3; ++i )
		result.barycentric[i] =
			a->barycentric[i] + ( b->barycentric[i] - a->barycentric[i] ) * fraction;
	result.u = a->u + ( b->u - a->u ) * fraction;
	result.v = a->v + ( b->v - a->v ) * fraction;
	result.depth = a->depth + ( b->depth - a->depth ) * fraction;
	return result;
}

typedef struct studio_decal_project_context_s
{
	studio_decal_t *decal;
	float tangent[3];
	float bitangent[3];
	float depthTolerance;
	int bodypartIndex;
	int submodelIndex;
} studio_decal_project_context_t;

static void R_StudioProjectDecalTriangle(
	int meshIndex, int i0, int i1, int i2, int n0, int n1, int n2,
	const float baseTexcoords[3][2], void *opaque )
{
	studio_decal_project_context_t *context =
		(studio_decal_project_context_t *)opaque;
	studio_decal_t *decal = context->decal;
	if( decal->fragmentCount >= MAX_STUDIO_DECAL_FRAGMENTS )
		return;

	const int indices[3] = { i0, i1, i2 };
	studio_decal_clip_vertex_t polygon[MAX_STUDIO_DECAL_POLY_VERTS];
	studio_decal_clip_vertex_t clipped[MAX_STUDIO_DECAL_POLY_VERTS];
	for( int corner = 0; corner < 3; ++corner )
	{
		const float *position = g_studio.verts[indices[corner]];
		if( !R_StudioDecalFinite3( position ) )
			return;

		float relative[3];
		for( int axis = 0; axis < 3; ++axis )
			relative[axis] = position[axis] - decal->anchorPosition[axis];
		polygon[corner].u = R_StudioDecalDot3( relative, context->tangent );
		polygon[corner].v = R_StudioDecalDot3( relative, context->bitangent );
		polygon[corner].depth = R_StudioDecalDot3( relative, decal->normal );
		polygon[corner].barycentric[0] = corner == 0 ? 1.0f : 0.0f;
		polygon[corner].barycentric[1] = corner == 1 ? 1.0f : 0.0f;
		polygon[corner].barycentric[2] = corner == 2 ? 1.0f : 0.0f;
	}

	int polygonCount = 3;
	for( int plane = 0; plane < 6 && polygonCount >= 3; ++plane )
	{
		int clippedCount = 0;
		const studio_decal_clip_vertex_t *previous = &polygon[polygonCount - 1];
		float previousDistance = R_StudioDecalClipDistance(
			previous, plane, decal->radius, context->depthTolerance );
		qboolean previousInside = previousDistance >= -0.00001f;

		for( int vertex = 0; vertex < polygonCount; ++vertex )
		{
			const studio_decal_clip_vertex_t *current = &polygon[vertex];
			float currentDistance = R_StudioDecalClipDistance(
				current, plane, decal->radius, context->depthTolerance );
			qboolean currentInside = currentDistance >= -0.00001f;

			if( currentInside != previousInside &&
				clippedCount < MAX_STUDIO_DECAL_POLY_VERTS )
			{
				float denominator = previousDistance - currentDistance;
				if( fabsf( denominator ) > 0.000001f )
				{
					float fraction = previousDistance / denominator;
					if( fraction < 0.0f ) fraction = 0.0f;
					if( fraction > 1.0f ) fraction = 1.0f;
					clipped[clippedCount++] =
						R_StudioDecalInterpolateClipVertex( previous, current, fraction );
				}
			}
			if( currentInside && clippedCount < MAX_STUDIO_DECAL_POLY_VERTS )
				clipped[clippedCount++] = *current;

			previous = current;
			previousDistance = currentDistance;
			previousInside = currentInside;
		}
		polygonCount = clippedCount;
		for( int i = 0; i < polygonCount; ++i )
			polygon[i] = clipped[i];
	}

	if( polygonCount < 3 || polygonCount > MAX_STUDIO_DECAL_POLY_VERTS )
		return;

	studio_decal_fragment_t *fragment =
		&decal->fragments[decal->fragmentCount];
	memset( fragment, 0, sizeof( *fragment ));
	fragment->bodypartIndex = context->bodypartIndex;
	fragment->submodelIndex = context->submodelIndex;
	fragment->meshIndex = meshIndex;
	fragment->vertexIndex[0] = i0;
	fragment->vertexIndex[1] = i1;
	fragment->vertexIndex[2] = i2;
	fragment->normalIndex[0] = n0;
	fragment->normalIndex[1] = n1;
	fragment->normalIndex[2] = n2;
	fragment->numVerts = polygonCount;

	for( int vertex = 0; vertex < polygonCount; ++vertex )
	{
		for( int corner = 0; corner < 3; ++corner )
			fragment->verts[vertex].barycentric[corner] =
				polygon[vertex].barycentric[corner];
		fragment->verts[vertex].texcoord[0] =
			0.5f + polygon[vertex].u / ( 2.0f * decal->radius );
		fragment->verts[vertex].texcoord[1] =
			0.5f + polygon[vertex].v / ( 2.0f * decal->radius );
		for( int axis = 0; axis < 2; ++axis )
		{
			float uv = 0.0f;
			for( int corner = 0; corner < 3; ++corner )
				uv += polygon[vertex].barycentric[corner] * baseTexcoords[corner][axis];
			fragment->verts[vertex].baseTexcoord[axis] = uv;
		}
	}
	++decal->fragmentCount;
}

static qboolean R_StudioBuildDecalFragments( studio_decal_t *decal )
{
	studio_decal_project_context_t context;
	memset( &context, 0, sizeof( context ));
	context.decal = decal;
	context.bodypartIndex = m_nCurrentBodyPartIndex;
	context.submodelIndex = m_nCurrentSubModelIndex;
	context.depthTolerance = decal->radius * 0.65f + 0.5f;

	float reference[3] = { 0.0f, 0.0f, 1.0f };
	if( fabsf( decal->normal[2] ) > 0.90f )
	{
		reference[0] = 0.0f;
		reference[1] = 1.0f;
		reference[2] = 0.0f;
	}
	R_StudioDecalCross3( reference, decal->normal, context.tangent );
	if( R_StudioDecalNormalize3( context.tangent ) < 0.0001f )
		return false;
	R_StudioDecalCross3( decal->normal, context.tangent, context.bitangent );
	if( R_StudioDecalNormalize3( context.bitangent ) < 0.0001f )
		return false;

	decal->fragmentCount = 0;
	R_StudioForEachSubModelTriangle( R_StudioProjectDecalTriangle, &context );
	return decal->fragmentCount > 0;
}

/*
 * Rebuild the exact skinned vertex positions used by R_StudioDrawPoints.
 * This is used only by the pending-decal prepass; the normal draw path still
 * builds its own lighting and normal data as usual.
 */
static qboolean R_StudioBuildDecalVertices( void )
{
	if( !m_pStudioHeader || !m_pSubModel )
		return false;

	const int headerLength = m_pStudioHeader->length;
	const int numverts = m_pSubModel->numverts;
	if( headerLength <= 0 || numverts <= 0 || numverts > MAXSTUDIOVERTS ||
		m_pSubModel->vertindex <= 0 || m_pSubModel->vertindex > headerLength ||
		numverts > ( headerLength - m_pSubModel->vertindex ) / (int)sizeof( vec3_t ))
		return false;

	vec3_t *pstudioverts =
		(vec3_t *)((byte *)m_pStudioHeader + m_pSubModel->vertindex);

	if( FBitSet( m_pStudioHeader->flags, STUDIO_HAS_BONEWEIGHTS ) &&
		m_pSubModel->blendvertinfoindex != 0 &&
		m_pSubModel->blendnorminfoindex != 0 )
	{
		if( m_pSubModel->blendvertinfoindex <= 0 ||
			m_pSubModel->blendvertinfoindex > headerLength ||
			numverts > ( headerLength - m_pSubModel->blendvertinfoindex ) /
				(int)sizeof( mstudioboneweight_t ))
			return false;

		mstudioboneweight_t *pvertweight =
			(mstudioboneweight_t *)((byte *)m_pStudioHeader +
				m_pSubModel->blendvertinfoindex);
		matrix3x4 skinMat;

		for( int i = 0; i < numverts; ++i )
		{
			R_StudioComputeSkinMatrix( &pvertweight[i], skinMat );
			Matrix3x4_VectorTransform( skinMat, pstudioverts[i], g_studio.verts[i] );
		}
	}
	else
	{
		if( m_pSubModel->vertinfoindex <= 0 ||
			m_pSubModel->vertinfoindex > headerLength ||
			numverts > headerLength - m_pSubModel->vertinfoindex )
			return false;

		byte *pvertbone =
			(byte *)m_pStudioHeader + m_pSubModel->vertinfoindex;
		for( int i = 0; i < numverts; ++i )
			Matrix3x4_VectorTransform(
				g_studio.bonestransform[pvertbone[i]],
				pstudioverts[i], g_studio.verts[i] );
	}
	return true;
}

typedef struct studio_decal_anchor_candidate_s
{
	qboolean rayFound;
	float rayDistance;
	float rayLength;
	qboolean closestFound;
	float closestDistanceSquared;
	int bodypartIndex;
	int submodelIndex;
	float direction[3];
	float closestPoint[3];
	float closestNormal[3];
} studio_decal_anchor_candidate_t;

/*
 * Resolve pending impacts against every selected body-part submodel before
 * committing one. This makes the ray result independent of body-part draw
 * order and prevents an early nearby submodel from stealing a later, closer
 * triangle hit.
 */
static void R_StudioResolvePendingDecals( void )
{
	if( !RI.currententity || !m_pStudioHeader ||
		RI.currententity->index <= 0 || !RI.currententity->model )
		return;

	/*
	 * Bodygroups and LOD implementations that select another studio submodel
	 * can replace command topology after an impact. Preserve its original ray
	 * and reproject it against the newly selected submodel.
	 */
	for( int i = 0; i < MAX_STUDIO_DECAL_RECORDS; ++i )
	{
		studio_decal_t *decal = &g_StudioDecals[i];
		if( !decal->used || !decal->projected ||
			decal->entityIndex != RI.currententity->index ||
			decal->model != RI.currententity->model ||
			decal->fragmentCount <= 0 )
			continue;

		const studio_decal_fragment_t *first = &decal->fragments[0];
		if( first->bodypartIndex < 0 ||
			first->bodypartIndex >= m_pStudioHeader->numbodyparts )
		{
			decal->projected = false;
			decal->fragmentCount = 0;
			continue;
		}

		R_StudioSetupModel( first->bodypartIndex, NULL, NULL );
		if( !m_pSubModel || m_nCurrentSubModelIndex != first->submodelIndex )
		{
			decal->projected = false;
			decal->fragmentCount = 0;
		}
	}

	int pendingSlots[MAX_STUDIO_DECAL_RECORDS];
	studio_decal_anchor_candidate_t candidates[MAX_STUDIO_DECAL_RECORDS];
	int pendingCount = 0;

	for( int i = 0; i < MAX_STUDIO_DECAL_RECORDS; ++i )
	{
		studio_decal_t *decal = &g_StudioDecals[i];
		if( !decal->used || decal->projected ||
			decal->entityIndex != RI.currententity->index )
			continue;

		if( decal->model && decal->model != RI.currententity->model )
		{
			decal->used = false;
			continue;
		}

		float direction[3], rayLengthSquared = 0.0f;
		for( int axis = 0; axis < 3; ++axis )
		{
			direction[axis] = decal->impactPosition[axis] - decal->rayStart[axis];
			rayLengthSquared += direction[axis] * direction[axis];
		}
		if( rayLengthSquared < 0.0001f )
			continue;

		studio_decal_anchor_candidate_t *candidate = &candidates[pendingCount];
		memset( candidate, 0, sizeof( *candidate ));
		candidate->rayDistance = 1.0e30f;
		candidate->closestDistanceSquared = 1.0e30f;
		candidate->bodypartIndex = -1;
		candidate->submodelIndex = -1;

		float rayLength = sqrtf( rayLengthSquared );
		for( int axis = 0; axis < 3; ++axis )
			candidate->direction[axis] = direction[axis] / rayLength;
		candidate->rayLength =
			rayLength + Q_max( decal->radius * 2.0f, 8.0f );
		pendingSlots[pendingCount++] = i;
	}

	if( pendingCount <= 0 )
		return;

	if( ( r_ragdoll_studio_decals_debug && r_ragdoll_studio_decals_debug->value > 0.0f ) )
		gEngfuncs.Con_Printf(
			"[Studio decals] Engine prepass: entity=%d pending=%d.\n",
			RI.currententity->index, pendingCount
		);

	/*
	 * First pass: inspect all selected body parts and keep the nearest ray
	 * intersection. The closest-point fallback is only retained as a
	 * secondary result; any real triangle intersection wins globally.
	 */
	for( int bodypart = 0; bodypart < m_pStudioHeader->numbodyparts; ++bodypart )
	{
		R_StudioSetupModel( bodypart, NULL, NULL );
		if( !m_pSubModel || !R_StudioBuildDecalVertices() )
			continue;

		for( int pending = 0; pending < pendingCount; ++pending )
		{
			studio_decal_t *decal =
				&g_StudioDecals[pendingSlots[pending]];
			studio_decal_anchor_candidate_t *candidate = &candidates[pending];

			studio_decal_anchor_context_t context;
			memset( &context, 0, sizeof( context ));
			context.decal = decal;
			context.hitBoneIndex = decal->boneIndex;
			context.bestRayDistance = 1.0e30f;
			context.bestClosestDistanceSquared = 1.0e30f;
			for( int axis = 0; axis < 3; ++axis )
				context.direction[axis] = candidate->direction[axis];

			context.rayLength = candidate->rayLength;
			R_StudioForEachSubModelTriangle(
				R_StudioFindDecalAnchorTriangle, &context );

			if( context.rayFound )
			{
				if( !candidate->rayFound ||
					context.bestRayDistance < candidate->rayDistance )
				{
					candidate->rayFound = true;
					candidate->rayDistance = context.bestRayDistance;
					candidate->bodypartIndex = bodypart;
					candidate->submodelIndex = m_nCurrentSubModelIndex;
				}
			}
			else if( !candidate->rayFound )
			{
				const float maximumDistance = decal->boneIndex < 0 ?
					Q_max( decal->radius * 0.75f, 2.0f ) :
					Q_max( decal->radius * 2.5f, 10.0f );
				if( context.bestClosestDistanceSquared <= maximumDistance * maximumDistance &&
					( !candidate->closestFound ||
					  context.bestClosestDistanceSquared < candidate->closestDistanceSquared ))
				{
					candidate->closestFound = true;
					candidate->closestDistanceSquared = context.bestClosestDistanceSquared;
					candidate->bodypartIndex = bodypart;
					candidate->submodelIndex = m_nCurrentSubModelIndex;
					for( int axis = 0; axis < 3; ++axis )
					{
						candidate->closestPoint[axis] = context.closestPoint[axis];
						candidate->closestNormal[axis] = context.closestNormal[axis];
					}
				}
			}
		}
	}

	/*
	 * Second pass: rebuild the chosen submodel's skinned vertices and create
	 * barycentric fragments there. The stored polygons then follow later
	 * animation/ragdoll pose changes exactly as the renderer's mesh does.
	 */
	for( int pending = 0; pending < pendingCount; ++pending )
	{
		studio_decal_t *decal =
			&g_StudioDecals[pendingSlots[pending]];
		studio_decal_anchor_candidate_t *candidate = &candidates[pending];
		if( !candidate->rayFound && !candidate->closestFound )
		{
			if( ( r_ragdoll_studio_decals_debug && r_ragdoll_studio_decals_debug->value > 0.0f ) &&
				decal->debugAttempts < 3 )
				gEngfuncs.Con_Printf(
					"[Studio decals] Projection miss: entity=%d id=%d bone=%d (no mesh triangle on ray or near impact point).\n",
					decal->entityIndex, decal->ragdollID, decal->boneIndex
				);
			++decal->debugAttempts;
			continue;
		}

		R_StudioSetupModel( candidate->bodypartIndex, NULL, NULL );
		if( !m_pSubModel || m_nCurrentSubModelIndex != candidate->submodelIndex ||
			!R_StudioBuildDecalVertices() )
			continue;

		if( candidate->rayFound )
		{
			for( int axis = 0; axis < 3; ++axis )
			{
				decal->anchorPosition[axis] =
					decal->rayStart[axis] +
					candidate->direction[axis] * candidate->rayDistance;
				decal->normal[axis] = -candidate->direction[axis];
			}
		}
		else
		{
			for( int axis = 0; axis < 3; ++axis )
			{
				decal->anchorPosition[axis] = candidate->closestPoint[axis];
				decal->normal[axis] = candidate->closestNormal[axis];
			}
			float toShooter[3];
			for( int axis = 0; axis < 3; ++axis )
				toShooter[axis] = decal->rayStart[axis] - decal->anchorPosition[axis];
			if( R_StudioDecalDot3( decal->normal, toShooter ) < 0.0f )
				for( int axis = 0; axis < 3; ++axis )
					decal->normal[axis] = -decal->normal[axis];
		}

		if( R_StudioDecalNormalize3( decal->normal ) < 0.0001f )
			continue;
		qboolean fragmentsBuilt = R_StudioBuildDecalFragments( decal );
		if( ( r_ragdoll_studio_decals_debug && r_ragdoll_studio_decals_debug->value > 0.0f ) &&
			decal->debugAttempts < 3 )
			gEngfuncs.Con_Printf(
				"[Studio decals] Projection %s: entity=%d id=%d bone=%d ray=%d closest=%d bodypart=%d submodel=%d fragments=%d ray-distance=%.2f.\n",
				fragmentsBuilt ? "built" : "empty",
				decal->entityIndex, decal->ragdollID, decal->boneIndex,
				candidate->rayFound ? 1 : 0, candidate->closestFound ? 1 : 0,
				candidate->bodypartIndex, candidate->submodelIndex,
				decal->fragmentCount, candidate->rayDistance
			);
		++decal->debugAttempts;
		if( fragmentsBuilt )
		{
			decal->model = RI.currententity->model;
			decal->projected = true;
			decal->age = ++g_StudioDecalClock;
		}
	}
}

static int R_StudioGetGeneratedBloodDecalTexture( void )
{
	static const char textureName[] = "ragdoll_studio_bloodmark_v1";
	static byte pixels[64 * 64 * 4];
	static qboolean pixelsBuilt;

	// Resolve by name every time: numeric GL texture IDs can change after
	// a video restart or renderer resource-table rebuild.
	g_StudioBloodDecalTexture = GL_FindTexture( textureName );
	if( g_StudioBloodDecalTexture > 0 )
		return g_StudioBloodDecalTexture;

	if( !pixelsBuilt )
	{
		for( int y = 0; y < 64; ++y )
		{
			for( int x = 0; x < 64; ++x )
			{
				float nx = ( (float)x + 0.5f - 32.0f ) / 32.0f;
				float ny = ( (float)y + 0.5f - 32.0f ) / 32.0f;
				float radius = sqrtf( nx * nx + ny * ny );
				float angle = atan2f( ny, nx );
				float edge = 0.77f + 0.10f * sinf( angle * 5.0f ) +
					0.055f * cosf( angle * 11.0f ) +
					0.035f * sinf( angle * 17.0f );
				float alpha = ( edge - radius ) * 14.0f;
				if( alpha < 0.0f ) alpha = 0.0f;
				if( alpha > 1.0f ) alpha = 1.0f;
				alpha = alpha * alpha * ( 3.0f - 2.0f * alpha );
				int offset = ( y * 64 + x ) * 4;
				pixels[offset + 0] = 255;
				pixels[offset + 1] = 255;
				pixels[offset + 2] = 255;
				pixels[offset + 3] = (byte)( alpha * 235.0f + 0.5f );
			}
		}
		pixelsBuilt = true;
	}

	g_StudioBloodDecalTexture = GL_CreateTexture(
		textureName, 64, 64, pixels, TF_CLAMP | TF_NOMIPMAP | TF_HAS_ALPHA );
	return g_StudioBloodDecalTexture;
}

#ifndef GL_COMBINE
#define GL_COMBINE 0x8570
#endif
#ifndef GL_COMBINE_RGB
#define GL_COMBINE_RGB 0x8571
#endif
#ifndef GL_COMBINE_ALPHA
#define GL_COMBINE_ALPHA 0x8572
#endif
#ifndef GL_SOURCE0_RGB
#define GL_SOURCE0_RGB 0x8580
#endif
#ifndef GL_SOURCE0_ALPHA
#define GL_SOURCE0_ALPHA 0x8588
#endif
#ifndef GL_SOURCE1_ALPHA
#define GL_SOURCE1_ALPHA 0x8589
#endif
#ifndef GL_OPERAND0_RGB
#define GL_OPERAND0_RGB 0x8590
#endif
#ifndef GL_OPERAND0_ALPHA
#define GL_OPERAND0_ALPHA 0x8598
#endif
#ifndef GL_OPERAND1_ALPHA
#define GL_OPERAND1_ALPHA 0x8599
#endif
#ifndef GL_PREVIOUS
#define GL_PREVIOUS 0x8578
#endif
#ifndef GL_SRC_COLOR
#define GL_SRC_COLOR 0x0300
#endif
#ifndef GL_SRC_ALPHA
#define GL_SRC_ALPHA 0x0302
#endif

static qboolean R_StudioCanMaskDecalAlpha( void )
{
	/* Texture-env combine is core from OpenGL 1.3; multitexture alone is not enough. */
	const qboolean textureEnvCombine =
		glConfig.version_major > 1 ||
		( glConfig.version_major == 1 && glConfig.version_minor >= 3 );
	return textureEnvCombine && glConfig.max_texture_units > 1;
}

static void R_StudioDrawDecalsForMesh(
	mstudiomesh_t *mesh, mstudiotexture_t *meshTexture, uint meshFlags )
{
	if( !RI.currententity || !mesh || g_nForceFaceFlags != 0 ||
		RI.currententity->curstate.rendermode == kRenderTransAdd )
		return;

	mstudiomesh_t *firstMesh =
		(mstudiomesh_t *)((byte *)m_pStudioHeader + m_pSubModel->meshindex);
	int meshIndex = (int)( mesh - firstMesh );
	if( meshIndex < 0 || meshIndex >= m_pSubModel->nummesh )
		return;

	float entityAlpha = 1.0f;
	if( !R_ModelOpaque( RI.currententity->curstate.rendermode ))
		entityAlpha = bound( 0.0f, RI.currententity->curstate.renderamt / 255.0f, 1.0f );
	if( entityAlpha <= 0.0f )
		return;

	const qboolean maskedMesh = FBitSet( meshFlags, STUDIO_NF_MASKED );
	const qboolean alphaMask = maskedMesh && meshTexture &&
		meshTexture->index > 0 && R_StudioCanMaskDecalAlpha();
	/* Never let marks bleed through masked holes on single-stage hardware. */
	if( maskedMesh && !alphaMask )
		return;

	qboolean anyDrawn = false;
	for( int i = 0; i < MAX_STUDIO_DECAL_RECORDS; ++i )
	{
		studio_decal_t *decal = &g_StudioDecals[i];
		if( !decal->used || !decal->projected ||
			decal->entityIndex != RI.currententity->index ||
			decal->model != RI.currententity->model ||
			decal->fragmentCount <= 0 ||
			(decal->textureIndex > 0 && !r_studio_decals.value) )
			continue;

		int texture = decal->textureIndex > 0 ?
			decal->textureIndex : R_StudioGetGeneratedBloodDecalTexture();
		if( texture <= 0 )
			continue;

		qboolean decalDrawing = false;
		for( int f = 0; f < decal->fragmentCount; ++f )
		{
			const studio_decal_fragment_t *fragment = &decal->fragments[f];
			if( fragment->bodypartIndex != m_nCurrentBodyPartIndex ||
				fragment->submodelIndex != m_nCurrentSubModelIndex ||
				fragment->meshIndex != meshIndex ||
				fragment->numVerts < 3 ||
				fragment->numVerts > MAX_STUDIO_DECAL_POLY_VERTS )
				continue;

			qboolean fragmentValid = true;
			for( int corner = 0; corner < 3; ++corner )
			{
				int vertexIndex = fragment->vertexIndex[corner];
				int normalIndex = fragment->normalIndex[corner];
				if( vertexIndex < 0 || vertexIndex >= m_pSubModel->numverts ||
					vertexIndex >= MAXSTUDIOVERTS ||
					normalIndex < 0 || normalIndex >= m_pSubModel->numnorms ||
					normalIndex >= MAXSTUDIOVERTS )
					fragmentValid = false;
			}
			if( !fragmentValid )
				continue;

			if( !decalDrawing )
			{
				GL_SelectTexture( XASH_TEXTURE0 );
				GL_Bind( XASH_TEXTURE0, texture );
				pglEnable( GL_TEXTURE_2D );
				pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
				if( alphaMask )
				{
					GL_SelectTexture( XASH_TEXTURE1 );
					GL_Bind( XASH_TEXTURE1, meshTexture->index );
					pglEnable( GL_TEXTURE_2D );
					pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE );
					pglTexEnvi( GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_REPLACE );
					pglTexEnvi( GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_PREVIOUS );
					pglTexEnvi( GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR );
					pglTexEnvi( GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_MODULATE );
					pglTexEnvi( GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_PREVIOUS );
					pglTexEnvi( GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA );
					pglTexEnvi( GL_TEXTURE_ENV, GL_SOURCE1_ALPHA, GL_TEXTURE );
					pglTexEnvi( GL_TEXTURE_ENV, GL_OPERAND1_ALPHA, GL_SRC_ALPHA );
					GL_SelectTexture( XASH_TEXTURE0 );
				}
				pglEnable( GL_BLEND );
				pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
				pglDepthMask( GL_FALSE );
				pglBegin( GL_TRIANGLES );
				decalDrawing = true;
				anyDrawn = true;
			}

			float tint[3] = { 1.0f, 1.0f, 1.0f };
			if( decal->textureIndex <= 0 )
			{
				if( decal->bloodColor == 2 )
				{
					tint[0] = 0.82f; tint[1] = 0.68f; tint[2] = 0.12f;
				}
				else if( decal->bloodColor == 1 )
				{
					tint[0] = 0.12f; tint[1] = 0.42f; tint[2] = 0.08f;
				}
				else
				{
					tint[0] = 0.58f; tint[1] = 0.018f; tint[2] = 0.012f;
				}
			}

			// Triangulate each clipped polygon into the current batch. Per-corner
			// lighting comes from the original studio normal indices.
			for( int fan = 1; fan + 1 < fragment->numVerts; ++fan )
			{
				const int polygonIndices[3] = { 0, fan, fan + 1 };
				for( int triCorner = 0; triCorner < 3; ++triCorner )
				{
					const studio_decal_vertex_t *decalVertex =
						&fragment->verts[polygonIndices[triCorner]];
					float position[3] = { 0.0f, 0.0f, 0.0f };
					float light[3] = { 0.0f, 0.0f, 0.0f };
					for( int sourceCorner = 0; sourceCorner < 3; ++sourceCorner )
					{
						const float weight = decalVertex->barycentric[sourceCorner];
						const int vertexIndex = fragment->vertexIndex[sourceCorner];
						const int normalIndex = fragment->normalIndex[sourceCorner];
						for( int axis = 0; axis < 3; ++axis )
						{
							position[axis] += weight * g_studio.verts[vertexIndex][axis];
							light[axis] += weight * g_studio.lightvalues[normalIndex][axis];
						}
					}
					for( int axis = 0; axis < 3; ++axis )
						position[axis] += decal->normal[axis] * 0.045f;

					pglColor4f(
						bound( 0.0f, light[0] * tint[0], 1.0f ),
						bound( 0.0f, light[1] * tint[1], 1.0f ),
						bound( 0.0f, light[2] * tint[2], 1.0f ),
						entityAlpha * (decal->textureIndex > 0 ? 1.0f : 0.92f) );
					if( alphaMask )
						GL_MultiTexCoord2f(
							XASH_TEXTURE1,
						decalVertex->baseTexcoord[0],
						decalVertex->baseTexcoord[1] );
					pglTexCoord2f( decalVertex->texcoord[0], decalVertex->texcoord[1] );
					pglVertex3fv( position );
				}
			}
		}
		if( decalDrawing )
		{
			pglEnd();
			if( r_ragdoll_studio_decals_debug && r_ragdoll_studio_decals_debug->value > 0.0f &&
				!decal->debugDrawReported )
			{
				gEngfuncs.Con_Printf(
					"[Studio decals] Drawing entity=%d mesh=%d fragments=%d texture=%d.\n",
					decal->entityIndex, meshIndex, decal->fragmentCount, texture );
				decal->debugDrawReported = true;
			}
		}
	}

	if( anyDrawn )
	{
		if( alphaMask )
		{
			GL_SelectTexture( XASH_TEXTURE1 );
			pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
			pglDisable( GL_TEXTURE_2D );
			GL_SelectTexture( XASH_TEXTURE0 );
			pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		}
		// Return to the state expected by the enclosing studio pass. Opaque
		// models write depth; translucent models keep alpha blending enabled.
		if( R_ModelOpaque( RI.currententity->curstate.rendermode ))
		{
			pglDepthMask( GL_TRUE );
			pglDisable( GL_BLEND );
		}
		else
		{
			pglDepthMask( GL_FALSE );
			pglEnable( GL_BLEND );
			pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		}
		pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	}
}

static int R_StudioQueueDecal(
	int entityIndex, int ragdollID, int boneIndex,
	const float *rayStart, const float *impactPosition,
	float radius, int bloodColor, int textureIndex, int flags )
{
	if( entityIndex <= 0 || ragdollID < 0 || !rayStart || !impactPosition ||
		(ragdollID > 0 && (boneIndex < 0 || boneIndex >= MAXSTUDIOBONES ||
			textureIndex != 0 || bloodColor < 0 || bloodColor > 2)) ||
		(ragdollID == 0 && (boneIndex != -1 ||
			(textureIndex == 0 && (bloodColor < 0 || bloodColor > 2)) ||
			(textureIndex > 0 && bloodColor != -1) || textureIndex < 0)) ||
		!( radius >= 0.5f && radius <= 32.0f ) ||
		!R_StudioDecalFinite3( rayStart ) ||
		!R_StudioDecalFinite3( impactPosition ))
	{
		if( ( r_ragdoll_studio_decals_debug && r_ragdoll_studio_decals_debug->value > 0.0f ) )
			gEngfuncs.Con_Printf(
				"[Studio decals] Engine rejected API input: entity=%d id=%d bone=%d radius=%.2f.\n",
				entityIndex, ragdollID, boneIndex, radius
			);
		return 0;
	}

	for( int i = 0; i < MAX_STUDIO_DECAL_RECORDS; ++i )
	{
		studio_decal_t *decal = &g_StudioDecals[i];
		if( !decal->used || decal->entityIndex != entityIndex )
			continue;

		if( ragdollID > 0 && decal->ragdollID > 0 && decal->ragdollID != ragdollID )
		{
			decal->used = false;
			continue;
		}

		qboolean duplicate = decal->textureIndex == textureIndex &&
			decal->bloodColor == bloodColor &&
			fabsf( decal->radius - radius ) < 0.05f;
		for( int axis = 0; axis < 3 && duplicate; ++axis )
			if( fabsf( decal->rayStart[axis] - rayStart[axis] ) > 0.01f ||
				fabsf( decal->impactPosition[axis] - impactPosition[axis] ) > 0.01f )
				duplicate = false;
		if( duplicate )
			return 1;
	}

	const int totalLimit = bound( 1, (int)r_studio_decals_limit.value, MAX_STUDIO_DECAL_RECORDS );
	const int entityLimit = bound( 1, (int)r_studio_decals_per_entity.value, totalLimit );
	int usedCount = 0;
	int entityCount = 0;
	int freeSlot = -1;
	int oldestGlobalSlot = -1;
	int oldestEntitySlot = -1;
	uint oldestGlobalAge = 0xFFFFFFFFu;
	uint oldestEntityAge = 0xFFFFFFFFu;
	for( int i = 0; i < MAX_STUDIO_DECAL_RECORDS; ++i )
	{
		studio_decal_t *candidate = &g_StudioDecals[i];
		if( !candidate->used )
		{
			if( freeSlot < 0 ) freeSlot = i;
			continue;
		}
		++usedCount;
		if( candidate->age < oldestGlobalAge )
		{
			oldestGlobalAge = candidate->age;
			oldestGlobalSlot = i;
		}
		if( candidate->entityIndex == entityIndex )
		{
			++entityCount;
			if( candidate->age < oldestEntityAge )
			{
				oldestEntityAge = candidate->age;
				oldestEntitySlot = i;
			}
		}
	}
	int slot = -1;
	if( entityCount >= entityLimit )
		slot = oldestEntitySlot;
	else if( usedCount >= totalLimit )
		slot = oldestGlobalSlot;
	else
		slot = freeSlot;
	if( slot < 0 )
		return 0;

	studio_decal_t *decal = &g_StudioDecals[slot];
	memset( decal, 0, sizeof( *decal ));
	decal->used = true;
	decal->entityIndex = entityIndex;
	decal->ragdollID = ragdollID;
	decal->boneIndex = boneIndex;
	decal->bloodColor = bloodColor;
	decal->textureIndex = textureIndex;
	decal->flags = flags;
	decal->radius = bound( 1.0f, radius, 32.0f );
	decal->age = ++g_StudioDecalClock;
	for( int axis = 0; axis < 3; ++axis )
	{
		decal->rayStart[axis] = rayStart[axis];
		decal->impactPosition[axis] = impactPosition[axis];
	}
	if( ( r_ragdoll_studio_decals_debug && r_ragdoll_studio_decals_debug->value > 0.0f ) )
		gEngfuncs.Con_Printf(
			"[Studio decals] Engine queued: entity=%d id=%d bone=%d radius=%.2f start=(%.1f %.1f %.1f) impact=(%.1f %.1f %.1f).\n",
			entityIndex, ragdollID, boneIndex, decal->radius,
			rayStart[0], rayStart[1], rayStart[2],
			impactPosition[0], impactPosition[1], impactPosition[2]
		);
	return 1;
}

static int R_StudioDecalShoot(
	int entityIndex, int ragdollID, int boneIndex,
	const float *rayStart, const float *impactPosition,
	float radius, int bloodColor )
{
	return R_StudioQueueDecal(
		entityIndex, ragdollID, boneIndex, rayStart, impactPosition,
		radius, bloodColor, 0, 0 );
}

static int R_StudioDecalProject(
	int entityIndex, const float *rayStart, const float *impactPosition,
	int textureIndex, int flags, float scale )
{
	if( !r_studio_decals.value || textureIndex <= 0 || textureIndex >= MAX_TEXTURES ||
		!rayStart || !impactPosition ||
		!R_StudioDecalFinite3( rayStart ) ||
		!R_StudioDecalFinite3( impactPosition ))
		return 0;

	int width = 1, height = 1;
	R_GetDecalDimensions( textureIndex, &width, &height );
	const float decalScale = bound( 0.01f, scale, 16.0f );
	const float radius = bound(
		1.0f, Q_max( width, height ) * 0.5f / decalScale, 32.0f );

	return R_StudioQueueDecal(
		entityIndex, 0, -1, rayStart, impactPosition,
		radius, -1, textureIndex, flags );
}

#define STUDIO_DECAL_SAVE_TAG 0x5354

/*
 * Append renderer-owned studio decals to the engine's existing save list.
 * Only impact data is serialized; barycentric fragments are rebuilt against
 * the restored model so vertex and normal indices never survive topology changes.
 */
int R_StudioCreateDecalList( decallist_t *pList, int count )
{
	if( !pList || count < 0 )
		return 0;

	int added = 0;
	for( int i = 0; i < MAX_STUDIO_DECAL_RECORDS; ++i )
	{
		const studio_decal_t *decal = &g_StudioDecals[i];
		if( !decal->used || decal->entityIndex <= 0 ||
			count + added >= MAX_RENDER_DECALS * 2 )
			continue;

		decallist_t *entry = &pList[count + added];
		memset( entry, 0, sizeof( *entry ));
		entry->entityIndex = (short)decal->entityIndex;
		entry->depth = (byte)( decal->age & 0xFF );
		entry->flags = FDECAL_STUDIO;
		entry->scale = decal->radius;

		float saveNormal[3];
		if( decal->projected && R_StudioDecalFinite3( decal->normal ))
		{
			VectorCopy( decal->normal, saveNormal );
			VectorCopy( decal->anchorPosition, entry->position );
		}
		else
		{
			VectorSubtract( decal->rayStart, decal->impactPosition, saveNormal );
			VectorCopy( decal->impactPosition, entry->position );
		}
		if( !R_StudioDecalFinite3( entry->position ) ||
			!R_StudioDecalFinite3( saveNormal ) ||
			R_StudioDecalNormalize3( saveNormal ) < 0.0001f )
			continue;
		VectorCopy( saveNormal, entry->impactPlaneNormal );

		entry->studio_state.sequence = STUDIO_DECAL_SAVE_TAG;
		entry->studio_state.frame = 1;
		entry->studio_state.skin = decal->textureIndex > 0 ? 1 : 2;
		entry->studio_state.body = decal->bloodColor >= 0 ?
			(byte)bound( 0, decal->bloodColor, 2 ) : 0;
		memcpy( entry->studio_state.poseparam, &decal->flags, sizeof( decal->flags ));

		if( decal->textureIndex > 0 )
		{
			if( !R_GetTexture( decal->textureIndex ) ||
				!R_GetTexture( decal->textureIndex )->name )
				continue;
			COM_FileBase( R_GetTexture( decal->textureIndex )->name,
				entry->name, sizeof( entry->name ));
			if( !entry->name[0] )
				continue;
		}
		else
		{
			Q_strncpy( entry->name, "studio_bloodmark", sizeof( entry->name ));
		}

		++added;
	}
	return added;
}

/*
 * Restore a serialized studio mark as a pending projection. The server
 * resolves ordinary decal names back to texture indices before this call.
 */
void R_StudioRestoreDecal( const decallist_t *entry, int textureIndex )
{
	if( !entry || entry->studio_state.sequence != STUDIO_DECAL_SAVE_TAG ||
		entry->entityIndex <= 0 ||
		!R_StudioDecalFinite3( entry->position ) ||
		!R_StudioDecalFinite3( entry->impactPlaneNormal ))
		return;

	const qboolean bloodMark = entry->studio_state.skin == 2;
	if( !bloodMark && ( entry->studio_state.skin != 1 || textureIndex <= 0 ))
		return;

	const int bloodColor = bloodMark ?
		bound( 0, (int)entry->studio_state.body, 2 ) : -1;
	int flags = 0;
	memcpy( &flags, entry->studio_state.poseparam, sizeof( flags ));
	const float radius = bound( 0.5f, entry->scale, 32.0f );
	float rayStart[3];
	for( int axis = 0; axis < 3; ++axis )
		rayStart[axis] = entry->position[axis] +
			entry->impactPlaneNormal[axis] * 64.0f;

	R_StudioQueueDecal(
		entry->entityIndex, 0, -1, rayStart, entry->position,
		radius, bloodColor, bloodMark ? 0 : textureIndex, flags );
}

void R_StudioClearDecals( int entityIndex )
{
	if( entityIndex <= 0 )
	{
		memset( g_StudioDecals, 0, sizeof( g_StudioDecals ));
		g_StudioDecalClock = 0;
		return;
	}

	for( int i = 0; i < MAX_STUDIO_DECAL_RECORDS; ++i )
	{
		if( g_StudioDecals[i].used &&
			g_StudioDecals[i].entityIndex == entityIndex )
			memset( &g_StudioDecals[i], 0, sizeof( g_StudioDecals[i] ));
	}
}



/*
===============
R_StudioCheckBBox

===============
*/
static int R_StudioCheckBBox( void )
{
	if( !RI.currententity || !RI.currentmodel )
		return false;

	qboolean visible = R_StudioComputeBBox( NULL );
	if( g_studioAmbientCollecting )
	{
		g_studioAmbientTested++;
		if( visible )
			R_StudioAmbientCollect( RI.currententity );
	}
	return visible;
}

/*
===============
pfnStudioEntityLight

===============
*/
static void R_StudioEntityLight( alight_t *lightinfo )
{
	float		lstrength[MAX_LOCALLIGHTS];
	cl_entity_t	*ent = RI.currententity;

	g_studio.numlocallights = 0;

	if( !ent || !r_dynamic->value )
		return;

	for( int i = 0; i < MAX_LOCALLIGHTS; i++ )
		lstrength[i] = 0;

	vec3_t origin;
	Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, origin );
	float dist2 = 1000000.0f;
	int k = 0;

	for( int lnum = 0; lnum < MAX_ELIGHTS; lnum++ )
	{
		dlight_t *el = &tr.elights[lnum];

		if( el->die < g_studio.time || el->radius <= 0.0f )
			continue;

		if(( el->key & 0xFFF ) == ent->index )
		{
			int	att = (el->key >> 12) & 0xF;

			if( att ) VectorCopy( ent->attachment[att], el->origin );
			else VectorCopy( ent->origin, el->origin );
		}

		vec3_t mid;
		VectorSubtract( origin, el->origin, mid );

		float f = DotProduct( mid, mid );
		float r2 = el->radius * el->radius;

		float minstrength;
		if( f > r2 ) minstrength = r2 / f;
		else minstrength = 1.0f;

		if( minstrength > 0.05f )
		{
			if( g_studio.numlocallights >= MAX_LOCALLIGHTS )
			{
				k = -1;
				for( int j = 0; j < g_studio.numlocallights; j++ )
				{
					if( lstrength[j] < dist2 && lstrength[j] < minstrength )
					{
						dist2 = lstrength[j];
						k = j;
					}
				}
			}
			else k = g_studio.numlocallights;

			if( k != -1 )
			{
				g_studio.locallightcolor[k][0] = LinearGammaTable( el->color.r << 2 );
				g_studio.locallightcolor[k][1] = LinearGammaTable( el->color.g << 2 );
				g_studio.locallightcolor[k][2] = LinearGammaTable( el->color.b << 2 );
				g_studio.locallightR2[k] = r2;
				g_studio.locallight[k] = el;
				lstrength[k] = minstrength;

				if( k >= g_studio.numlocallights )
					g_studio.numlocallights = k + 1;
			}
		}
	}
}

/*
===============
R_StudioSetupLighting

===============
*/
static void R_StudioSetupLighting( alight_t *plight )
{
	float scale = 1.0f;

	R_StudioAmbientDebugLightingSetup( RI.currententity, m_pStudioHeader, plight );

	if( !m_pStudioHeader || !plight )
		return;

	if( RI.currententity != NULL )
		scale = RI.currententity->curstate.scale;

	g_studio.ambientlight = plight->ambientlight;
	g_studio.shadelight = plight->shadelight;
	VectorCopy( plight->plightvec, g_studio.lightvec );

	for( int i = 0; i < m_pStudioHeader->numbones; i++ )
	{
		Matrix3x4_VectorIRotate( g_studio.lighttransform[i], plight->plightvec, g_studio.blightvec[i] );
		if( scale > 1.0f ) VectorNormalize( g_studio.blightvec[i] ); // in case model may be scaled
	}

	VectorCopy( plight->color, g_studio.lightcolor );

	// This callback is used by both the built-in renderer and the client
	// StudioModelRenderer path, so the dump captures the lighting state
	// immediately before either path submits the model.
	R_StudioAmbientDumpDrawLighting( RI.currententity );
}

/*
===============
R_StudioLighting

===============
*/
static void R_StudioLightingWithAmbient(
	float *lv, int bone, int flags, vec3_t normal, float ambientLight )
{
	if( FBitSet( flags, STUDIO_NF_FULLBRIGHT ))
	{
		*lv = 1.0f;
		return;
	}

	float illum = ambientLight;

	if( FBitSet( flags, STUDIO_NF_FLATSHADE ))
	{
		illum += g_studio.shadelight * 0.8f;
	}
	else
	{
		float lightcos;
		if( bone != -1 ) lightcos = DotProduct( normal, g_studio.blightvec[bone] );
		else lightcos = DotProduct( normal, g_studio.lightvec ); // -1 colinear, 1 opposite
		if( lightcos > 1.0f ) lightcos = 1.0f;

		illum += g_studio.shadelight;

		float r = SHADE_LAMBERT;

 		// do modified hemispherical lighting
		if( r <= 1.0f )
		{
			r += 1.0f;
			lightcos = (( r - 1.0f ) - lightcos) / r;
			if( lightcos > 0.0f )
				illum += g_studio.shadelight * lightcos;
		}
		else
		{
			lightcos = (lightcos + ( r - 1.0f )) / r;
			if( lightcos > 0.0f )
				illum -= g_studio.shadelight * lightcos;
		}

		illum = Q_max( illum, 0.0f );
	}

	illum = Q_min( illum, 255.0f );

	*lv = LightToTexGamma( illum * 4 ) / 1023.0f;
}

static void R_StudioLighting( float *lv, int bone, int flags, vec3_t normal )
{
	R_StudioLightingWithAmbient(
		lv, bone, flags, normal, g_studio.ambientlight );
}

/*
 * Evaluate Valve's six-lobe ambient-cube basis using a world-space normal.
 * The cache stores linear-light RGB; each squared normal component weights
 * the matching positive or negative axis sample.
 */
/*
 * Adapted eight-corner trilinear probe interpolation. Invalid or stale grid
 * corners are omitted and the remaining interpolation weights are normalized,
 * matching the behavior of Quake III's runtime entity-lighting grid lookup.
 */
static qboolean R_StudioAmbientGridInterpolate(
	const cached_ambient_cube_t *cache, vec3_t result[STUDIO_AMBIENT_AXES] )
{
	if( !cache || !tr.worldmodel || !tr.worldmodel->nodes )
		return false;

	const float spacing = Q_min( 4096.0f, Q_max( 32.0f, r_studio_ambient_grid_spacing.value ));
	R_StudioAmbientGridEnsureSpacing( spacing );

	int base[3];
	float fraction[3];
	for( int axis = 0; axis < 3; ++axis )
	{
		const float gridPosition = cache->sampleOrigin[axis] / spacing;
		base[axis] = (int)floorf( gridPosition );
		fraction[axis] = gridPosition - base[axis];
	}

	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; ++axis )
		VectorClear( result[axis] );

	float totalFactor = 0.0f;
	const double staticAgeLimit = Q_max( 2.0, r_studio_ambient_static_interval.value * 3.0 );

	for( int corner = 0; corner < 8; ++corner )
	{
		int coord[3];
		float factor = 1.0f;
		for( int axis = 0; axis < 3; ++axis )
		{
			if( corner & ( 1 << axis ))
			{
				coord[axis] = base[axis] + 1;
				factor *= fraction[axis];
			}
			else
			{
				coord[axis] = base[axis];
				factor *= 1.0f - fraction[axis];
			}
		}
		if( factor <= 0.000001f )
			continue;

		studio_ambient_grid_probe_t *probe =
			R_StudioAmbientGridFind( tr.worldmodel, coord );
		if( !probe || ( probe->validMask & STUDIO_AMBIENT_ALL_AXES ) != STUDIO_AMBIENT_ALL_AXES )
			continue;

		cached_ambient_cube_t cornerCache = *cache;
		VectorCopy( probe->origin, cornerCache.sampleOrigin );
		VectorCopy( probe->origin, cornerCache.entityOrigin );
		cornerCache.rayOffset = Q_max( spacing * 0.02f, 0.1f );
		cornerCache.boundsRadius = spacing * 0.25f;
		qboolean validCorner = true;

		for( int axis = 0; axis < STUDIO_AMBIENT_AXES; ++axis )
		{
			const uint axisBit = BIT( axis );
			const double age = g_studioAmbientNow - probe->sampleTime[axis];
			const double ageLimit = ( probe->animatedMask & axisBit ) ?
				STUDIO_AMBIENT_SPATIAL_ANIMATED_TTL : staticAgeLimit;
			if( age < 0.0 || age > ageLimit )
			{
				validCorner = false;
				break;
			}

			vec3_t rayStart;
			mleaf_t *rayLeaf = NULL;
			if( !R_StudioAmbientPrepareRay( &cornerCache, axis, rayStart, &rayLeaf ) ||
				!rayLeaf || rayLeaf != probe->leaf[axis] )
			{
				validCorner = false;
				break;
			}
		}

		if( !validCorner )
			continue;

		for( int axis = 0; axis < STUDIO_AMBIENT_AXES; ++axis )
			VectorMA( result[axis], factor, probe->cube[axis], result[axis] );
		totalFactor += factor;
	}

	if( totalFactor <= 0.000001f )
		return false;

	const float inverseFactor = 1.0f / totalFactor;
	for( int axis = 0; axis < STUDIO_AMBIENT_AXES; ++axis )
		VectorScale( result[axis], inverseFactor, result[axis] );
	return true;
}

static qboolean R_StudioAmbientCubeEvaluate(
	const vec3_t worldNormal, vec3_t ambientLinear )
{
	const int index = R_StudioAmbientCacheIndex( RI.currententity );
	if( index < 0 || index >= STUDIO_AMBIENT_CACHE_COUNT )
		return false;

	cached_ambient_cube_t *cache = &g_studioAmbientCache[index];
	qboolean useGrid = false;
	if( r_studio_ambient_grid.value )
	{
		const float spacing = Q_min( 4096.0f, Q_max( 32.0f, r_studio_ambient_grid_spacing.value ));
		if( !cache->gridFrameValid || cache->gridFrame != (uint)tr.framecount ||
			fabsf( cache->gridSpacing - spacing ) > 0.01f )
		{
			cache->gridValid = R_StudioAmbientGridInterpolate( cache, cache->gridCube );
			if( cache->gridValid )
				g_studioAmbientGridHits++;
			else
				g_studioAmbientGridMisses++;
			cache->gridFrame = (uint)tr.framecount;
			cache->gridFrameValid = true;
			cache->gridSpacing = spacing;
		}
		useGrid = cache->gridValid;
	}
	if( !( cache->flags & STUDIO_AMBIENT_VALID ) && !useGrid )
		return false;

	const vec3_t *cube = useGrid ? cache->gridCube : cache->cube;
	vec3_t normal;
	VectorCopy( worldNormal, normal );
	const float normalLength = VectorLength( normal );
	if( normalLength <= 0.0001f )
		return false;
	VectorScale( normal, 1.0f / normalLength, normal );

	const int xAxis = normal[0] < 0.0f ? 1 : 0;
	const int yAxis = normal[1] < 0.0f ? 3 : 2;
	const int zAxis = normal[2] < 0.0f ? 5 : 4;
	const float xWeight = normal[0] * normal[0];
	const float yWeight = normal[1] * normal[1];
	const float zWeight = normal[2] * normal[2];

	for( int channel = 0; channel < 3; ++channel )
	{
		ambientLinear[channel] =
			cube[xAxis][channel] * xWeight +
			cube[yAxis][channel] * yWeight +
			cube[zAxis][channel] * zWeight;
		ambientLinear[channel] = Q_max( ambientLinear[channel], 0.0f );
	}
	return true;
}

/*
 * Studio's legacy lighting combines a single ambient scalar with one
 * directional term. When a valid ambient cube is available, replace only
 * that scalar ambient contribution. Keep the existing directional light
 * colour/vector and let R_LightLambert continue to add local dynamic lights.
 */
static void R_StudioLightingColor(
	vec3_t out, int bone, int flags, vec3_t normal, vec3_t worldNormal )
{
	if( !r_studio_ambient_cube.value ||
		FBitSet( flags, STUDIO_NF_FULLBRIGHT | STUDIO_NF_FLATSHADE ))
	{
		float legacyLight;
		R_StudioLighting( &legacyLight, bone, flags, normal );
		VectorScale( g_studio.lightcolor, legacyLight, out );
		return;
	}

	vec3_t ambientLinear;
	if( !R_StudioAmbientCubeEvaluate( worldNormal, ambientLinear ))
	{
		float legacyLight;
		R_StudioLighting( &legacyLight, bone, flags, normal );
		VectorScale( g_studio.lightcolor, legacyLight, out );
		return;
	}

	float directLight;
	R_StudioLightingWithAmbient(
		&directLight, bone, flags, normal, 0.0f );

	for( int channel = 0; channel < 3; ++channel )
	{
		const float directGamma = R_StudioAmbientClamp(
			g_studio.lightcolor[channel] * directLight, 0.0f, 1.0f );
		// R_StudioAmbientToLinear uses the same squared-gamma approximation
		// for the six sampled directions. Convert the legacy directional term
		// into that space before adding the two illumination contributions.
		const float directLinear = directGamma * directGamma;
		const float totalLinear = R_StudioAmbientClamp(
			ambientLinear[channel] + directLinear, 0.0f, 1.0f );
		out[channel] = sqrtf( totalLinear );
	}
}

/*
====================
R_LightLambert

====================
*/
static void R_LightLambert( vec4_t light[MAX_LOCALLIGHTS], const vec3_t normal, const vec3_t color, byte *out )
{
	if( !g_studio.numlocallights )
	{
		VectorScale( color, 255.0f, out );
		return;
	}

	vec3_t finalLight = { 0, 0, 0 };

	for( int i = 0; i < g_studio.numlocallights; i++ )
	{
		float r = DotProduct( normal, light[i] );
		if( likely( !tr.fFlipViewModel ))
			r = -r;

		if( r > 0.0f )
		{
			if( light[i][3] == 0.0f )
			{
				float r2 = DotProduct( light[i], light[i] );

				if( r2 > 0.0f )
					light[i][3] = g_studio.locallightR2[i] / ( r2 * sqrt( r2 ));
				else light[i][3] = 0.0001f;
			}

			float temp = r * light[i][3];

			vec3_t localLight;
			VectorAddScalar( g_studio.locallightcolor[i], temp, localLight );
			VectorAdd( finalLight, localLight, finalLight );
		}
	}

	if( !VectorIsNull( finalLight ))
	{
		for( int i = 0; i < 3; i++ )
		{
			float c = finalLight[i] + LinearGammaTable( color[i] * 1023.0f );

			if( c > 1023.0f )
				out[i] = 255;
			else
				out[i] = ScreenGammaTable( c ) >> 2;
		}
	}
	else
	{
		VectorScale( color, 255.0f, out );
	}
}


static void R_StudioApplyAmbientRim( vec3_t color, int vertexIndex, int normalIndex )
{
	if( !r_studio_rimlight.value ||
		r_studio_rimlight_strength.value <= 0.0f ||
		!r_studio_ambient_cube.value ||
		!RI.currententity ||
		RI.currententity->curstate.rendermode == kRenderTransAdd ||
		FBitSet( g_nFaceFlags, STUDIO_NF_FULLBRIGHT | STUDIO_NF_FLATSHADE | STUDIO_NF_ADDITIVE ))
		return;

	if( vertexIndex < 0 || vertexIndex >= MAXSTUDIOVERTS ||
		normalIndex < 0 || normalIndex >= MAXSTUDIOVERTS )
		return;

	vec3_t normal, viewDir, ambientLinear;
	VectorCopy( g_studio.worldnorms[normalIndex], normal );

	float normalLength = VectorLength( normal );
	if( normalLength <= 0.0001f )
		return;
	VectorScale( normal, 1.0f / normalLength, normal );

	VectorSubtract( RI.rvp.vieworigin, g_studio.verts[vertexIndex], viewDir );
	float viewLength = VectorLength( viewDir );
	if( viewLength <= 0.0001f )
		return;
	VectorScale( viewDir, 1.0f / viewLength, viewDir );

	// A squared Fresnel-style term emphasizes grazing view angles.
	float facing = fabsf( DotProduct( normal, viewDir ));
	facing = Q_min( 1.0f, Q_max( 0.0f, facing ));

	float rim = 1.0f - facing;
	rim *= rim;

	if( rim <= 0.0001f )
		return;

	if( !R_StudioAmbientCubeEvaluate( normal, ambientLinear ))
		return;

	const float strength = Q_min(
		1.0f, Q_max( 0.0f, r_studio_rimlight_strength.value ));
	const float rimAmount = rim * strength;

	// The base studio color is gamma-space. Add the ambient rim in the
	// same squared-gamma linear approximation used by the ambient cube.
	for( int channel = 0; channel < 3; ++channel )
	{
		const float baseLinear = color[channel] * color[channel];
		const float totalLinear = Q_min(
			1.0f, Q_max( 0.0f, baseLinear + ambientLinear[channel] * rimAmount ));
		color[channel] = sqrtf( totalLinear );
	}
}


/*
 * Optional CPU Blinn-Phong highlight using the studio's main directional
 * light. The world-space normal and vertex position are prepared alongside
 * the ambient-cube lighting data. This deliberately does not add BSP traces.
 */
static void R_StudioApplySpecular( byte *color, int vertexIndex, int normalIndex )
{
	if( !r_studio_specular.value ||
		r_studio_specular_strength.value <= 0.0f ||
		g_studio.shadelight <= 0.0f ||
		!RI.currententity ||
		RI.currententity->curstate.rendermode == kRenderTransAdd ||
		FBitSet( g_nFaceFlags, STUDIO_NF_FULLBRIGHT | STUDIO_NF_FLATSHADE |
			STUDIO_NF_ADDITIVE | STUDIO_NF_CHROME ))
		return;

	if( vertexIndex < 0 || vertexIndex >= MAXSTUDIOVERTS ||
		normalIndex < 0 || normalIndex >= MAXSTUDIOVERTS )
		return;

	vec3_t normal, viewDir, lightDir, halfDir;
	VectorCopy( g_studio.worldnorms[normalIndex], normal );

	float length = VectorLength( normal );
	if( length <= 0.0001f )
		return;
	VectorScale( normal, 1.0f / length, normal );

	// Match the renderer's flipped-viewmodel lighting convention.
	if( tr.fFlipViewModel )
		VectorNegate( normal, normal );

	VectorSubtract( RI.rvp.vieworigin, g_studio.verts[vertexIndex], viewDir );
	length = VectorLength( viewDir );
	if( length <= 0.0001f )
		return;
	VectorScale( viewDir, 1.0f / length, viewDir );

	// GoldSrc's studio light vector points opposite the incoming light.
	VectorNegate( g_studio.lightvec, lightDir );
	length = VectorLength( lightDir );
	if( length <= 0.0001f )
		return;
	VectorScale( lightDir, 1.0f / length, lightDir );

	const float ndotl = DotProduct( normal, lightDir );
	if( ndotl <= 0.0f )
		return;

	VectorAdd( lightDir, viewDir, halfDir );
	length = VectorLength( halfDir );
	if( length <= 0.0001f )
		return;
	VectorScale( halfDir, 1.0f / length, halfDir );

	const float ndoth = Q_max( 0.0f, DotProduct( normal, halfDir ));
	const float power = Q_min( 128.0f,
		Q_max( 1.0f, r_studio_specular_power.value ));
	const float strength = Q_min( 1.0f,
		Q_max( 0.0f, r_studio_specular_strength.value ));
	const float lightScale = Q_min( 1.0f,
		Q_max( 0.0f, g_studio.shadelight / 255.0f ));

	const float highlight = strength * powf( ndoth, power ) *
		ndotl * lightScale;

	if( highlight <= 0.0001f )
		return;

	// Add the highlight in the same squared-gamma approximation used by
	// the ambient-cube path.
	for( int channel = 0; channel < 3; ++channel )
	{
		const float base = color[channel] / 255.0f;
		const float lightColor = Q_min( 1.0f,
			Q_max( 0.0f, g_studio.lightcolor[channel] ));
		const float specular = highlight * lightColor;
		const float total = Q_min( 1.0f,
			base * base + specular * specular );

		color[channel] = (byte)( sqrtf( total ) * 255.0f + 0.5f );
	}
}


/*
 * Add colored Blinn-Phong highlights from the local dynamic lights already
 * selected for this studio entity. Their world-space origins and linear
 * colors are reused; no additional light collection or BSP traces occur.
 */
static void R_StudioApplyDynamicSpecular( byte *color, int vertexIndex, int normalIndex )
{
	if( !r_studio_specular.value ||
		!r_studio_specular_dlights.value ||
		r_studio_specular_strength.value <= 0.0f ||
		!r_dynamic->value ||
		!RI.currententity ||
		RI.currententity->curstate.rendermode == kRenderTransAdd ||
		FBitSet( g_nFaceFlags, STUDIO_NF_FULLBRIGHT | STUDIO_NF_FLATSHADE |
			STUDIO_NF_ADDITIVE | STUDIO_NF_CHROME ))
		return;

	if( vertexIndex < 0 || vertexIndex >= MAXSTUDIOVERTS ||
		normalIndex < 0 || normalIndex >= MAXSTUDIOVERTS )
		return;

	vec3_t normal, viewDir;
	VectorCopy( g_studio.worldnorms[normalIndex], normal );

	float length = VectorLength( normal );
	if( length <= 0.0001f )
		return;
	VectorScale( normal, 1.0f / length, normal );

	// Match the existing flipped-viewmodel lighting convention.
	if( tr.fFlipViewModel )
		VectorNegate( normal, normal );

	VectorSubtract( RI.rvp.vieworigin, g_studio.verts[vertexIndex], viewDir );
	length = VectorLength( viewDir );
	if( length <= 0.0001f )
		return;
	VectorScale( viewDir, 1.0f / length, viewDir );

	const float power = Q_min( 128.0f,
		Q_max( 1.0f, r_studio_specular_power.value ));
	const float strength = Q_min( 1.0f,
		Q_max( 0.0f, r_studio_specular_strength.value ));

	vec3_t specularLinear = { 0.0f, 0.0f, 0.0f };

	for( int i = 0; i < g_studio.numlocallights; ++i )
	{
		dlight_t *light = g_studio.locallight[i];
		if( !light )
			continue;

		const float radiusSq = g_studio.locallightR2[i];
		if( radiusSq <= 0.0f )
			continue;

		vec3_t lightDir, halfDir;
		VectorSubtract( light->origin, g_studio.verts[vertexIndex], lightDir );

		const float distanceSq = DotProduct( lightDir, lightDir );
		if( distanceSq <= 0.0001f )
			continue;

		length = sqrtf( distanceSq );
		VectorScale( lightDir, 1.0f / length, lightDir );

		const float ndotl = DotProduct( normal, lightDir );
		if( ndotl <= 0.0f )
			continue;

		VectorAdd( lightDir, viewDir, halfDir );
		length = VectorLength( halfDir );
		if( length <= 0.0001f )
			continue;
		VectorScale( halfDir, 1.0f / length, halfDir );

		const float ndoth = Q_max( 0.0f, DotProduct( normal, halfDir ));

		// Match the inverse-square distance falloff used by R_LightLambert.
		const float attenuation = Q_min( 1.0f, radiusSq / distanceSq );
		const float highlight = strength * powf( ndoth, power ) *
			ndotl * attenuation;

		if( highlight <= 0.0001f )
			continue;

		for( int channel = 0; channel < 3; ++channel )
		{
			// locallightcolor is already converted to the renderer's
			// linear-light table range (0..1023).
			const float lightColor = Q_min( 1.0f, Q_max(
				0.0f, g_studio.locallightcolor[i][channel] / 1023.0f ));

			specularLinear[channel] += highlight * lightColor;
		}
	}


	/*
	 * World dynamic lights live in gp_dlights, not tr.elights. Evaluate
	 * them independently so explosions and other TE_DLIGHT effects can
	 * produce highlights even when this entity has no attached elights.
	 */
	if( gp_dlights )
	{
		for( int i = 0; i < MAX_DLIGHTS; ++i )
		{
			dlight_t *light = &gp_dlights[i];

			if( light->die < g_studio.time || light->radius <= 0.0f )
				continue;

			// R_AddDynamicLights treats minlight as the inner cutoff
			// subtracted from the light's world-space radius.
			const float effectiveRadius = light->radius - light->minlight;
			if( effectiveRadius <= 0.0f )
				continue;

			vec3_t lightDir, halfDir;
			VectorSubtract(
				light->origin, g_studio.verts[vertexIndex], lightDir );

			const float distanceSq = DotProduct( lightDir, lightDir );
			if( distanceSq <= 0.0001f )
				continue;

			const float distance = sqrtf( distanceSq );
			if( distance >= effectiveRadius )
				continue;

			VectorScale( lightDir, 1.0f / distance, lightDir );

			const float ndotl = DotProduct( normal, lightDir );
			if( ndotl <= 0.0f )
				continue;

			VectorAdd( lightDir, viewDir, halfDir );
			length = VectorLength( halfDir );
			if( length <= 0.0001f )
				continue;
			VectorScale( halfDir, 1.0f / length, halfDir );

			const float ndoth = Q_max( 0.0f, DotProduct( normal, halfDir ));

			// Smooth radial fade to zero at the effective light radius.
			const float attenuation = Q_max(
				0.0f, 1.0f - distance / effectiveRadius );

			const float highlight = strength * powf( ndoth, power ) *
				ndotl * attenuation;

			if( highlight <= 0.0001f )
				continue;

			const float lightColor[3] =
			{
				LinearGammaTable( light->color.r << 2 ) / 1023.0f,
				LinearGammaTable( light->color.g << 2 ) / 1023.0f,
				LinearGammaTable( light->color.b << 2 ) / 1023.0f
			};

			for( int channel = 0; channel < 3; ++channel )
				specularLinear[channel] += highlight * lightColor[channel];
		}
	}

	if( VectorIsNull( specularLinear ))
		return;

	// Accumulate the colored dynamic-light highlights in linear space.
	for( int channel = 0; channel < 3; ++channel )
	{
		const float base = color[channel] / 255.0f;
		const float total = Q_min( 1.0f,
			base * base + specularLinear[channel] );

		color[channel] = (byte)( sqrtf( total ) * 255.0f + 0.5f );
	}
}

static void R_StudioHeatVertexColor( const float position[3], byte color[4] );

static void R_StudioSetColorArray( short *ptricmds, vec3_t *pstudionorms, byte *color )
{
	if( g_studioHeatActive )
	{
		R_StudioHeatVertexColor( g_studio.verts[ptricmds[0]], color );
		return;
	}

	const int vertexIndex = ptricmds[0];
	const int normalIndex = ptricmds[1];
	vec3_t lightColor;

	VectorCopy( g_studio.lightvalues[normalIndex], lightColor );
	R_StudioApplyAmbientRim( lightColor, vertexIndex, normalIndex );

	color[3] = tr.blend * 255;
	R_LightLambert(
		g_studio.lightpos[vertexIndex],
		pstudionorms[normalIndex],
		lightColor,
		color );

	R_StudioApplySpecular( color, vertexIndex, normalIndex );
	R_StudioApplyDynamicSpecular( color, vertexIndex, normalIndex );
}

static void R_StudioSetColorBegin( short *ptricmds, vec3_t *pstudionorms )
{
	rgba_t color;

	R_StudioSetColorArray( ptricmds, pstudionorms, color );
	pglColor4ubv( color );
}

/*
====================
R_LightStrength

====================
*/
static void R_LightStrength( int bone, vec3_t localpos, vec4_t light[MAX_LOCALLIGHTS] )
{
	if( g_studio.lightage[bone] != g_studio.framecount )
	{
		for( int i = 0; i < g_studio.numlocallights; i++ )
		{
			dlight_t *el = g_studio.locallight[i];
			Matrix3x4_VectorITransform( g_studio.lighttransform[bone], el->origin, g_studio.lightbonepos[bone][i] );
		}

		g_studio.lightage[bone] = g_studio.framecount;
	}

	for( int i = 0; i < g_studio.numlocallights; i++ )
	{
		VectorSubtract( localpos, g_studio.lightbonepos[bone][i], light[i] );
		light[i][3] = 0.0f;
	}
}

/*
===============
R_StudioSetupSkin

===============
*/
static void R_StudioSetupSkin( studiohdr_t *ptexturehdr, int index )
{
	mstudiotexture_t	*ptexture = NULL;

	if( FBitSet( g_nForceFaceFlags, STUDIO_NF_CHROME ))
		return;

	if( ptexturehdr == NULL )
		return;

	// NOTE: user may ignore to call StudioRemapColors and remap_info will be unavailable
	if( m_fDoRemap ) ptexture = gEngfuncs.CL_GetRemapInfoForEntity( RI.currententity )->ptexture;
	if( !ptexture ) ptexture = (mstudiotexture_t *)((byte *)ptexturehdr + ptexturehdr->textureindex); // fallback

	if( r_lightmap->value && !r_fullbright->value )
		GL_Bind( XASH_TEXTURE0, tr.whiteTexture );
	else GL_Bind( XASH_TEXTURE0, ptexture[index].index );
}

/*
===============
R_StudioGetTexture

Doesn't changes studio global state at all
===============
*/
mstudiotexture_t *R_StudioGetTexture( cl_entity_t *e )
{
	studiohdr_t *phdr;

	if(( phdr = gEngfuncs.Mod_Extradata( mod_studio, e->model )) == NULL )
		return NULL;

	studiohdr_t *thdr = m_pStudioHeader;
	if( !thdr ) return NULL;

	mstudiotexture_t *ptexture;
	if( m_fDoRemap ) ptexture = gEngfuncs.CL_GetRemapInfoForEntity( e )->ptexture;
	else ptexture = (mstudiotexture_t *)((byte *)thdr + thdr->textureindex);

	return ptexture;
}

static void R_StudioSetRenderamt( int iRenderamt )
{
	if( !RI.currententity ) return;

	RI.currententity->curstate.renderamt = iRenderamt;
	tr.blend = CL_FxBlend( RI.currententity ) / 255.0f;
}

/*
===============
R_StudioSetCullState

sets true for enable backculling (for left-hand viewmodel)
===============
*/
static void R_StudioSetCullState( int iCull )
{
	// This function intentionally does nothing
}

/*
===============
R_StudioRenderShadow

just a prefab for render shadow
===============
*/
static void R_StudioRenderShadow( int iSprite, float *p1, float *p2, float *p3, float *p4 )
{
	if( !p1 || !p2 || !p3 || !p4 )
		return;

	if( TriSpriteTexture( CL_ModelHandle( iSprite ), 0 ))
	{
		TriRenderMode( kRenderTransAlpha );
		TriColor4f( 0.0f, 0.0f, 0.0f, 1.0f );

		pglBegin( GL_QUADS );
			pglTexCoord2f( 0.0f, 0.0f );
			pglVertex3fv( p1 );
			pglTexCoord2f( 0.0f, 1.0f );
			pglVertex3fv( p2 );
			pglTexCoord2f( 1.0f, 1.0f );
			pglVertex3fv( p3 );
			pglTexCoord2f( 1.0f, 0.0f );
			pglVertex3fv( p4 );
		pglEnd();

		TriRenderMode( kRenderNormal );
	}
}

/*
===============
R_StudioMeshCompare

Sorting opaque entities by model type
===============
*/
static int R_StudioMeshCompare( const void *a, const void *b )
{
	if( FBitSet( ((const sortedmesh_t*)a)->flags, STUDIO_NF_ADDITIVE ))
		return 1;

	if( FBitSet( ((const sortedmesh_t*)a)->flags, STUDIO_NF_MASKED ))
		return -1;

	return 0;
}

/*
===============
R_StudioDrawNormalMesh

generic path
===============
*/
static void R_StudioDrawNormalMesh( short *ptricmds, vec3_t *pstudionorms, float s, float t )
{
	int	i;

	while(( i = *( ptricmds++ )))
	{
		if( i < 0 )
		{
			pglBegin( GL_TRIANGLE_FAN );
			i = -i;
		}
		else pglBegin( GL_TRIANGLE_STRIP );

		for( ; i > 0; i--, ptricmds += 4 )
		{
			R_StudioSetColorBegin( ptricmds, pstudionorms );

			pglTexCoord2f( ptricmds[2] * s, ptricmds[3] * t );
			pglVertex3fv( g_studio.verts[ptricmds[0]] );
		}

		pglEnd();
	}
}

/*
===============
R_StudioDrawNormalMesh

generic path
===============
*/
static void R_StudioDrawFloatMesh( short *ptricmds, vec3_t *pstudionorms )
{
	int	i;

	while(( i = *( ptricmds++ )))
	{
		if( i < 0 )
		{
			pglBegin( GL_TRIANGLE_FAN );
			i = -i;
		}
		else pglBegin( GL_TRIANGLE_STRIP );

		for( ; i > 0; i--, ptricmds += 4 )
		{
			R_StudioSetColorBegin( ptricmds, pstudionorms );
			pglTexCoord2f( HalfToFloat( ptricmds[2] ), HalfToFloat( ptricmds[3] ));
			pglVertex3fv( g_studio.verts[ptricmds[0]] );
		}

		pglEnd();
	}
}

/*
===============
R_StudioDrawNormalMesh

generic path
===============
*/
static void R_StudioDrawChromeMesh( short *ptricmds, vec3_t *pstudionorms, float s, float t, float scale )
{
	int	i;
	qboolean	glowShell = (scale > 0.0f) ? true : false;

	while(( i = *( ptricmds++ )))
	{
		if( i < 0 )
		{
			pglBegin( GL_TRIANGLE_FAN );
			i = -i;
		}
		else pglBegin( GL_TRIANGLE_STRIP );

		for( ; i > 0; i--, ptricmds += 4 )
		{
			int idx;
			if( glowShell )
			{
				color24 *clr = &RI.currententity->curstate.rendercolor;

				idx = g_studio.normaltable[ptricmds[0]];
				float *av = g_studio.verts[ptricmds[0]];
				float *lv = g_studio.norms[ptricmds[0]];
				vec3_t vert;
				VectorMA( av, scale, lv, vert );
				pglColor4ub( clr->r, clr->g, clr->b, 255 );
				pglTexCoord2f( g_studio.chrome[idx][0] * s, g_studio.chrome[idx][1] * t );
				pglVertex3fv( vert );
			}
			else
			{
				idx = ptricmds[1];
				R_StudioSetColorBegin( ptricmds, pstudionorms );
				pglTexCoord2f( g_studio.chrome[idx][0] * s, g_studio.chrome[idx][1] * t );
				pglVertex3fv( g_studio.verts[ptricmds[0]] );
			}
		}

		pglEnd();
	}
}


static int R_StudioBuildIndices( qboolean tri_strip, int vertexState )
{
	// build in indices
	if( vertexState++ < 3 )
	{
		g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts;
	}
	else if( tri_strip )
	{
		// flip triangles between clockwise and counter clockwise
		if( vertexState & 1 )
		{
			// draw triangle [n-2 n-1 n]
			g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts - 2;
			g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts - 1;
			g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts;
		}
		else
		{
			// draw triangle [n-1 n-2 n]
			g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts - 1;
			g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts - 2;
			g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts;
		}
	}
	else
	{
		// draw triangle fan [0 n-1 n]
		g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts - ( vertexState - 1 );
		g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts - 1;
		g_studio.arrayelems[g_studio.numelems++] = g_studio.numverts;
	}

	return vertexState;
}

/*
===============
R_StudioDrawNormalMesh

generic path
===============
*/
static void R_StudioBuildArrayNormalMesh( short *ptricmds, vec3_t *pstudionorms, float s, float t )
{
	int	i;

	while(( i = *( ptricmds++ )))
	{
		int vertexState = 0;
		qboolean tri_strip = true;

		if( i < 0 )
		{
			tri_strip = false;
			i = -i;
		}

		for( ; i > 0; i--, ptricmds += 4 )
		{
			GLubyte *cl = g_studio.arraycolor[g_studio.numverts];

			vertexState = R_StudioBuildIndices( tri_strip, vertexState );

			R_StudioSetColorArray( ptricmds, pstudionorms, cl );

			g_studio.arraycoord[g_studio.numverts][0] = ptricmds[2] * s;
			g_studio.arraycoord[g_studio.numverts][1] = ptricmds[3] * t;

			VectorCopy( g_studio.verts[ptricmds[0]], g_studio.arrayverts[g_studio.numverts] );
			g_studio.numverts++;
		}
	}
}

/*
===============
R_StudioDrawNormalMesh

generic path
===============
*/
static void R_StudioBuildArrayFloatMesh( short *ptricmds, vec3_t *pstudionorms )
{
	int	i;

	while(( i = *( ptricmds++ )))
	{
		int vertexState = 0;
		qboolean tri_strip = true;

		if( i < 0 )
		{
			tri_strip = false;
			i = -i;
		}

		for( ; i > 0; i--, ptricmds += 4 )
		{
			GLubyte *cl = g_studio.arraycolor[g_studio.numverts];

			vertexState = R_StudioBuildIndices( tri_strip, vertexState );

			R_StudioSetColorArray( ptricmds, pstudionorms, cl );

			g_studio.arraycoord[g_studio.numverts][0] = HalfToFloat( ptricmds[2] );
			g_studio.arraycoord[g_studio.numverts][1] = HalfToFloat( ptricmds[3] );

			VectorCopy( g_studio.verts[ptricmds[0]], g_studio.arrayverts[g_studio.numverts] );
			g_studio.numverts++;
		}
	}
}

/*
===============
R_StudioDrawNormalMesh

generic path
===============
*/
static void R_StudioBuildArrayChromeMesh( short *ptricmds, vec3_t *pstudionorms, float s, float t, float scale )
{
	int	i;
	qboolean	glowShell = (scale > 0.0f) ? true : false;

	while(( i = *( ptricmds++ )))
	{
		int vertexState = 0;
		qboolean tri_strip = true;

		if( i < 0 )
		{
			tri_strip = false;
			i = -i;
		}

		for( ; i > 0; i--, ptricmds += 4 )
		{
			GLubyte *cl = g_studio.arraycolor[g_studio.numverts];

			vertexState = R_StudioBuildIndices( tri_strip, vertexState );

			int idx;
			if( glowShell )
			{
				idx = g_studio.normaltable[ptricmds[0]];
				float *av = g_studio.verts[ptricmds[0]];
				float *lv = g_studio.norms[ptricmds[0]];

				cl[0] = RI.currententity->curstate.rendercolor.r;
				cl[1] = RI.currententity->curstate.rendercolor.g;
				cl[2] = RI.currententity->curstate.rendercolor.b;
				cl[3] = 255;

				vec3_t vert;
				VectorMA( av, scale, lv, vert );
				VectorCopy( vert, g_studio.arrayverts[g_studio.numverts] );
			}
			else
			{
				idx = ptricmds[1];
				R_StudioSetColorArray( ptricmds, pstudionorms, cl );

				VectorCopy( g_studio.verts[ptricmds[0]], g_studio.arrayverts[g_studio.numverts] );
			}

			g_studio.arraycoord[g_studio.numverts][0] = g_studio.chrome[idx][0] * s;
			g_studio.arraycoord[g_studio.numverts][1] = g_studio.chrome[idx][1] * t;

			g_studio.numverts++;
		}
	}
}

static void R_StudioDrawArrays( uint startverts, uint startelems )
{
	if( g_studio.numelems == startelems )
		return;

	pglEnableClientState( GL_VERTEX_ARRAY );
	pglVertexPointer( 3, GL_FLOAT, 12, g_studio.arrayverts );

	pglEnableClientState( GL_TEXTURE_COORD_ARRAY );
	pglTexCoordPointer( 2, GL_FLOAT, 0, g_studio.arraycoord );

	if( !( g_nForceFaceFlags & STUDIO_NF_CHROME ) )
	{
		pglEnableClientState( GL_COLOR_ARRAY );
		pglColorPointer( 4, GL_UNSIGNED_BYTE, 0, g_studio.arraycolor );
	}

	GL_DrawRangeElements( GL_TRIANGLES, startverts, g_studio.numverts - 1, g_studio.numelems - startelems, GL_UNSIGNED_SHORT, &g_studio.arrayelems[startelems] );
	pglDisableClientState( GL_VERTEX_ARRAY );
	pglDisableClientState( GL_TEXTURE_COORD_ARRAY );
	if( !( g_nForceFaceFlags & STUDIO_NF_CHROME ) )
		pglDisableClientState( GL_COLOR_ARRAY );
}

/*
===============
R_StudioSubmitMesh

===============
*/
static void R_StudioSubmitMesh( short *ptricmds, vec3_t *pstudionorms, float s, float t, float shellscale, int tesslevel )
{
	if( tesslevel > 0 )
	{
		// R_StudioDrawTruformMesh( ptricmds, pstudionorms, s, t, shellscale, tesslevel );
	}
	else if( r_studio_drawelements.value )
	{
		uint startArrayVerts = g_studio.numverts;
		uint startArrayElems = g_studio.numelems;

		if( FBitSet( g_nFaceFlags, STUDIO_NF_CHROME ))
			R_StudioBuildArrayChromeMesh( ptricmds, pstudionorms, s, t, shellscale );
		else if( FBitSet( g_nFaceFlags, STUDIO_NF_UV_COORDS ))
			R_StudioBuildArrayFloatMesh( ptricmds, pstudionorms );
		else
			R_StudioBuildArrayNormalMesh( ptricmds, pstudionorms, s, t );

		R_StudioDrawArrays( startArrayVerts, startArrayElems );
	}
	else
	{
		if( FBitSet( g_nFaceFlags, STUDIO_NF_CHROME ))
			R_StudioDrawChromeMesh( ptricmds, pstudionorms, s, t, shellscale );
		else if( FBitSet( g_nFaceFlags, STUDIO_NF_UV_COORDS ))
			R_StudioDrawFloatMesh( ptricmds, pstudionorms );
		else
			R_StudioDrawNormalMesh( ptricmds, pstudionorms, s, t );
	}
}

static float R_StudioHeatSmoothStep( float edge0, float edge1, float value )
{
	if( edge1 <= edge0 )
		return value >= edge1 ? 1.0f : 0.0f;
	float t = Q_min( 1.0f, Q_max( 0.0f, ( value - edge0 ) / ( edge1 - edge0 )));
	return t * t * ( 3.0f - 2.0f * t );
}

static qboolean R_StudioBuildViewModelHeatField( studio_heat_field_t *field )
{
	static const float heatStops[5][3] =
	{
		{ 0.78f, 0.015f, 0.002f }, /* deep red */
		{ 1.00f, 0.075f, 0.002f }, /* red-orange */
		{ 1.00f, 0.30f, 0.008f }, /* orange */
		{ 1.00f, 0.68f, 0.10f },  /* yellow */
		{ 1.00f, 0.96f, 0.72f }   /* hot white */
	};
	float heat, progress;
	float maxDistance = 0.0f, fallbackRadius = 0.0f, nearMuzzleRadius = 0.0f;
	int nearMuzzleVertices = 0;

	const int debugMode = (int)r_viewmodel_heat_debug.value;
	const qboolean debugHeat = debugMode == 1;
	const qboolean traceHeat = debugMode == 2;
	const qboolean isViewModel = RI.currententity &&
		( RI.currententity == tr.viewent ||
		  ( debugMode > 0 && tr.viewent &&
			RI.currententity->index == tr.viewent->index ));

	if( traceHeat && RI.currententity && g_studioHeatDebugLastStateFrame != tr.realframecount )
	{
		g_studioHeatDebugLastStateFrame = tr.realframecount;
		gEngfuncs.Con_Printf(
			"[Viewmodel heat] state: entity=%d viewentity=%d sameptr=%d marker=0x%04x heat=%.3f resume=%.3f rendermode=%d enabled=%.0f attachments=%d\n",
			RI.currententity->index,
			tr.viewent ? tr.viewent->index : -1,
			RI.currententity == tr.viewent,
			RI.currententity->curstate.iuser1,
			RI.currententity->curstate.fuser1,
			RI.currententity->curstate.fuser2,
			RI.currententity->curstate.rendermode,
			r_viewmodel_heat.value,
			m_pStudioHeader ? m_pStudioHeader->numattachments : -1 );
	}

	if( !field || !RI.currententity || !m_pStudioHeader || !m_pSubModel )
		return false;

	/* CPU diagnostic: paint the complete first-person studio model red. */
	if( debugHeat )
	{
		VectorMA( RI.rvp.vieworigin, 8192.0f, RI.vforward, field->origin );
		VectorScale( RI.vforward, -1.0f, field->axis );
		float axisLength = sqrtf( DotProduct( field->axis, field->axis ));
		if( axisLength <= 0.0001f )
			return false;
		VectorScale( field->axis, 1.0f / axisLength, field->axis );
		field->params[0] = 16384.0f;
		field->params[1] = 16384.0f;
		field->params[2] = 8192.0f;
		field->params[3] = 0.0f;
		field->color[0] = 1.0f;
		field->color[1] = 0.055f;
		field->color[2] = 0.002f;
		field->color[3] = 0.90f;
		return true;
	}

	if( !r_viewmodel_heat.value || !isViewModel ||
		RI.currententity->curstate.rendermode != kRenderNormal ||
		RI.currententity->curstate.iuser1 != VIEWMODEL_HEAT_STATE_MARKER )
		return false;
	heat = Q_min( 1.0f, Q_max( 0.0f, RI.currententity->curstate.fuser1 ));
	if( heat <= 0.001f )
		return false;

	/*
	 * Let heat accumulate briefly before the glow becomes visible. From that
	 * onset it ramps to full brightness and spread at the overheat cap; because
	 * the SDK cools the same heat value after firing stops, the afterglow fades
	 * naturally over the weapon's cooling interval.
	 */
	progress = Q_min( 1.0f, Q_max( 0.0f, ( heat - 0.05f ) / 0.95f ));
	progress = progress * progress * ( 3.0f - 2.0f * progress );
	if( progress <= 0.001f )
		return false;

	/* The view direction gives a stable muzzle-to-receiver axis in posed space. */
	VectorScale( RI.vforward, -1.0f, field->axis );
	float axisLength = sqrtf( DotProduct( field->axis, field->axis ));
	if( axisLength <= 0.0001f )
		return false;
	VectorScale( field->axis, 1.0f / axisLength, field->axis );

	/* Rebuild attachments from the current interpolated studio pose before using the muzzle. */
	if( m_pStudioHeader->numattachments > 0 )
		R_StudioCalcAttachments();

	/* GoldSrc viewmodels use attachment 0 for the muzzle flash when available. */
	if( m_pStudioHeader->numattachments > 0 )
	{
		VectorCopy( RI.currententity->attachment[0], field->origin );
	}
	else
	{
		float furthest = -999999.0f;
		for( int corner = 0; corner < 8; ++corner )
		{
			vec3_t local, world;
			for( int axis = 0; axis < 3; ++axis )
				local[axis] = ( corner & BIT( axis )) ? m_pStudioHeader->bbmax[axis] : m_pStudioHeader->bbmin[axis];
			Matrix3x4_VectorTransform( g_studio.rotationmatrix, local, world );
			float projection = DotProduct( world, RI.vforward );
			if( projection > furthest )
			{
				furthest = projection;
				VectorCopy( world, field->origin );
			}
		}
	}

	/* Project transformed model bounds along the muzzle-to-hands direction. */
	for( int corner = 0; corner < 8; ++corner )
	{
		vec3_t local, world, relative, radial;
		for( int axis = 0; axis < 3; ++axis )
			local[axis] = ( corner & BIT( axis )) ? m_pStudioHeader->bbmax[axis] : m_pStudioHeader->bbmin[axis];
		Matrix3x4_VectorTransform( g_studio.rotationmatrix, local, world );
		VectorSubtract( world, field->origin, relative );
		float axial = DotProduct( relative, field->axis );
		if( axial > maxDistance )
			maxDistance = axial;
		VectorMA( relative, -axial, field->axis, radial );
		float radialDistance = sqrtf( DotProduct( radial, radial ));
		if( radialDistance > fallbackRadius )
			fallbackRadius = radialDistance;
	}
	if( maxDistance <= 0.5f )
	{
		if( traceHeat && g_studioHeatDebugLastRejectFrame != tr.realframecount )
		{
			g_studioHeatDebugLastRejectFrame = tr.realframecount;
			gEngfuncs.Con_Printf(
				"[Viewmodel heat] rejected: model depth %.3f is too short; attachment count=%d\n",
				maxDistance, m_pStudioHeader->numattachments );
		}
		return false;
	}

	/* Measure the barrel cross-section from posed vertices close to the muzzle. */
	const float nearMuzzleLimit = maxDistance * 0.22f;
	for( int vertex = 0; vertex < m_pSubModel->numverts; ++vertex )
	{
		vec3_t relative, radial;
		VectorSubtract( g_studio.verts[vertex], field->origin, relative );
		float axial = DotProduct( relative, field->axis );
		if( axial < -0.5f || axial > nearMuzzleLimit )
			continue;
		VectorMA( relative, -axial, field->axis, radial );
		float radialDistance = sqrtf( DotProduct( radial, radial ));
		if( radialDistance > nearMuzzleRadius )
			nearMuzzleRadius = radialDistance;
		nearMuzzleVertices++;
	}

	float radius = nearMuzzleVertices >= 3 && nearMuzzleRadius > 0.1f ?
		nearMuzzleRadius * r_viewmodel_heat_radius.value :
		fallbackRadius * 0.20f * r_viewmodel_heat_radius.value;
	radius = Q_max( 1.0f, radius );
	radius = Q_min( maxDistance * 0.35f, radius );

	/* The hot region expands backwards from the muzzle as heat accumulates. */
	float maximumSpread = Q_min( 0.95f, Q_max( 0.10f, r_viewmodel_heat_range.value ));
	float spread = 0.035f + ( maximumSpread - 0.035f ) * sqrtf( progress );
	field->params[0] = maxDistance * spread;
	field->params[1] = radius;
	field->params[2] = Q_max( 0.5f,
		maxDistance * Q_min( 0.35f, Q_max( 0.02f, r_viewmodel_heat_softness.value )));
	field->params[3] = 0.0f;

	int segment = (int)( progress * 4.0f );
	if( segment > 3 )
		segment = 3;
	const float fraction = progress * 4.0f - segment;
	for( int channel = 0; channel < 3; ++channel )
		field->color[channel] = heatStops[segment][channel] +
			( heatStops[segment + 1][channel] - heatStops[segment][channel] ) * fraction;
	field->color[3] = 0.68f * sqrtf( progress );

	if( traceHeat && g_studioHeatDebugLastFieldFrame != tr.realframecount )
	{
		g_studioHeatDebugLastFieldFrame = tr.realframecount;
		gEngfuncs.Con_Printf(
			"[Viewmodel heat] field: origin=(%.2f %.2f %.2f) axis=(%.3f %.3f %.3f) depth=%.2f spread=%.2f radius=%.2f fade=%.2f opacity=%.3f nearverts=%d\n",
			field->origin[0], field->origin[1], field->origin[2],
			field->axis[0], field->axis[1], field->axis[2],
			maxDistance, field->params[0], field->params[1], field->params[2],
			field->color[3], nearMuzzleVertices );
	}
	return true;
}

static void R_StudioHeatVertexColor( const float position[3], byte color[4] )
{
	if( (int)r_viewmodel_heat_debug.value == 1 )
	{
		/* A constant solid tint removes all heat-field math from the diagnostic. */
		color[0] = 255;
		color[1] = 14;
		color[2] = 0;
		color[3] = 255;
		return;
	}

	vec3_t relative, radial;
	VectorSubtract( position, g_studioHeatField.origin, relative );
	float axial = DotProduct( relative, g_studioHeatField.axis );
	VectorMA( relative, -axial, g_studioHeatField.axis, radial );
	float radialDistance = sqrtf( DotProduct( radial, radial ));
	float radialFade = 1.0f - R_StudioHeatSmoothStep(
		g_studioHeatField.params[1] * 0.80f,
		g_studioHeatField.params[1], radialDistance );
	float muzzleFade = R_StudioHeatSmoothStep(
		-g_studioHeatField.params[2] * 0.25f, 0.0f, axial );
	float propagationFade = 1.0f - R_StudioHeatSmoothStep(
		Q_max( 0.0f, g_studioHeatField.params[0] - g_studioHeatField.params[2] ),
		g_studioHeatField.params[0], axial );
	float alpha = Q_min( 1.0f, Q_max( 0.0f,
		g_studioHeatField.color[3] * radialFade * muzzleFade * propagationFade ));

	for( int channel = 0; channel < 3; ++channel )
		color[channel] = (byte)( Q_min( 1.0f, Q_max( 0.0f,
			g_studioHeatField.color[channel] )) * 255.0f + 0.5f );
	color[3] = (byte)( alpha * 255.0f + 0.5f );
}

static void R_StudioDrawHeatOverlay(
	int baseTextureIndex, short *ptricmds, vec3_t *pstudionorms,
	float s, float t, float shellscale )
{
	studio_heat_field_t field;
	const int debugMode = (int)r_viewmodel_heat_debug.value;
	const qboolean debugHeat = debugMode == 1;
	const qboolean traceHeat = debugMode == 2;
	const qboolean masked = FBitSet( g_nFaceFlags, STUDIO_NF_MASKED );

	if( FBitSet( g_nFaceFlags, STUDIO_NF_ADDITIVE ) ||
		!R_StudioBuildViewModelHeatField( &field ))
		return;

	/*
	 * The CPU gradient is the only heat rendering path. In normal rendering,
	 * retain the weapon's texture; diagnostics use white to isolate the field.
	 */
	R_StudioSetupSkin( m_pStudioHeader, baseTextureIndex );
	if( debugHeat || traceHeat )
	{
		GL_Bind( XASH_TEXTURE0, tr.whiteTexture );
		pglDisable( GL_ALPHA_TEST );
	}
	pglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );

	if( masked && !debugHeat && !traceHeat )
	{
		pglAlphaFunc( GL_GREATER, 0.001f );
		pglEnable( GL_ALPHA_TEST );
	}

	pglDepthMask( GL_FALSE );
	if( debugHeat )
	{
		/* Solid CPU diagnostic: do not blend the test tint with the model. */
		pglDisable( GL_BLEND );
	}
	else
	{
		pglBlendFunc( GL_SRC_ALPHA, GL_ONE );
		pglEnable( GL_BLEND );
	}

	g_studioHeatField = field;
	g_studioHeatActive = true;

	if( debugHeat && ( tr.realframecount % 120 ) == 0 )
	{
		gEngfuncs.Con_Printf(
			"[Viewmodel heat test] solid CPU gradient diagnostic: entity=%d\n",
			RI.currententity->index );
	}
	else if( traceHeat && ( tr.realframecount % 120 ) == 0 )
	{
		gEngfuncs.Con_Printf(
			"[Viewmodel heat test] real heat field using CPU gradient\n" );
	}

	R_StudioSubmitMesh( ptricmds, pstudionorms, s, t, shellscale, 0 );

	g_studioHeatActive = false;
	if( masked )
	{
		pglAlphaFunc( GL_GREATER, DEFAULT_ALPHATEST );
		pglDisable( GL_ALPHA_TEST );
	}
	pglDepthMask( GL_TRUE );
	pglDisable( GL_BLEND );
	pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	pglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	R_StudioSetupSkin( m_pStudioHeader, baseTextureIndex );
}

/*
===============
R_StudioDrawPoints

===============
*/
static void R_StudioDrawPoints( void )
{
	float		shellscale = 0.0f;
	qboolean		need_sort = false;

	/*
	 * The Half-Life client DLL drives studio rendering through this callback
	 * for each body part. Its custom StudioRenderFinal bypasses the renderer's
	 * fallback R_StudioRenderFinal, so resolve queued ragdoll decals on the
	 * first body part here instead.
	 */
	if( !g_studioDepthOnly && m_pStudioHeader && m_nCurrentBodyPartIndex == 0 && !g_nForceFaceFlags )
	{
		int selectedBodyPart = m_nCurrentBodyPartIndex;
		R_StudioResolvePendingDecals();
		R_StudioSetupModel( selectedBodyPart, NULL, NULL );
	}

	if( !m_pStudioHeader || !m_pSubModel ) return;


	g_studio.numverts = g_studio.numelems = 0;

	int m_skinnum = RI.currententity->curstate.skin;
	mstudiotexture_t *ptexture = (mstudiotexture_t *)((byte *)m_pStudioHeader + m_pStudioHeader->textureindex);
	mstudiotexture_t *decalTextures = R_StudioGetTexture( RI.currententity );
	if( !decalTextures )
		decalTextures = ptexture;
	byte *pvertbone = ((byte *)m_pStudioHeader + m_pSubModel->vertinfoindex);
	byte *pnormbone = ((byte *)m_pStudioHeader + m_pSubModel->norminfoindex);

	mstudiomesh_t *pmesh = (mstudiomesh_t *)((byte *)m_pStudioHeader + m_pSubModel->meshindex);
	vec3_t *pstudioverts = (vec3_t *)((byte *)m_pStudioHeader + m_pSubModel->vertindex);
	vec3_t *pstudionorms = (vec3_t *)((byte *)m_pStudioHeader + m_pSubModel->normindex);

	short *pskinref = (short *)((byte *)m_pStudioHeader + m_pStudioHeader->skinindex);
	if( m_skinnum > 0 && m_skinnum < m_pStudioHeader->numskinfamilies )
		pskinref += (m_skinnum * m_pStudioHeader->numskinref);

	const int numverts = m_pSubModel->numverts;
	const int numnorms = m_pSubModel->numnorms;

	if( FBitSet( m_pStudioHeader->flags, STUDIO_HAS_BONEWEIGHTS ) && m_pSubModel->blendvertinfoindex != 0 && m_pSubModel->blendnorminfoindex != 0 )
	{
		mstudioboneweight_t	*pvertweight = (mstudioboneweight_t *)((byte *)m_pStudioHeader + m_pSubModel->blendvertinfoindex);
		mstudioboneweight_t	*pnormweight = (mstudioboneweight_t *)((byte *)m_pStudioHeader + m_pSubModel->blendnorminfoindex);
		matrix3x4		skinMat;

		for( int i = 0; i < numverts; i++ )
		{
			R_StudioComputeSkinMatrix( &pvertweight[i], skinMat );
			Matrix3x4_VectorTransform( skinMat, pstudioverts[i], g_studio.verts[i] );
			if( !g_studioDepthOnly ) R_LightStrength( pvertbone[i], pstudioverts[i], g_studio.lightpos[i] );
		}

		if( !g_studioDepthOnly )
		{
			for( int i = 0; i < numnorms; i++ )
			{
				R_StudioComputeSkinMatrix( &pnormweight[i], skinMat );
				Matrix3x4_VectorRotate( skinMat, pstudionorms[i], g_studio.norms[i] );
			}
		}
	}
	else
	{
		for( int i = 0; i < numverts; i++ )
			Matrix3x4_VectorTransform( g_studio.bonestransform[pvertbone[i]], pstudioverts[i], g_studio.verts[i] );

		for( int i = 0; i < numverts; i++ )
			if( !g_studioDepthOnly ) R_LightStrength( pvertbone[i], pstudioverts[i], g_studio.lightpos[i] );
	}

	if( g_studioDepthOnly )
	{
		for( int j = 0; j < m_pSubModel->nummesh; ++j )
		{
			const int textureIndex = pskinref[pmesh[j].skinref];
			mstudiotexture_t *meshTexture = &ptexture[textureIndex];
			const uint meshFlags = meshTexture->flags | g_nForceFaceFlags;
			if( FBitSet( meshFlags, STUDIO_NF_ADDITIVE ))
				continue;

			const qboolean masked = FBitSet( meshFlags, STUDIO_NF_MASKED );
			const qboolean floatUV = FBitSet( meshFlags, STUDIO_NF_UV_COORDS );
			const float s = meshTexture->width > 0 ? 1.0f / meshTexture->width : 0.0f;
			const float t = meshTexture->height > 0 ? 1.0f / meshTexture->height : 0.0f;

			if( masked )
			{
				GL_Bind( XASH_TEXTURE0, meshTexture->index );
				pglEnable( GL_TEXTURE_2D );
				pglEnable( GL_ALPHA_TEST );
				pglAlphaFunc( GL_GREATER, 0.5f );
			}
			else
			{
				pglDisable( GL_ALPHA_TEST );
				pglDisable( GL_TEXTURE_2D );
			}

			short *commands = (short *)((byte *)m_pStudioHeader + pmesh[j].triindex);
			int count;
			while(( count = *( commands++ )))
			{
				if( count < 0 )
				{
					pglBegin( GL_TRIANGLE_FAN );
					count = -count;
				}
				else
					pglBegin( GL_TRIANGLE_STRIP );

				for( ; count > 0; --count, commands += 4 )
				{
					if( masked )
					{
						if( floatUV )
							pglTexCoord2f( HalfToFloat( commands[2] ), HalfToFloat( commands[3] ));
						else
							pglTexCoord2f( commands[2] * s, commands[3] * t );
					}
					pglVertex3fv( g_studio.verts[commands[0]] );
				}
				pglEnd();
			}
		}

		pglDisable( GL_ALPHA_TEST );
		pglAlphaFunc( GL_GREATER, DEFAULT_ALPHATEST );
		pglDisable( GL_TEXTURE_2D );
		return;
	}

	// generate shared normals for properly scaling glowing shell
	if( RI.currententity->curstate.renderfx == kRenderFxGlowShell )
	{
		float factor = (1.0f / 128.0f);
		shellscale = Q_max( factor, RI.currententity->curstate.renderamt * factor );
		R_StudioBuildNormalTable();
		R_StudioGenerateNormals();
	}

	int k = 0;
	for( int j = 0; j < m_pSubModel->nummesh; j++ )
	{
		g_nFaceFlags = ptexture[pskinref[pmesh[j].skinref]].flags | g_nForceFaceFlags;

		// fill in sortedmesh info
		g_studio.meshes[j].flags = g_nFaceFlags;
		g_studio.meshes[j].mesh = &pmesh[j];

		if( FBitSet( g_nFaceFlags, STUDIO_NF_MASKED|STUDIO_NF_ADDITIVE ))
			need_sort = true;

		if( RI.currententity->curstate.rendermode == kRenderTransAdd )
		{
			for( int i = 0; i < pmesh[j].numnorms; i++, k++, pstudionorms++, pnormbone++ )
			{
				if( FBitSet( g_nFaceFlags, STUDIO_NF_CHROME ))
					R_StudioSetupChrome( g_studio.chrome[k], *pnormbone, (float *)pstudionorms );
				VectorSet( g_studio.lightvalues[k], tr.blend, tr.blend, tr.blend );
			}
		}
		else
		{
			for( int i = 0; i < pmesh[j].numnorms; i++, k++, pstudionorms++, pnormbone++ )
			{
				vec3_t worldNormal;
				if( FBitSet( m_pStudioHeader->flags, STUDIO_HAS_BONEWEIGHTS ))
				{
					VectorCopy( g_studio.norms[k], worldNormal );
					VectorCopy( worldNormal, g_studio.worldnorms[k] );
					R_StudioLightingColor(
						g_studio.lightvalues[k],
						-1,
						g_nFaceFlags,
						g_studio.norms[k],
						worldNormal );
				}
				else
				{
					Matrix3x4_VectorRotate(
						g_studio.lighttransform[*pnormbone],
						*pstudionorms, worldNormal );
					VectorCopy( worldNormal, g_studio.worldnorms[k] );
					R_StudioLightingColor(
						g_studio.lightvalues[k],
						*pnormbone,
						g_nFaceFlags,
						*pstudionorms,
						worldNormal );
				}

				if( FBitSet( g_nFaceFlags, STUDIO_NF_CHROME ))
					R_StudioSetupChrome( g_studio.chrome[k], *pnormbone, (float *)pstudionorms );
			}
		}
	}

	if( r_studio_sort_textures.value && need_sort )
	{
		// resort opaque and translucent meshes draw order
		qsort( g_studio.meshes, m_pSubModel->nummesh, sizeof( sortedmesh_t ), R_StudioMeshCompare );
	}

	// NOTE: rewind normals at start
	pstudionorms = (vec3_t *)((byte *)m_pStudioHeader + m_pSubModel->normindex);

	// backface culling for left-handed weapons
	//
	// there is a bug in GoldSrc that sets backface culling to GL_FRONT
	// but doesn't enable OpenGL GL_CULL_FACE. This allows mod developers to disable
	// backface culling through TriAPI call
	//
	// see https://github.com/FWGS/xash3d-fwgs/issues/2517
	if( glState.faceCull != GL_NONE )
	{
		if( R_AllowFlipViewModel( RI.currententity ))
		{
			tr.fFlipViewModel = true;
			GL_Cull( GL_NONE );
		}
		else
		{
			tr.fFlipViewModel = false;
			GL_Cull( GL_FRONT );
		}
	}

	for( int j = 0; j < m_pSubModel->nummesh; j++ )
	{
		float	oldblend = tr.blend;

		pmesh = g_studio.meshes[j].mesh;
		short *ptricmds = (short *)((byte *)m_pStudioHeader + pmesh->triindex);

		g_nFaceFlags = ptexture[pskinref[pmesh->skinref]].flags | g_nForceFaceFlags;

		float s = 1.0f / (float)ptexture[pskinref[pmesh->skinref]].width;
		float t = 1.0f / (float)ptexture[pskinref[pmesh->skinref]].height;

		if( FBitSet( g_nFaceFlags, STUDIO_NF_MASKED ))
		{
			pglEnable( GL_ALPHA_TEST );
			pglAlphaFunc( GL_GREATER, 0.5f );
			pglDepthMask( GL_TRUE );
			if( R_ModelOpaque( RI.currententity->curstate.rendermode ))
				tr.blend = 1.0f;
		}
		else if( FBitSet( g_nFaceFlags, STUDIO_NF_ADDITIVE ))
		{
			if( R_ModelOpaque( RI.currententity->curstate.rendermode ))
			{
				pglBlendFunc( GL_ONE, GL_ONE );
				pglDepthMask( GL_FALSE );
				pglEnable( GL_BLEND );
				R_AllowFog( false );
			}
			else pglBlendFunc( GL_SRC_ALPHA, GL_ONE );
		}

		R_StudioSetupSkin( m_pStudioHeader, pskinref[pmesh->skinref] );

		R_StudioSubmitMesh( ptricmds, pstudionorms, s, t, shellscale, 0 );

		if( FBitSet( g_nFaceFlags, STUDIO_NF_MASKED ))
		{
			pglAlphaFunc( GL_GREATER, DEFAULT_ALPHATEST );
			pglDisable( GL_ALPHA_TEST );
		}
		else if( FBitSet( g_nFaceFlags, STUDIO_NF_ADDITIVE ) && R_ModelOpaque( RI.currententity->curstate.rendermode ))
		{
			pglDepthMask( GL_TRUE );
			pglDisable( GL_BLEND );
			R_AllowFog( true );
		}

		if(( RI.currententity == tr.viewent ||
			( r_viewmodel_heat_debug.value > 0.0f && tr.viewent &&
			  RI.currententity->index == tr.viewent->index )) &&
			!FBitSet( g_nFaceFlags, STUDIO_NF_ADDITIVE ))
		{
			const int textureIndex = pskinref[pmesh->skinref];
			R_StudioDrawHeatOverlay(
				textureIndex, ptricmds, pstudionorms, s, t, shellscale );
		}

		r_stats.c_studio_polys += pmesh->numtris;
		tr.blend = oldblend;
		R_StudioDrawDecalsForMesh(
			pmesh, &decalTextures[pskinref[pmesh->skinref]], g_nFaceFlags );
		R_StudioSetupSkin( m_pStudioHeader, pskinref[pmesh->skinref] );
	}
}

/*
===============
R_StudioDrawHulls

===============
*/
static void R_StudioDrawHulls( void )
{
	float alpha = ( r_drawentities->value == 4 ) ? 0.5f : 1.0f;

	GL_Bind( XASH_TEXTURE0, tr.whiteTexture );
	pglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );

	for( int i = 0; i < m_pStudioHeader->numhitboxes; i++ )
	{
		mstudiobbox_t	*pbbox = (mstudiobbox_t *)((byte *)m_pStudioHeader + m_pStudioHeader->hitboxindex);
		vec3_t		tmp, p[8];

		for( int j = 0; j < 8; j++ )
		{
			tmp[0] = (j & 1) ? pbbox[i].bbmin[0] : pbbox[i].bbmax[0];
			tmp[1] = (j & 2) ? pbbox[i].bbmin[1] : pbbox[i].bbmax[1];
			tmp[2] = (j & 4) ? pbbox[i].bbmin[2] : pbbox[i].bbmax[2];

			Matrix3x4_VectorTransform( g_studio.bonestransform[pbbox[i].bone], tmp, p[j] );
		}

		int j = (pbbox[i].group % 8);

		TriBegin( TRI_QUADS );
		TriColor4f( hullcolor[j][0], hullcolor[j][1], hullcolor[j][2], alpha );

		for( j = 0; j < 6; j++ )
		{
			float lv;
			VectorClear( tmp );
			tmp[j % 3] = (j < 3) ? 1.0f : -1.0f;
			R_StudioLighting( &lv, pbbox[i].bone, 0, tmp );

			TriBrightness( lv );
			TriVertex3fv( p[boxpnt[j][0]] );
			TriVertex3fv( p[boxpnt[j][1]] );
			TriVertex3fv( p[boxpnt[j][2]] );
			TriVertex3fv( p[boxpnt[j][3]] );
		}
		TriEnd();
	}
}

/*
===============
R_StudioDrawAbsBBox

===============
*/
static void R_StudioDrawAbsBBox( void )
{
	vec3_t	p[8], tmp;

	// looks ugly, skip
	if( RI.currententity == tr.viewent )
		return;

	if( !R_StudioComputeBBox( p ))
		return;

	GL_Bind( XASH_TEXTURE0, tr.whiteTexture );
	TriColor4f( 0.5f, 0.5f, 1.0f, 0.5f );
	TriRenderMode( kRenderTransAdd );

	TriBegin( TRI_QUADS );
	for( int i = 0; i < 6; i++ )
	{
		float lv;
		VectorClear( tmp );
		tmp[i % 3] = (i < 3) ? 1.0f : -1.0f;
		R_StudioLighting( &lv, -1, 0, tmp );

		TriBrightness( lv );
		TriVertex3fv( p[boxpnt[i][0]] );
		TriVertex3fv( p[boxpnt[i][1]] );
		TriVertex3fv( p[boxpnt[i][2]] );
		TriVertex3fv( p[boxpnt[i][3]] );
	}
	TriEnd();
	TriRenderMode( kRenderNormal );
}

/*
===============
R_StudioDrawBones

===============
*/
static void R_StudioDrawBones( void )
{
	mstudiobone_t	*pbones = (mstudiobone_t *) ((byte *)m_pStudioHeader + m_pStudioHeader->boneindex);
	vec3_t		point;

	pglDisable( GL_TEXTURE_2D );

	for( int i = 0; i < m_pStudioHeader->numbones; i++ )
	{
		if( pbones[i].parent >= 0 )
		{
			pglPointSize( 3.0f );
			pglColor3f( 1, 0.7f, 0 );
			pglBegin( GL_LINES );

			Matrix3x4_OriginFromMatrix( g_studio.bonestransform[pbones[i].parent], point );
			pglVertex3fv( point );
			Matrix3x4_OriginFromMatrix( g_studio.bonestransform[i], point );
			pglVertex3fv( point );

			pglEnd();

			pglColor3f( 0, 0, 0.8f );
			pglBegin( GL_POINTS );
			if( pbones[pbones[i].parent].parent != -1 )
			{
				Matrix3x4_OriginFromMatrix( g_studio.bonestransform[pbones[i].parent], point );
				pglVertex3fv( point );
			}
			Matrix3x4_OriginFromMatrix( g_studio.bonestransform[i], point );
			pglVertex3fv( point );
			pglEnd();
		}
		else
		{
			// draw parent bone node
			pglPointSize( 5.0f );
			pglColor3f( 0.8f, 0, 0 );
			pglBegin( GL_POINTS );
			Matrix3x4_OriginFromMatrix( g_studio.bonestransform[i], point );
			pglVertex3fv( point );
			pglEnd();
		}
	}

	pglPointSize( 1.0f );
	pglEnable( GL_TEXTURE_2D );
}

static void R_StudioDrawAttachments( void )
{
	pglDisable( GL_TEXTURE_2D );
	pglDisable( GL_DEPTH_TEST );

	for( int i = 0; i < m_pStudioHeader->numattachments; i++ )
	{
		vec3_t		v[4];

		mstudioattachment_t *pattachments = (mstudioattachment_t *)((byte *)m_pStudioHeader + m_pStudioHeader->attachmentindex);
		Matrix3x4_VectorTransform( g_studio.bonestransform[pattachments[i].bone], pattachments[i].org, v[0] );
		Matrix3x4_VectorTransform( g_studio.bonestransform[pattachments[i].bone], pattachments[i].vectors[0], v[1] );
		Matrix3x4_VectorTransform( g_studio.bonestransform[pattachments[i].bone], pattachments[i].vectors[1], v[2] );
		Matrix3x4_VectorTransform( g_studio.bonestransform[pattachments[i].bone], pattachments[i].vectors[2], v[3] );

		pglBegin( GL_LINES );
		pglColor3f( 1, 0, 0 );
		pglVertex3fv( v[0] );
		pglColor3f( 1, 1, 1 );
		pglVertex3fv (v[1] );
		pglColor3f( 1, 0, 0 );
		pglVertex3fv (v[0] );
		pglColor3f( 1, 1, 1 );
		pglVertex3fv (v[2] );
		pglColor3f( 1, 0, 0 );
		pglVertex3fv (v[0] );
		pglColor3f( 1, 1, 1 );
		pglVertex3fv( v[3] );
		pglEnd();

		pglPointSize( 5.0f );
		pglColor3f( 0, 1, 0 );
		pglBegin( GL_POINTS );
		pglVertex3fv( v[0] );
		pglEnd();
		pglPointSize( 1.0f );
	}

	pglEnable( GL_TEXTURE_2D );
	pglEnable( GL_DEPTH_TEST );
}

/*
===============
R_StudioSetRemapColors

===============
*/
static void R_StudioSetRemapColors( int newTop, int newBottom )
{
	if( gEngfuncs.CL_EntitySetRemapColors( RI.currententity, RI.currentmodel, newTop, newBottom ))
		m_fDoRemap = true;
}

void R_StudioResetPlayerModels( void )
{
	memset( g_studio.player_models, 0, sizeof( g_studio.player_models ));
}

/*
===============
R_StudioSetupPlayerModel

===============
*/
static model_t *R_StudioSetupPlayerModel( int index )
{
	player_info_t  *info = gEngfuncs.pfnPlayerInfo( index );

	if( index < 0 || index >= gp_cl->maxclients )
		return NULL;

	player_model_t *state = &g_studio.player_models[index];

	// g-cont: force for "dev-mode", non-local games and menu preview
	if(( gpGlobals->developer || !ENGINE_GET_PARM( PARM_SINGLEPLAYER_GAME ) || !FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) ) && info->model[0] )
	{
		if( Q_strcmp( state->name, info->model ))
		{
			Q_strncpy( state->name, info->model, sizeof( state->name ));
			state->name[sizeof( state->name ) - 1] = 0;

			Q_snprintf( state->modelname, sizeof( state->modelname ), "models/player/%s/%s.mdl", info->model, info->model );

			if( gEngfuncs.fsapi->FileExists( state->modelname, false ))
				state->model = gEngfuncs.Mod_ForName( state->modelname, false, true );
			else
				state->model = NULL;

			if( !state->model )
				state->model = RI.currententity->model;
		}
	}
	else
	{
		if( state->model != RI.currententity->model )
			state->model = RI.currententity->model;
		state->name[0] = 0;
	}

	return state->model;
}

/*
================
R_GetEntityRenderMode

check for texture flags
================
*/
int R_GetEntityRenderMode( cl_entity_t *ent )
{
	model_t *model = NULL;

	cl_entity_t *oldent = RI.currententity;
	RI.currententity = ent;

	if( ent->player ) // check it for real playermodel
		model = R_StudioSetupPlayerModel( ent->curstate.number - 1 );

	if( !model )
		model = ent->model;

	RI.currententity = oldent;

	studiohdr_t *phdr;
	if(( phdr = gEngfuncs.Mod_Extradata( mod_studio, model )) == NULL )
	{
		if( R_ModelOpaque( ent->curstate.rendermode ))
		{
			// forcing to choose right sorting type
			if(( model && model->type == mod_brush ) && FBitSet( model->flags, MODEL_TRANSPARENT ))
				return kRenderTransAlpha;
		}
		return ent->curstate.rendermode;
	}
	mstudiotexture_t *ptexture = (mstudiotexture_t *)((byte *)phdr + phdr->textureindex);

	int opaque = 0, trans = 0;
	for( int i = 0; i < phdr->numtextures; i++, ptexture++ )
	{
		// ignore chrome & additive it's just a specular-like effect
		if( FBitSet( ptexture->flags, STUDIO_NF_ADDITIVE ) && !FBitSet( ptexture->flags, STUDIO_NF_CHROME ))
			trans++;
		else opaque++;
	}

	// if model is more additive than opaque
	if( trans > opaque )
		return kRenderTransAdd;
	return ent->curstate.rendermode;
}

/*
===============
R_StudioClientEvents

===============
*/
static void R_StudioClientEvents( void )
{
	cl_entity_t	*e = RI.currententity;

	if( g_studio.frametime == 0.0 )
		return; // gamepaused

	// fill attachments with interpolated origin
	if( m_pStudioHeader->numattachments <= 0 )
	{
		Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, e->attachment[0] );
		Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, e->attachment[1] );
		Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, e->attachment[2] );
		Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, e->attachment[3] );
	}

	if( FBitSet( e->curstate.effects, EF_MUZZLEFLASH ))
	{
		dlight_t	*el = gEngfuncs.CL_AllocElight( 0 );

		ClearBits( e->curstate.effects, EF_MUZZLEFLASH );
		VectorCopy( e->attachment[0], el->origin );
		el->die = gp_cl->time + 0.05f;
		el->color.r = 255;
		el->color.g = 192;
		el->color.b = 64;
		el->decay = 320;
		el->radius = 24;
	}

	int sequence = bound( 0, e->curstate.sequence, m_pStudioHeader->numseq - 1 );
	mstudioseqdesc_t *pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + sequence;

	// no events for this animation
	if( pseqdesc->numevents == 0 )
		return;

	float end = R_StudioEstimateFrame( e, pseqdesc, g_studio.time );
	float start = end - e->curstate.framerate * gp_host->frametime * pseqdesc->fps;
	mstudioevent_t *pevent = (mstudioevent_t *)((byte *)m_pStudioHeader + pseqdesc->eventindex);

	if( e->latched.sequencetime == e->curstate.animtime )
	{
		if( !FBitSet( pseqdesc->flags, STUDIO_LOOPING ))
			start = -0.01f;
	}

	for( int i = 0; i < pseqdesc->numevents; i++ )
	{
		// ignore all non-client-side events
		if( pevent[i].event < EVENT_CLIENT )
			continue;

		if( (float)pevent[i].frame > start && pevent[i].frame <= end )
			gEngfuncs.pfnStudioEvent( &pevent[i], e );
	}
}

/*
===============
R_StudioGetForceFaceFlags

===============
*/
static int R_StudioGetForceFaceFlags( void )
{
	return g_nForceFaceFlags;
}

/*
===============
R_StudioSetForceFaceFlags

===============
*/
static void R_StudioSetForceFaceFlags( int flags )
{
	g_nForceFaceFlags = flags;
}

/*
===============
pfnStudioSetHeader

===============
*/
static void R_StudioSetHeader( studiohdr_t *pheader )
{
	m_pStudioHeader = pheader;
	m_fDoRemap = false;
}

studiohdr_t *R_StudioGetHeader( void )
{
	return m_pStudioHeader;
}

/*
===============
R_StudioSetRenderModel

===============
*/
static void R_StudioSetRenderModel( model_t *model )
{
	RI.currentmodel = model;
}

/*
===============
R_StudioSetupRenderer

===============
*/
static void R_StudioSetupRenderer( int rendermode )
{
	studiohdr_t	*phdr = m_pStudioHeader;

	if( rendermode > kRenderTransAdd ) rendermode = 0;
	g_studio.rendermode = bound( 0, rendermode, kRenderTransAdd );

	if( g_studio.rendermode == kRenderTransAdd || g_studio.rendermode == kRenderGlow )
		R_AllowFog( false );

	pglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	pglDisable( GL_ALPHA_TEST );
	pglShadeModel( GL_SMOOTH );

	// a point to setup local to world transform for boneweighted models
	if( phdr && FBitSet( phdr->flags, STUDIO_HAS_BONEINFO ))
	{
		// NOTE: extended boneinfo goes immediately after bones
		mstudioboneinfo_t *boneinfo = (mstudioboneinfo_t *)((byte *)phdr + phdr->boneindex + phdr->numbones * sizeof( mstudiobone_t ));

		for( int i = 0; i < phdr->numbones; i++ )
			Matrix3x4_ConcatTransforms( g_studio.worldtransform[i], g_studio.bonestransform[i], boneinfo[i].poseToBone );
	}
}

/*
===============
R_StudioRestoreRenderer

===============
*/
static void R_StudioRestoreRenderer( void )
{
	if( g_studio.rendermode != kRenderNormal )
		pglDisable( GL_BLEND );

	if( g_studio.rendermode == kRenderTransAdd || g_studio.rendermode == kRenderGlow )
		R_AllowFog( true );

	pglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );
	pglShadeModel( GL_FLAT );
	m_fDoRemap = false;
}

/*
===============
R_StudioSetChromeOrigin

===============
*/
static void R_StudioSetChromeOrigin( void )
{
	VectorCopy( RI.rvp.vieworigin, g_studio.chrome_origin );
}

/*
===============
R_StudioDrawPointsShadow

===============
*/
static void R_StudioDrawPointsShadow( void )
{
	vec3_t		point;

	if( FBitSet( RI.currententity->curstate.effects, EF_NOSHADOW ))
		return;

	if( glState.stencilEnabled )
		pglEnable( GL_STENCIL_TEST );

	float vec_x = -g_studio.lightvec[0] * 8.0f;
	float vec_y = -g_studio.lightvec[1] * 8.0f;

	for( int k = 0; k < m_pSubModel->nummesh; k++ )
	{
		mstudiomesh_t *pmesh = (mstudiomesh_t *)((byte *)m_pStudioHeader + m_pSubModel->meshindex) + k;
		short *ptricmds = (short *)((byte *)m_pStudioHeader + pmesh->triindex);

		r_stats.c_studio_polys += pmesh->numtris;

		int i;
		while(( i = *( ptricmds++ )))
		{
			if( i < 0 )
			{
				pglBegin( GL_TRIANGLE_FAN );
				i = -i;
			}
			else
			{
				pglBegin( GL_TRIANGLE_STRIP );
			}


			for( ; i > 0; i--, ptricmds += 4 )
			{
				float *av = g_studio.verts[ptricmds[0]];
				point[0] = av[0] - (vec_x * ( av[2] - g_studio.lightspot[2] ));
				point[1] = av[1] - (vec_y * ( av[2] - g_studio.lightspot[2] ));
				point[2] = g_studio.lightspot[2] + 1.0f;

				pglVertex3fv( point );
			}

			pglEnd();
		}
	}

	if( glState.stencilEnabled )
		pglDisable( GL_STENCIL_TEST );
}

/*
===============
GL_StudioSetRenderMode

set rendermode for studiomodel
===============
*/
static void GL_StudioSetRenderMode( int rendermode )
{
	switch( rendermode )
	{
	case kRenderNormal:
		break;
	case kRenderTransColor:
		pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		pglEnable( GL_BLEND );
		break;
	case kRenderTransAdd:
		pglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		pglColor4f( tr.blend, tr.blend, tr.blend, 1.0f );
		pglBlendFunc( GL_ONE, GL_ONE );
		pglDepthMask( GL_FALSE );
		pglEnable( GL_BLEND );
		break;
	default:
		pglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
		pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		pglColor4f( 1.0f, 1.0f, 1.0f, tr.blend );
		pglDepthMask( GL_TRUE );
		pglEnable( GL_BLEND );
		break;
	}
}

/*
===============
GL_StudioDrawShadow

g-cont: don't modify this code it's 100% matched with
original GoldSrc code and used in some mods to enable
studio shadows with some asm tricks
===============
*/
static void GL_StudioDrawShadow( void )
{
	pglDepthMask( GL_TRUE );

	if( r_shadows.value && g_studio.rendermode != kRenderTransAdd && !FBitSet( RI.currentmodel->flags, STUDIO_AMBIENT_LIGHT ))
	{
		float	color = 1.0f - (tr.blend * 0.5f);

		pglDisable( GL_TEXTURE_2D );
		pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		pglEnable( GL_BLEND );
		pglColor4f( 0.0f, 0.0f, 0.0f, 1.0f - color );

		pglDepthFunc( GL_LESS );
		R_StudioDrawPointsShadow();
		pglDepthFunc( GL_LEQUAL );

		pglEnable( GL_TEXTURE_2D );
		pglDisable( GL_BLEND );
		pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
		pglShadeModel( GL_SMOOTH );
	}
}

/*
====================
StudioRenderFinal

====================
*/
static void R_StudioRenderFinal( void )
{
	int rendermode = g_studioDepthOnly ? kRenderNormal :
		( R_StudioGetForceFaceFlags() ? kRenderTransAdd : RI.currententity->curstate.rendermode );
	R_StudioSetupRenderer( rendermode );

	if( g_studioDepthOnly )
	{
		for( int i = 0; i < m_pStudioHeader->numbodyparts; ++i )
		{
			R_StudioSetupModel( i, (void**)&m_pBodyPart, (void**)&m_pSubModel );
			GL_StudioSetRenderMode( kRenderNormal );
			R_StudioDrawPoints();
		}
	}
	else if( r_drawentities->value == 2 )
	{
		R_StudioDrawBones();
	}
	else if( r_drawentities->value == 3 )
	{
		R_StudioDrawHulls();
	}
	else
	{
		for( int i = 0; i < m_pStudioHeader->numbodyparts; i++ )
		{
			R_StudioSetupModel( i, (void**)&m_pBodyPart, (void**)&m_pSubModel );

			GL_StudioSetRenderMode( rendermode );
			R_StudioDrawPoints();
			if( !g_studioDepthOnly )
				GL_StudioDrawShadow();
		}
	}

	if( !g_studioDepthOnly && r_drawentities->value == 4 )
	{
		TriRenderMode( kRenderTransAdd );
		R_StudioDrawHulls( );
		TriRenderMode( kRenderNormal );
	}

	if( !g_studioDepthOnly && r_drawentities->value == 5 )
	{
		R_StudioDrawAbsBBox( );
	}

	if( !g_studioDepthOnly && r_drawentities->value == 6 )
	{
		R_StudioDrawAttachments();
	}

	if( !g_studioDepthOnly && r_drawentities->value == 7 )
	{
		vec3_t	origin;

		pglDisable( GL_TEXTURE_2D );
		pglDisable( GL_DEPTH_TEST );

		Matrix3x4_OriginFromMatrix( g_studio.rotationmatrix, origin );

		pglBegin( GL_LINES );
		pglColor3f( 1, 0.5, 0 );
		pglVertex3fv( origin );
		pglVertex3fv( g_studio.lightspot );
		pglEnd();

		pglBegin( GL_LINES );
		pglColor3f( 0, 0.5, 1 );
		VectorMA( g_studio.lightspot, -64.0f, g_studio.lightvec, origin );
		pglVertex3fv( g_studio.lightspot );
		pglVertex3fv( origin );
		pglEnd();

		pglPointSize( 5.0f );
		pglColor3f( 1, 0, 0 );
		pglBegin( GL_POINTS );
		pglVertex3fv( g_studio.lightspot );
		pglEnd();
		pglPointSize( 1.0f );

		pglEnable( GL_DEPTH_TEST );
		pglEnable( GL_TEXTURE_2D );
	}

	R_StudioRestoreRenderer();
}

/*
====================
StudioRenderModel

====================
*/
static void R_StudioRenderModel( void )
{
	R_StudioSetChromeOrigin();
	R_StudioSetForceFaceFlags( 0 );

	if( g_studioDepthOnly )
	{
		R_StudioRenderFinal();
		return;
	}

	if( RI.currententity->curstate.renderfx == kRenderFxGlowShell )
	{
		RI.currententity->curstate.renderfx = kRenderFxNone;

		R_StudioRenderFinal( );

		R_StudioSetForceFaceFlags( STUDIO_NF_CHROME );
		TriSpriteTexture( gEngfuncs.GetDefaultSprite( REF_CHROME_SPRITE ), 0 );
		RI.currententity->curstate.renderfx = kRenderFxGlowShell;

		R_StudioRenderFinal( );
	}
	else
	{
		R_StudioRenderFinal( );
	}
}

/*
====================
StudioEstimateGait

====================
*/
static void R_StudioEstimateGait( entity_state_t *pplayer )
{
	vec3_t	est_velocity;
	float dt = bound( 0.0f, g_studio.frametime, 1.0f );

	if( dt == 0.0f || m_pPlayerInfo->renderframe == tr.realframecount )
	{
		m_flGaitMovement = 0;
		return;
	}

	VectorSubtract( RI.currententity->origin, m_pPlayerInfo->prevgaitorigin, est_velocity );
	VectorCopy( RI.currententity->origin, m_pPlayerInfo->prevgaitorigin );
	m_flGaitMovement = VectorLength( est_velocity );

	if( dt <= 0.0f || m_flGaitMovement / dt < 5.0f )
	{
		m_flGaitMovement = 0.0f;
		est_velocity[0] = 0.0f;
		est_velocity[1] = 0.0f;
	}

	if( est_velocity[1] == 0.0f && est_velocity[0] == 0.0f )
	{
		float	flYawDiff = RI.currententity->angles[YAW] - m_pPlayerInfo->gaityaw;

		flYawDiff = flYawDiff - (int)(flYawDiff / 360) * 360;
		if( flYawDiff > 180.0f ) flYawDiff -= 360.0f;
		if( flYawDiff < -180.0f ) flYawDiff += 360.0f;

		if( dt < 0.25f )
			flYawDiff *= dt * 4.0f;
		else flYawDiff *= dt;

		m_pPlayerInfo->gaityaw += flYawDiff;
		m_pPlayerInfo->gaityaw = m_pPlayerInfo->gaityaw - (int)(m_pPlayerInfo->gaityaw / 360) * 360;

		m_flGaitMovement = 0.0f;
	}
	else
	{
		m_pPlayerInfo->gaityaw = ( atan2( est_velocity[1], est_velocity[0] ) * 180 / M_PI_F );
		if( m_pPlayerInfo->gaityaw > 180.0f ) m_pPlayerInfo->gaityaw = 180.0f;
		if( m_pPlayerInfo->gaityaw < -180.0f ) m_pPlayerInfo->gaityaw = -180.0f;
	}

}

/*
====================
StudioProcessGait

====================
*/
static void R_StudioProcessGait( entity_state_t *pplayer )
{
	if( RI.currententity->curstate.sequence >= m_pStudioHeader->numseq )
		RI.currententity->curstate.sequence = 0;

	float dt = bound( 0.0f, g_studio.frametime, 1.0f );

	mstudioseqdesc_t *pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + RI.currententity->curstate.sequence;

	int iBlend;
	R_StudioPlayerBlend( pseqdesc, &iBlend, &RI.currententity->angles[PITCH] );

	RI.currententity->latched.prevangles[PITCH] = RI.currententity->angles[PITCH];
	RI.currententity->curstate.blending[0] = iBlend;
	RI.currententity->latched.prevblending[0] = RI.currententity->curstate.blending[0];
	RI.currententity->latched.prevseqblending[0] = RI.currententity->curstate.blending[0];
	R_StudioEstimateGait( pplayer );

	// calc side to side turning
	float flYaw = RI.currententity->angles[YAW] - m_pPlayerInfo->gaityaw;
	flYaw = flYaw - (int)(flYaw / 360) * 360;
	if( flYaw < -180.0f ) flYaw = flYaw + 360.0f;
	if( flYaw > 180.0f ) flYaw = flYaw - 360.0f;

	if( flYaw > 120.0f )
	{
		m_pPlayerInfo->gaityaw = m_pPlayerInfo->gaityaw - 180.0f;
		m_flGaitMovement = -m_flGaitMovement;
		flYaw = flYaw - 180.0f;
	}
	else if( flYaw < -120.0f )
	{
		m_pPlayerInfo->gaityaw = m_pPlayerInfo->gaityaw + 180.0f;
		m_flGaitMovement = -m_flGaitMovement;
		flYaw = flYaw + 180.0f;
	}

	// adjust torso
	RI.currententity->curstate.controller[0] = ((flYaw / 4.0f) + 30.0f) / (60.0f / 255.0f);
	RI.currententity->curstate.controller[1] = ((flYaw / 4.0f) + 30.0f) / (60.0f / 255.0f);
	RI.currententity->curstate.controller[2] = ((flYaw / 4.0f) + 30.0f) / (60.0f / 255.0f);
	RI.currententity->curstate.controller[3] = ((flYaw / 4.0f) + 30.0f) / (60.0f / 255.0f);
	RI.currententity->latched.prevcontroller[0] = RI.currententity->curstate.controller[0];
	RI.currententity->latched.prevcontroller[1] = RI.currententity->curstate.controller[1];
	RI.currententity->latched.prevcontroller[2] = RI.currententity->curstate.controller[2];
	RI.currententity->latched.prevcontroller[3] = RI.currententity->curstate.controller[3];

	RI.currententity->angles[YAW] = m_pPlayerInfo->gaityaw;
	if( RI.currententity->angles[YAW] < -0 ) RI.currententity->angles[YAW] += 360.0f;
	RI.currententity->latched.prevangles[YAW] = RI.currententity->angles[YAW];

	if( pplayer->gaitsequence >= m_pStudioHeader->numseq )
		pplayer->gaitsequence = 0;

	pseqdesc = (mstudioseqdesc_t *)((byte *)m_pStudioHeader + m_pStudioHeader->seqindex) + pplayer->gaitsequence;

	// calc gait frame
	if( pseqdesc->linearmovement[0] > 0 )
		m_pPlayerInfo->gaitframe += (m_flGaitMovement / pseqdesc->linearmovement[0]) * pseqdesc->numframes;
	else m_pPlayerInfo->gaitframe += pseqdesc->fps * dt;

	// do modulo
	m_pPlayerInfo->gaitframe = m_pPlayerInfo->gaitframe - (int)(m_pPlayerInfo->gaitframe / pseqdesc->numframes) * pseqdesc->numframes;
	if( m_pPlayerInfo->gaitframe < 0 ) m_pPlayerInfo->gaitframe += pseqdesc->numframes;
}

/*
===============
R_StudioDrawPlayer

===============
*/
static int R_StudioDrawPlayer( int flags, entity_state_t *pplayer )
{
	alight_t	lighting;
	vec3_t	dir;

	int m_nPlayerIndex = pplayer->number - 1;

	if( m_nPlayerIndex < 0 || m_nPlayerIndex >= gp_cl->maxclients )
		return 0;

	RI.currentmodel = R_StudioSetupPlayerModel( m_nPlayerIndex );
	if( RI.currentmodel == NULL )
		return 0;

	R_StudioSetHeader((studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, RI.currentmodel ));

	if( pplayer->gaitsequence )
	{
		m_pPlayerInfo = pfnPlayerInfo( m_nPlayerIndex );
		vec3_t orig_angles = Vec3( RI.currententity->angles );

		R_StudioProcessGait( pplayer );

		m_pPlayerInfo->gaitsequence = pplayer->gaitsequence;
		m_pPlayerInfo = NULL;

		R_StudioSetUpTransform( RI.currententity );
		VectorCopy( orig_angles, RI.currententity->angles );
	}
	else
	{
		RI.currententity->curstate.controller[0] = 127;
		RI.currententity->curstate.controller[1] = 127;
		RI.currententity->curstate.controller[2] = 127;
		RI.currententity->curstate.controller[3] = 127;
		RI.currententity->latched.prevcontroller[0] = RI.currententity->curstate.controller[0];
		RI.currententity->latched.prevcontroller[1] = RI.currententity->curstate.controller[1];
		RI.currententity->latched.prevcontroller[2] = RI.currententity->curstate.controller[2];
		RI.currententity->latched.prevcontroller[3] = RI.currententity->curstate.controller[3];

		m_pPlayerInfo = pfnPlayerInfo( m_nPlayerIndex );
		m_pPlayerInfo->gaitsequence = 0;

		R_StudioSetUpTransform( RI.currententity );
	}

	if( flags & STUDIO_RENDER )
	{
		// see if the bounding box lets us trivially reject, also sets
		if( !R_StudioCheckBBox( ))
			return 0;

		r_stats.c_studio_models_drawn++;
		g_studio.framecount++; // render data cache cookie

		if( m_pStudioHeader->numbodyparts == 0 )
			return 1;
	}

	m_pPlayerInfo = pfnPlayerInfo( m_nPlayerIndex );
	R_StudioSetupBones( RI.currententity );
	R_StudioSaveBones( );

	m_pPlayerInfo->renderframe = tr.realframecount;
	m_pPlayerInfo = NULL;

	if( flags & STUDIO_EVENTS )
	{
		R_StudioCalcAttachments( );
		R_StudioClientEvents( );

		// copy attachments into global entity array
		if( RI.currententity->index > 0 )
		{
			cl_entity_t *ent = CL_GetEntityByIndex( RI.currententity->index );
			memcpy( ent->attachment, RI.currententity->attachment, sizeof( vec3_t ) * 4 );
		}
	}

	if( flags & STUDIO_RENDER )
	{
		if( g_studioDepthOnly )
		{
			// Keep the server-selected body state; render the same articulated pose.
			R_StudioRenderModel();
			if( pplayer->weaponmodel )
			{
				cl_entity_t savedWeaponEntity = *RI.currententity;
				model_t *weaponModel = CL_ModelHandle( pplayer->weaponmodel );
				if( weaponModel )
				{
					m_pStudioHeader = (studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, weaponModel );
					if( m_pStudioHeader )
					{
						R_StudioMergeBones( RI.currententity, weaponModel );
						R_StudioRenderModel();
					}
				}
				*RI.currententity = savedWeaponEntity;
			}
			return 1;
		}

		// change body if it's a menu entity
		if( cl_himodels->value && ( RI.currentmodel != RI.currententity->model || !FBitSet( RI.rvp.flags, RF_DRAW_WORLD )))
		{
			// show highest resolution multiplayer model
			RI.currententity->curstate.body = 255;
		}

		if( !( !gpGlobals->developer && gp_cl->maxclients == 1 ) && ( RI.currentmodel == RI.currententity->model ))
			RI.currententity->curstate.body = 1; // force helmet

		lighting.plightvec = dir;
		R_StudioEntityDynamicLight( RI.currententity, &lighting, FBitSet( RI.rvp.flags, RF_DRAW_WORLD ), g_studio.time, g_studio.lightspot, g_studio.lightvec );

		R_StudioEntityLight( &lighting );

		// model and frame independant
		R_StudioSetupLighting( &lighting );

		m_pPlayerInfo = pfnPlayerInfo( m_nPlayerIndex );

		// get remap colors
		g_nTopColor = m_pPlayerInfo->topcolor;
		g_nBottomColor = m_pPlayerInfo->bottomcolor;

		if( g_nTopColor < 0 ) g_nTopColor = 0;
		if( g_nTopColor > 360 ) g_nTopColor = 360;
		if( g_nBottomColor < 0 ) g_nBottomColor = 0;
		if( g_nBottomColor > 360 ) g_nBottomColor = 360;

		R_StudioSetRemapColors( g_nTopColor, g_nBottomColor );

		R_StudioRenderModel( );
		m_pPlayerInfo = NULL;

		if( pplayer->weaponmodel )
		{
			cl_entity_t	saveent = *RI.currententity;
			model_t		*pweaponmodel = CL_ModelHandle( pplayer->weaponmodel );

			m_pStudioHeader = (studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, pweaponmodel );

			R_StudioMergeBones( RI.currententity, pweaponmodel );
			R_StudioSetupLighting( &lighting );
			R_StudioRenderModel( );
			R_StudioCalcAttachments( );

			*RI.currententity = saveent;
		}
	}

	return 1;
}

/*
===============
R_StudioDrawModel

===============
*/
static int R_StudioDrawModel( int flags )
{
	alight_t	lighting;
	vec3_t	dir;

	if( RI.currententity->curstate.renderfx == kRenderFxDeadPlayer )
	{
		if( RI.currententity->curstate.renderamt <= 0 ||
			RI.currententity->curstate.renderamt > gp_cl->maxclients )
			return 0;

		// get copy of player
		entity_state_t deadplayer = *R_StudioGetPlayerState( RI.currententity->curstate.renderamt - 1 );

		// clear weapon, movement state
		deadplayer.number = RI.currententity->curstate.renderamt;
		deadplayer.weaponmodel = 0;
		deadplayer.gaitsequence = 0;

		deadplayer.movetype = MOVETYPE_NONE;
		VectorCopy( RI.currententity->curstate.angles, deadplayer.angles );
		VectorCopy( RI.currententity->curstate.origin, deadplayer.origin );

		g_studio.interpolate = false;
		int result = R_StudioDrawPlayer( flags, &deadplayer ); // draw as though it were a player
		g_studio.interpolate = true;

		return result;
	}

	R_StudioSetHeader((studiohdr_t *)gEngfuncs.Mod_Extradata( mod_studio, RI.currentmodel ));

	R_StudioSetUpTransform( RI.currententity );

	if( flags & STUDIO_RENDER )
	{
		// see if the bounding box lets us trivially reject, also sets
		if( !R_StudioCheckBBox( ))
			return 0;

		r_stats.c_studio_models_drawn++;
		g_studio.framecount++; // render data cache cookie

		if( m_pStudioHeader->numbodyparts == 0 )
			return 1;
	}

	if( RI.currententity->curstate.movetype == MOVETYPE_FOLLOW )
		R_StudioMergeBones( RI.currententity, RI.currentmodel );
	else R_StudioSetupBones( RI.currententity );

	/*
	 * The built-in Studio renderer does not enter the client's
	 * StudioModelRenderer::StudioDrawModel callback. Forward the live
	 * viewmodel pose after the engine has evaluated its final bone matrices.
	 */
	if( ( flags & STUDIO_RENDER ) && !g_studioDepthOnly &&
		RI.currententity == tr.viewent &&
		pStudioDraw && pStudioDraw->version >= STUDIO_INTERFACE_VERSION &&
		pStudioDraw->StudioCaptureTrail3D )
	{
		pStudioDraw->StudioCaptureTrail3D(
			RI.currententity, RI.currentmodel, m_pStudioHeader );
	}

	R_StudioSaveBones();

	if( flags & STUDIO_EVENTS )
	{
		R_StudioCalcAttachments( );
		R_StudioClientEvents( );

		// copy attachments into global entity array
		if( RI.currententity->index > 0 )
		{
			cl_entity_t *ent = CL_GetEntityByIndex( RI.currententity->index );
			memcpy( ent->attachment, RI.currententity->attachment, sizeof( vec3_t ) * 4 );
		}
	}

	if( flags & STUDIO_RENDER )
	{
		if( g_studioDepthOnly )
		{
			R_StudioRenderModel();
			return 1;
		}

		lighting.plightvec = dir;
		R_StudioEntityDynamicLight( RI.currententity, &lighting, FBitSet( RI.rvp.flags, RF_DRAW_WORLD ), g_studio.time, g_studio.lightspot, g_studio.lightvec );

		R_StudioEntityLight( &lighting );

		// model and frame independant
		R_StudioSetupLighting( &lighting );

		// get remap colors
		g_nTopColor = RI.currententity->curstate.colormap & 0xFF;
		g_nBottomColor = (RI.currententity->curstate.colormap & 0xFF00) >> 8;

		R_StudioSetRemapColors( g_nTopColor, g_nBottomColor );

		R_StudioRenderModel();
	}

	return 1;
}

/*
=================
R_StudioDrawModelInternal
=================
*/
static void R_StudioDrawModelInternal( cl_entity_t *e, int flags )
{
	/*
	 * A fresh networked ragdoll pose must take precedence over the normal
	 * world-renderer selection. Some studio passes do not set RF_DRAW_WORLD,
	 * but they still need the same authoritative bone transforms; checking
	 * that flag first silently sent those passes through the built-in renderer.
	 */
	if( R_StudioHasClientRagdollPose( e ))
	{
		const int rendered = pStudioDraw->StudioDrawModel( flags );

		/*
		 * The client renderer skips StudioCheckBBox for a fresh Jolt pose,
		 * which also bypasses the normal ambient-cache collection callback.
		 * Register the entity only after the client has generated its final
		 * articulated bone transforms, then observe that pose for the cache.
		 */
		if( !g_studioDepthOnly && rendered && ( flags & STUDIO_RENDER ) && m_pStudioHeader &&
			m_pStudioHeader->numbodyparts > 0 && m_pStudioHeader->numbones > 0 )
		{
			R_StudioAmbientCollect( e );
			R_StudioAmbientObservePose( e, m_pStudioHeader->numbones );
		}
	}
	else if( !FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))
	{
		if( e->player )
			R_StudioDrawPlayer( flags, &e->curstate );
		else R_StudioDrawModel( flags );
	}
	else if( unlikely( r_studio_builtin_renderer.value ))
	{
		if( e->player )
			R_StudioDrawPlayer( flags, R_StudioGetPlayerState( e->index - 1 ));
		else R_StudioDrawModel( flags );
	}
	else
	{
		// select the properly method
		if( e->player )
			pStudioDraw->StudioDrawPlayer( flags, R_StudioGetPlayerState( e->index - 1 ));
		else pStudioDraw->StudioDrawModel( flags );
	}
}

static cl_entity_t *R_FindParentEntity( cl_entity_t *e, cl_entity_t **entities, uint num_entities )
{
	for( uint i = 0; i < num_entities; i++ )
	{
		if( entities[i]->index == e->curstate.aiment )
			return entities[i];
	}

	return NULL;
}

/*
=================
R_DrawStudioModel
=================
*/
void R_DrawStudioModel( cl_entity_t *e )
{
	if( FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ))
		return;

	R_StudioSetupTimings();
	R_StudioAmbientDebugStudioDraw( e );

	if( e->player )
	{
		R_StudioDrawModelInternal( e, STUDIO_RENDER|STUDIO_EVENTS );
	}
	else if( e->curstate.movetype == MOVETYPE_FOLLOW )
	{
		cl_entity_t *parent = CL_GetEntityByIndex( e->curstate.aiment );

		if( !parent || !parent->model || parent->model->type != mod_studio )
			return;

		parent = R_FindParentEntity( e, tr.draw_list->solid_entities, tr.draw_list->num_solid_entities );

		if( !parent )
			parent = R_FindParentEntity( e, tr.draw_list->trans_entities, tr.draw_list->num_trans_entities );

		if( parent )
		{
			RI.currententity = parent;
			R_StudioDrawModelInternal( RI.currententity, 0 );
			VectorCopy( RI.currententity->curstate.origin, e->curstate.origin );
			VectorCopy( RI.currententity->origin, e->origin );
			RI.currententity = e;

			R_StudioDrawModelInternal( e, STUDIO_RENDER|STUDIO_EVENTS );
		}
	}
	else
	{
		R_StudioDrawModelInternal( e, STUDIO_RENDER|STUDIO_EVENTS );
	}
}

/*
==========================
R_DrawStudioModelShadow

Build the animated studio pose without dispatching events or leaving
renderer-side animation changes behind.
==========================
*/
void R_DrawStudioModelShadow( cl_entity_t *e )
{
	if( !e || FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ) ||
		e->curstate.movetype == MOVETYPE_FOLLOW )
		return;

	cl_entity_t savedEntity = *e;
	cl_entity_t *savedCurrentEntity = RI.currententity;
	model_t *savedCurrentModel = RI.currentmodel;
	player_info_t savedPlayerInfo;
	player_info_t *playerInfo = NULL;
	entity_state_t savedPlayerState;
	entity_state_t *playerState = NULL;
	int playerIndex = -1;

	if( e->curstate.renderfx == kRenderFxDeadPlayer )
		playerIndex = e->curstate.renderamt - 1;
	else if( e->player )
		playerIndex = e->curstate.number - 1;

	if( playerIndex >= 0 && playerIndex < gp_cl->maxclients )
	{
		playerInfo = pfnPlayerInfo( playerIndex );
		if( playerInfo )
			savedPlayerInfo = *playerInfo;
		if( e->player )
		{
			playerState = R_StudioGetPlayerState( playerIndex );
			if( playerState )
				savedPlayerState = *playerState;
		}
	}

	const qboolean savedDepthOnly = g_studioDepthOnly;
	const qboolean savedAmbientCollecting = g_studioAmbientCollecting;
	g_studioDepthOnly = true;
	g_studioAmbientCollecting = false;

	R_StudioSetupTimings();
	R_StudioDrawModelInternal( e, STUDIO_RENDER );

	g_studioDepthOnly = savedDepthOnly;
	g_studioAmbientCollecting = savedAmbientCollecting;
	if( playerState )
		*playerState = savedPlayerState;
	if( playerInfo )
		*playerInfo = savedPlayerInfo;
	*e = savedEntity;
	RI.currententity = savedCurrentEntity;
	RI.currentmodel = savedCurrentModel;
	R_LoadIdentity();
}


/*
=================
R_RunViewmodelEvents
=================
*/
void R_RunViewmodelEvents( void )
{
	if( r_drawviewmodel->value == 0 )
		return;

	if( ENGINE_GET_PARM( PARM_THIRDPERSON ))
		return;

	// ignore in thirdperson, camera view or client is died
	if( FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ) || ENGINE_GET_PARM( PARM_LOCAL_HEALTH ) <= 0 || !CL_IsViewEntityLocalPlayer())
		return;

	RI.currententity = tr.viewent;

	if( !RI.currententity->model || RI.currententity->model->type != mod_studio )
		return;

	R_StudioSetupTimings();

	vec3_t simorg = Vec3( gp_cl->simorg );
	for( int i = 0; i < 4; i++ )
		VectorCopy( simorg, RI.currententity->attachment[i] );
	RI.currentmodel = RI.currententity->model;

	R_StudioDrawModelInternal( RI.currententity, STUDIO_EVENTS );
}

/*
=================
R_DrawViewModel
=================
*/
void R_DrawViewModel( void )
{
	cl_entity_t	*view = tr.viewent;

	R_GatherPlayerLight( view );

	if( r_drawviewmodel->value == 0 )
		return;

	if( ENGINE_GET_PARM( PARM_THIRDPERSON ))
		return;

	// ignore in thirdperson, camera view or client is died
	if( FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP ) || ENGINE_GET_PARM( PARM_LOCAL_HEALTH ) <= 0 || !CL_IsViewEntityLocalPlayer())
		return;

	tr.blend = CL_FxBlend( view ) / 255.0f;
	if( !R_ModelOpaque( view->curstate.rendermode ) && tr.blend <= 0.0f )
		return; // invisible ?

	RI.currententity = view;

	if( !RI.currententity->model )
		return;

	// adjust the depth range to prevent view model from poking into walls
	pglDepthRange( gldepthmin, gldepthmin + VIEWMODEL_DEPTH_RANGE * ( gldepthmax - gldepthmin ));
	RI.currentmodel = RI.currententity->model;

	switch( RI.currententity->model->type )
	{
	case mod_alias:
		R_DrawAliasModel( RI.currententity );
		break;
	case mod_studio:
		R_StudioSetupTimings();
		R_StudioDrawModelInternal( RI.currententity, STUDIO_RENDER );
		break;
	}

	// restore depth range
	pglDepthRange( gldepthmin, gldepthmax );
}

/*
====================
R_StudioLoadTexture

load model texture with unique name
====================
*/
static void R_StudioLoadTexture( model_t *mod, studiohdr_t *phdr, mstudiotexture_t *ptexture )
{
	int		flags = 0;
	char		texname[128], name[128], mdlname[128];
	texture_t		*tx = NULL;
	qboolean load_external = false;

	if( ptexture->flags & STUDIO_NF_NORMALMAP )
		flags |= (TF_NORMALMAP);

	// store some textures for remapping
	if( !Q_strnicmp( ptexture->name, "DM_Base", 7 ) || !Q_strnicmp( ptexture->name, "remap", 5 ))
	{
		char	val[6];

		int i = mod->numtextures;
		mod->textures = (texture_t **)Mem_Realloc( mod->mempool, mod->textures, ( i + 1 ) * sizeof( texture_t* ));
		int size = ptexture->width * ptexture->height + 768;
		tx = Mem_Calloc( mod->mempool, sizeof( *tx ) + size );
		mod->textures[i] = tx;

		// store ranges into anim_min, anim_max etc
		if( !Q_strnicmp( ptexture->name, "DM_Base", 7 ))
		{
			Q_strncpy( tx->name, "DM_Base", sizeof( tx->name ));
			tx->anim_min = PLATE_HUE_START; // topcolor start
			tx->anim_max = PLATE_HUE_END; // topcolor end
			// bottomcolor start always equal is (topcolor end + 1)
			tx->anim_total = SUIT_HUE_END;// bottomcolor end
		}
		else
		{
			Q_strncpy( tx->name, "DM_User", sizeof( tx->name )); // custom remapped
			Q_strncpy( val, ptexture->name + 7, 4 );
			tx->anim_min = bound( 0, Q_atoi( val ), 255 ); // topcolor start
			Q_strncpy( val, ptexture->name + 11, 4 );
			tx->anim_max = bound( 0, Q_atoi( val ), 255 ); // topcolor end
			// bottomcolor start always equal is (topcolor end + 1)
			Q_strncpy( val, ptexture->name + 15, 4 );
			tx->anim_total = bound( 0, Q_atoi( val ), 255 ); // bottomcolor end
		}

		tx->width = ptexture->width;
		tx->height = ptexture->height;

		// the pixels immediately follow the structures
		byte *pixels = (byte *)phdr + ptexture->index;
		memcpy( tx+1, pixels, size );

		ptexture->flags |= STUDIO_NF_COLORMAP;	// yes, this is colormap image
		flags |= TF_FORCE_COLOR;

		mod->numtextures++;	// done
	}

	Q_strncpy( mdlname, mod->name, sizeof( mdlname ));
	COM_FileBase( ptexture->name, name, sizeof( name ));
	COM_StripExtension( mdlname );

	if( FBitSet( ptexture->flags, STUDIO_NF_NOMIPS ))
		SetBits( flags, TF_NOMIPMAP );

	if( FBitSet( gp_host->features, ENGINE_IMPROVED_LINETRACE ) && FBitSet( ptexture->flags, STUDIO_NF_MASKED ))
		flags |= TF_KEEP_SOURCE; // Paranoia2 texture alpha-tracing

	// NOTE: colormaps must have the palette for properly work. Ignore them
	if( Mod_AllowMaterials( ) && !FBitSet( ptexture->flags, STUDIO_NF_COLORMAP ))
	{
		if( R_SearchForTextureReplacement( texname, sizeof( texname ), mdlname, "materials/%s/%s.tga", mdlname, name ))
		{
			int gl_texturenum = GL_LoadTexture( texname, NULL, 0, flags );
			R_TextureReplacementReport( mdlname, gl_texturenum, texname );
			if(( load_external = gl_texturenum != 0 ))
				ptexture->index = gl_texturenum;
		}
	}

	if( !load_external )
	{
		// NOTE: replace index with pointer to start of imagebuffer, ImageLib expected it
		gEngfuncs.Image_SetMDLPointer((byte *)phdr + ptexture->index);
		size_t size = sizeof( mstudiotexture_t ) + ptexture->width * ptexture->height + 768;

		// build the texname
		Q_snprintf( texname, sizeof( texname ), "#%s/%s.mdl", mdlname, name );
		ptexture->index = GL_LoadTexture( texname, (byte *)ptexture, size, flags );
	}

	if( !ptexture->index )
	{
		ptexture->index = tr.defaultTexture;
	}
	else if( tx )
	{
		// duplicate texnum for easy acess
		tx->gl_texturenum = ptexture->index;
	}
}

/*
=================
Mod_StudioLoadTextures
=================
*/
void Mod_StudioLoadTextures( model_t *mod, void *data )
{
	studiohdr_t	*phdr = (studiohdr_t *)data;

	if( !phdr )
		return;

	mstudiotexture_t *ptexture = (mstudiotexture_t *)(((byte *)phdr) + phdr->textureindex);
	if( phdr->textureindex > 0 )
	{
		for( int i = 0; i < phdr->numtextures; i++ )
			R_StudioLoadTexture( mod, phdr, &ptexture[i] );
	}
}

/*
=================
Mod_StudioUnloadTextures
=================
*/
void Mod_StudioUnloadTextures( void *data )
{
	studiohdr_t	*phdr = (studiohdr_t *)data;

	if( !phdr )
		return;

	mstudiotexture_t *ptexture = (mstudiotexture_t *)(((byte *)phdr) + phdr->textureindex);

	// release all textures
	for( int i = 0; i < phdr->numtextures; i++ )
	{
		if( ptexture[i].index == tr.defaultTexture )
			continue;
		GL_FreeTexture( ptexture[i].index );
	}
}

static void pfnStudioDynamicLight( cl_entity_t *ent, alight_t *plight )
{
	R_StudioEntityDynamicLight( ent, plight, FBitSet( RI.rvp.flags, RF_DRAW_WORLD ), g_studio.time, g_studio.lightspot, g_studio.lightvec );
}

qboolean R_StudioFillAPI( engine_studio_api_t *api, r_studio_interface_t *pDefaultDraw )
{
	cl_righthand = gEngfuncs.pfnGetCvarPointer( "cl_righthand" );

	api->GetCurrentEntity        = pfnGetCurrentEntity;
	api->PlayerInfo              = pfnPlayerInfo;
	api->GetPlayerState          = R_StudioGetPlayerState;
	api->GetTimes                = pfnGetEngineTimes;
	api->GetViewInfo             = pfnGetViewInfo;
	api->GetModelCounters        = pfnGetModelCounters;
	api->StudioGetBoneTransform  = pfnStudioGetBoneTransform;
	api->StudioGetLightTransform = pfnStudioGetLightTransform;
	api->StudioGetRotationMatrix = pfnStudioGetRotationMatrix;
	api->StudioSetupModel        = R_StudioSetupModel;
	api->StudioCheckBBox         = R_StudioCheckBBox;
	api->StudioDynamicLight      = pfnStudioDynamicLight;
	api->StudioEntityLight       = R_StudioEntityLight;
	api->StudioSetupLighting     = R_StudioSetupLighting;
	api->StudioDrawPoints        = R_StudioDrawPoints;
	api->StudioDrawHulls         = R_StudioDrawHulls;
	api->StudioDrawAbsBBox       = R_StudioDrawAbsBBox;
	api->StudioDrawBones         = R_StudioDrawBones;
	api->StudioSetupSkin         = (void *)R_StudioSetupSkin;
	api->StudioSetRemapColors    = R_StudioSetRemapColors;
	api->SetupPlayerModel        = R_StudioSetupPlayerModel;
	api->StudioClientEvents      = R_StudioClientEvents;
	api->GetForceFaceFlags       = R_StudioGetForceFaceFlags;
	api->SetForceFaceFlags       = R_StudioSetForceFaceFlags;
	api->StudioSetHeader         = (void *)R_StudioSetHeader;
	api->SetRenderModel          = R_StudioSetRenderModel;
	api->SetupRenderer           = R_StudioSetupRenderer;
	api->RestoreRenderer         = R_StudioRestoreRenderer;
	api->SetChromeOrigin         = R_StudioSetChromeOrigin;
	api->GL_StudioDrawShadow     = GL_StudioDrawShadow;
	api->GL_SetRenderMode        = GL_StudioSetRenderMode;
	api->StudioDecalShoot         = R_StudioDecalShoot;
	api->StudioClearDecals        = R_StudioClearDecals;
	api->StudioDecalProject       = R_StudioDecalProject;
	api->StudioSetRenderamt      = R_StudioSetRenderamt;
	api->StudioSetCullState      = R_StudioSetCullState;
	api->StudioRenderShadow      = R_StudioRenderShadow;

	pDefaultDraw->version         = STUDIO_INTERFACE_VERSION;
	pDefaultDraw->StudioDrawModel  = R_StudioDrawModel;
	pDefaultDraw->StudioDrawPlayer = R_StudioDrawPlayer;
	pDefaultDraw->StudioHasRagdollPose = NULL;
	pDefaultDraw->StudioCaptureTrail3D = NULL;

	return true;
}

void R_StudioSetDrawInterface( r_studio_interface_t *pDraw )
{
	pStudioDraw = pDraw;
}
