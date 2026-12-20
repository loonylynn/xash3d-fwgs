/*
cl_trail3d.c - runtime Trail3D effects
Copyright (C) 2026 Xash3D FWGS contributors

This implementation adapts the runtime trail history and ribbon behavior of
Godot's Trail3D to Xash3D's client-effects and renderer interfaces.

The following upstream MIT notices apply to the adapted trail-generation
design and related calculations:

Godot Engine contributors:
Copyright (c) 2014-present Godot Engine contributors.
Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.

CozyCubeGames:
Copyright (c) 2024 CozyCubeGames.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notices and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.

The engine-side implementation is GPL-3.0-or-later as part of Xash3D FWGS.
*/

#include "common.h"
#include "client.h"
#include "r_efx.h"
#include "pm_local.h"

extern cl_entity_t *R_BeamGetEntity( int index );

#define MAX_TRAIL3D_OBJECTS 96

static CVAR_DEFINE_AUTO( cl_draw_trail3d, "1", FCVAR_CHEAT, "render runtime Trail3D effects" );

static TRAIL3D *cl_trail3d_pool;
static TRAIL3D *cl_trail3d_free;
static TRAIL3D *cl_trail3d_active;
static double cl_trail3d_last_update = -1.0e30;

static unsigned int Trail3D_OldestIndex( const TRAIL3D *trail )
{
	return ( trail->head + TRAIL3D_MAX_POINTS - trail->count + 1 ) % TRAIL3D_MAX_POINTS;
}

static trail3d_sample_t *Trail3D_GetSample( TRAIL3D *trail, unsigned int chronologicalIndex )
{
	unsigned int index = ( Trail3D_OldestIndex( trail ) + chronologicalIndex ) % TRAIL3D_MAX_POINTS;
	return &trail->points[index];
}

static const trail3d_sample_t *Trail3D_GetSampleConst( const TRAIL3D *trail, unsigned int chronologicalIndex )
{
	unsigned int index = ( Trail3D_OldestIndex( trail ) + chronologicalIndex ) % TRAIL3D_MAX_POINTS;
	return &trail->points[index];
}

static void Trail3D_NormalizeUp( vec3_t up )
{
	float length = VectorLength( up );

	if( length < 0.001f )
		VectorSet( up, 0.0f, 0.0f, 1.0f );
	else
		VectorScale( up, 1.0f / length, up );
}

static void Trail3D_GetPathPosition( const TRAIL3D *trail, const trail3d_sample_t *sample, vec3_t position )
{
	if( FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
	{
		VectorAdd( sample->origin, sample->tip, position );
		VectorScale( position, 0.5f, position );
	}
	else
	{
		VectorCopy( sample->origin, position );
	}
}

static void Trail3D_StorePoint( TRAIL3D *trail, const vec3_t origin, const vec3_t up, float time, float uvDistance )
{
	unsigned int next;

	if( trail->count == 0 )
	{
		next = 0;
		trail->count = 1;
	}
	else
	{
		next = ( trail->head + 1 ) % TRAIL3D_MAX_POINTS;
		if( trail->count < TRAIL3D_MAX_POINTS )
			trail->count++;
	}

	trail->head = next;
	VectorCopy( origin, trail->points[next].origin );
	VectorCopy( origin, trail->points[next].tip );
	VectorCopy( up, trail->points[next].up );
	trail->points[next].time = time;
	trail->points[next].uv_distance = uvDistance;
	trail->points[next].alpha = 1.0f;
}

static void Trail3D_PopOldest( TRAIL3D *trail )
{
	if( trail->count > 0 )
		trail->count--;
}

static float Trail3D_TotalLength( const TRAIL3D *trail )
{
	float total = 0.0f;

	for( unsigned int i = 1; i < trail->count; i++ )
	{
		const trail3d_sample_t *a = Trail3D_GetSampleConst( trail, i - 1 );
		const trail3d_sample_t *b = Trail3D_GetSampleConst( trail, i );
		vec3_t aPosition, bPosition, delta;
		Trail3D_GetPathPosition( trail, a, aPosition );
		Trail3D_GetPathPosition( trail, b, bPosition );
		VectorSubtract( bPosition, aPosition, delta );
		total += VectorLength( delta );
	}

	return total;
}

static void Trail3D_AddPointInternal( TRAIL3D *trail, const vec3_t origin, const vec3_t inputUp, float time )
{
	vec3_t up;
	float distance = 0.0f;
	float uvDistance = 0.0f;

	if( inputUp ) VectorCopy( inputUp, up );
	else VectorSet( up, 0.0f, 0.0f, 1.0f );
	Trail3D_NormalizeUp( up );

	if( trail->count > 0 )
	{
		trail3d_sample_t *last = Trail3D_GetSample( trail, trail->count - 1 );
		vec3_t delta;
		VectorSubtract( origin, last->origin, delta );
		distance = VectorLength( delta );
		if( distance < 0.0001f )
			return;
		if( distance < trail->min_section_length )
		{
			if( trail->count > 1 )
			{
				trail3d_sample_t *previous = Trail3D_GetSample( trail, trail->count - 2 );
				vec3_t fromPrevious;
				VectorSubtract( origin, previous->origin, fromPrevious );
				last->uv_distance = previous->uv_distance + VectorLength( fromPrevious );
			}
			VectorCopy( origin, last->origin );
			VectorCopy( up, last->up );
			last->time = time;
			return;
		}
		uvDistance = last->uv_distance + distance;
	}

	Trail3D_StorePoint( trail, origin, up, time, uvDistance );
}

static void Trail3D_AddSegmentInternal( TRAIL3D *trail, const vec3_t base, const vec3_t tip, float time )
{
	static const vec3_t defaultUp = { 0.0f, 0.0f, 1.0f };
	trail3d_sample_t *last;
	vec3_t newCenter, oldCenter, baseDelta, tipDelta, centerDelta;
	float endpointMotion, centerDistance, uvDistance;

	if( !trail || !base || !tip || !trail->emitting )
		return;

	if( trail->count == 0 )
	{
		Trail3D_StorePoint( trail, base, defaultUp, time, 0.0f );
		last = Trail3D_GetSample( trail, trail->count - 1 );
		VectorCopy( tip, last->tip );
		return;
	}

	last = Trail3D_GetSample( trail, trail->count - 1 );
	VectorSubtract( base, last->origin, baseDelta );
	VectorSubtract( tip, last->tip, tipDelta );
	endpointMotion = Q_max( VectorLength( baseDelta ), VectorLength( tipDelta ) );
	if( endpointMotion < 0.0001f )
		return;

	VectorAdd( base, tip, newCenter );
	VectorScale( newCenter, 0.5f, newCenter );
	VectorAdd( last->origin, last->tip, oldCenter );
	VectorScale( oldCenter, 0.5f, oldCenter );
	VectorSubtract( newCenter, oldCenter, centerDelta );
	centerDistance = VectorLength( centerDelta );

	if( endpointMotion < trail->min_section_length && trail->count > 1 )
	{
		trail3d_sample_t *previous = Trail3D_GetSample( trail, trail->count - 2 );
		vec3_t previousCenter, fromPrevious;
		VectorAdd( previous->origin, previous->tip, previousCenter );
		VectorScale( previousCenter, 0.5f, previousCenter );
		VectorSubtract( newCenter, previousCenter, fromPrevious );
		last->uv_distance = previous->uv_distance + VectorLength( fromPrevious );
		VectorCopy( base, last->origin );
		VectorCopy( tip, last->tip );
		last->time = time;
		last->alpha = 1.0f;
		return;
	}

	uvDistance = last->uv_distance + centerDistance;
	Trail3D_StorePoint( trail, base, defaultUp, time, uvDistance );
	last = Trail3D_GetSample( trail, trail->count - 1 );
	VectorCopy( tip, last->tip );
}

static void Trail3D_UpdateHead( TRAIL3D *trail, const vec3_t origin, const vec3_t inputUp, float time )
{
	vec3_t up;
	VectorCopy( inputUp, up );
	Trail3D_NormalizeUp( up );

	if( trail->count == 0 )
	{
		Trail3D_StorePoint( trail, origin, up, time, 0.0f );
		return;
	}

	trail3d_sample_t *head = Trail3D_GetSample( trail, trail->count - 1 );
	vec3_t delta;
	VectorSubtract( origin, head->origin, delta );
	float distance = VectorLength( delta );

	if( distance > trail->min_section_length )
	{
		Trail3D_StorePoint( trail, origin, up, time, head->uv_distance + distance );
		return;
	}

	VectorCopy( origin, head->origin );
	VectorCopy( up, head->up );
	head->time = time;

	if( trail->count > 1 )
	{
		trail3d_sample_t *previous = Trail3D_GetSample( trail, trail->count - 2 );
		vec3_t fromPrevious;
		VectorSubtract( origin, previous->origin, fromPrevious );
		head->uv_distance = previous->uv_distance + VectorLength( fromPrevious );
	}
}

static qboolean Trail3D_GetEntityTransform( const TRAIL3D *trail, vec3_t origin, vec3_t up )
{
	cl_entity_t *entity = R_BeamGetEntity( trail->entityIndex );
	vec3_t forward, right;

	if( !entity )
		return false;

	if( trail->attachment > 0 && trail->attachment <= 4 )
		VectorCopy( entity->attachment[trail->attachment - 1], origin );
	else
		VectorCopy( entity->origin, origin );

	AngleVectors( entity->angles, forward, right, up );
	Trail3D_NormalizeUp( up );
	return true;
}

static void Trail3D_TrimLifetime( TRAIL3D *trail, float time )
{
	float cutoff = time - trail->lifetime;

	while( trail->count > 1 )
	{
		trail3d_sample_t *oldest = Trail3D_GetSample( trail, 0 );
		trail3d_sample_t *next = Trail3D_GetSample( trail, 1 );

		if( next->time <= cutoff )
		{
			Trail3D_PopOldest( trail );
			continue;
		}

		if( oldest->time < cutoff && next->time > oldest->time )
		{
			float fraction = bound( 0.0f, ( cutoff - oldest->time ) / ( next->time - oldest->time ), 1.0f );
			vec3_t delta;
			VectorSubtract( next->origin, oldest->origin, delta );
			VectorMA( oldest->origin, fraction, delta, oldest->origin );
			VectorSubtract( next->tip, oldest->tip, delta );
			VectorMA( oldest->tip, fraction, delta, oldest->tip );
			oldest->alpha += ( next->alpha - oldest->alpha ) * fraction;
			for( int axis = 0; axis < 3; axis++ )
				oldest->up[axis] += ( next->up[axis] - oldest->up[axis] ) * fraction;
			Trail3D_NormalizeUp( oldest->up );
			oldest->uv_distance += ( next->uv_distance - oldest->uv_distance ) * fraction;
			oldest->time = cutoff;
		}
		break;
	}

	if( trail->count == 1 && Trail3D_GetSample( trail, 0 )->time <= cutoff )
		trail->count = 0;
}

static void Trail3D_TrimLength( TRAIL3D *trail )
{
	float total = Trail3D_TotalLength( trail );

	while( trail->count > 2 && total > trail->max_length )
	{
		const trail3d_sample_t *oldest = Trail3D_GetSampleConst( trail, 0 );
		const trail3d_sample_t *next = Trail3D_GetSampleConst( trail, 1 );
		vec3_t oldestPosition, nextPosition, delta;
		Trail3D_GetPathPosition( trail, oldest, oldestPosition );
		Trail3D_GetPathPosition( trail, next, nextPosition );
		VectorSubtract( nextPosition, oldestPosition, delta );
		total -= VectorLength( delta );
		Trail3D_PopOldest( trail );
	}

	if( trail->count >= 2 && total > trail->max_length )
	{
		trail3d_sample_t *oldest = Trail3D_GetSample( trail, 0 );
		trail3d_sample_t *next = Trail3D_GetSample( trail, 1 );
		vec3_t oldestPosition, nextPosition, delta;
		Trail3D_GetPathPosition( trail, oldest, oldestPosition );
		Trail3D_GetPathPosition( trail, next, nextPosition );
		VectorSubtract( nextPosition, oldestPosition, delta );
		float length = VectorLength( delta );

		if( length > 0.0001f )
		{
			float fraction = bound( 0.0f, ( total - trail->max_length ) / length, 1.0f );
			VectorSubtract( next->origin, oldest->origin, delta );
			VectorMA( oldest->origin, fraction, delta, oldest->origin );
			VectorSubtract( next->tip, oldest->tip, delta );
			VectorMA( oldest->tip, fraction, delta, oldest->tip );
			oldest->alpha += ( next->alpha - oldest->alpha ) * fraction;
			for( int axis = 0; axis < 3; axis++ )
				oldest->up[axis] += ( next->up[axis] - oldest->up[axis] ) * fraction;
			Trail3D_NormalizeUp( oldest->up );
			oldest->uv_distance += ( next->uv_distance - oldest->uv_distance ) * fraction;
			oldest->time += ( next->time - oldest->time ) * fraction;
		}
	}
}

static void Trail3D_Free( TRAIL3D *trail )
{
	TRAIL3D **link = &cl_trail3d_active;

	while( *link )
	{
		if( *link == trail )
		{
			*link = trail->next;
			memset( trail, 0, sizeof( *trail ) );
			trail->next = cl_trail3d_free;
			cl_trail3d_free = trail;
			return;
		}
		link = &(*link)->next;
	}
}

void CL_InitTrail3D( void )
{
	if( !cl_trail3d_pool )
		cl_trail3d_pool = Mem_Calloc( cls.mempool, sizeof( TRAIL3D ) * MAX_TRAIL3D_OBJECTS );

	CL_ClearTrail3D();
	Cvar_RegisterVariable( &cl_draw_trail3d );
}

void CL_ClearTrail3D( void )
{
	if( !cl_trail3d_pool )
		return;

	cl_trail3d_active = NULL;
	cl_trail3d_free = cl_trail3d_pool;

	for( int i = 0; i < MAX_TRAIL3D_OBJECTS; i++ )
	{
		memset( &cl_trail3d_pool[i], 0, sizeof( TRAIL3D ) );
		cl_trail3d_pool[i].next = ( i + 1 < MAX_TRAIL3D_OBJECTS ) ? &cl_trail3d_pool[i + 1] : NULL;
	}

	cl_trail3d_last_update = -1.0e30;
}

void CL_FreeTrail3D( void )
{
	if( cl_trail3d_pool )
		Mem_Free( cl_trail3d_pool );

	cl_trail3d_pool = NULL;
	cl_trail3d_free = NULL;
	cl_trail3d_active = NULL;
	cl_trail3d_last_update = -1.0e30;
}

TRAIL3D * GAME_EXPORT R_Trail3DCreate( const trail3d_params_t *params )
{
	TRAIL3D *trail;

	if( !params || !cl_trail3d_free )
		return NULL;

	trail = cl_trail3d_free;
	cl_trail3d_free = trail->next;
	memset( trail, 0, sizeof( *trail ) );

	trail->flags = params->flags;
	trail->entityIndex = params->entityIndex;
	trail->attachment = bound( 0, params->attachment, 4 );
	trail->modelIndex = params->modelIndex;
	trail->frame = Q_max( 0, params->frame );
	trail->width = params->width > 0.0f ? params->width : 1.0f;
	trail->min_section_length = params->min_section_length > 0.0f ? params->min_section_length : 4.0f;
	trail->tiling_multiplier = params->tiling_multiplier > 0.0f ? params->tiling_multiplier : 1.0f;
	trail->lifetime = params->lifetime > 0.0f ? params->lifetime : 0.2f;
	trail->max_length = params->max_length > 0.0f ? params->max_length : 128.0f;
	trail->emitting = 1;

	for( int i = 0; i < 4; i++ )
		trail->color[i] = bound( 0.0f, params->color[i], 1.0f );

	if( trail->color[0] == 0.0f && trail->color[1] == 0.0f &&
		trail->color[2] == 0.0f && trail->color[3] == 0.0f )
	{
		trail->color[0] = trail->color[1] = trail->color[2] = trail->color[3] = 1.0f;
	}

	if( trail->entityIndex != 0 )
		SetBits( trail->flags, TRAIL3D_F_FOLLOW_ENTITY );

	trail->next = cl_trail3d_active;
	cl_trail3d_active = trail;
	return trail;
}

void GAME_EXPORT R_Trail3DAddPoint( TRAIL3D *trail, const float *origin, const float *up )
{
	vec3_t defaultUp = { 0.0f, 0.0f, 1.0f };

	if( !trail || !origin || !cl_trail3d_pool )
		return;

	Trail3D_AddPointInternal( trail, origin, up ? up : defaultUp, cl.time );
}

void GAME_EXPORT R_Trail3DAddSegment( TRAIL3D *trail, const float *base, const float *tip )
{
	if( !trail || !base || !tip || !cl_trail3d_pool ||
		!FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
		return;

	Trail3D_AddSegmentInternal( trail, base, tip, cl.time );
}

void GAME_EXPORT R_Trail3DSetEntity( TRAIL3D *trail, int entityIndex, int attachment )
{
	if( !trail || !cl_trail3d_pool )
		return;

	trail->entityIndex = entityIndex;
	trail->attachment = bound( 0, attachment, 4 );
	if( entityIndex != 0 )
		SetBits( trail->flags, TRAIL3D_F_FOLLOW_ENTITY );
	else
		ClearBits( trail->flags, TRAIL3D_F_FOLLOW_ENTITY );
	trail->emitting = 1;
	trail->count = 0;
	trail->head = 0;
}

void GAME_EXPORT R_Trail3DSetEmitting( TRAIL3D *trail, int emitting )
{
	if( !trail || !cl_trail3d_pool )
		return;

	if( emitting && !trail->emitting )
	{
		trail->count = 0;
		trail->head = 0;
	}
	trail->emitting = emitting != 0;
}

void GAME_EXPORT R_Trail3DSetWidth( TRAIL3D *trail, float width )
{
	if( trail && cl_trail3d_pool && width > 0.0f )
		trail->width = width;
}

void GAME_EXPORT R_Trail3DSetColor( TRAIL3D *trail, const float *color )
{
	if( !trail || !color || !cl_trail3d_pool )
		return;

	for( int i = 0; i < 4; i++ )
		trail->color[i] = bound( 0.0f, color[i], 1.0f );
}

void GAME_EXPORT R_Trail3DSetWidthCurve( TRAIL3D *trail, const trail3d_curve_key_t *keys, int count )
{
	if( !trail || !cl_trail3d_pool )
		return;

	trail->width_key_count = bound( 0, count, TRAIL3D_MAX_KEYS );
	if( !keys || trail->width_key_count == 0 )
	{
		trail->width_key_count = 0;
		return;
	}

	for( int i = 0; i < trail->width_key_count; i++ )
	{
		trail->width_keys[i] = keys[i];
		trail->width_keys[i].t = bound( 0.0f, keys[i].t, 1.0f );
		trail->width_keys[i].value = Q_max( 0.0f, keys[i].value );
	}

	for( int i = 0; i < trail->width_key_count - 1; i++ )
	{
		for( int j = i + 1; j < trail->width_key_count; j++ )
		{
			if( trail->width_keys[j].t < trail->width_keys[i].t )
			{
				trail3d_curve_key_t temp = trail->width_keys[i];
				trail->width_keys[i] = trail->width_keys[j];
				trail->width_keys[j] = temp;
			}
		}
	}
}

void GAME_EXPORT R_Trail3DSetColorGradient( TRAIL3D *trail, const trail3d_color_key_t *keys, int count )
{
	if( !trail || !cl_trail3d_pool )
		return;

	trail->color_key_count = bound( 0, count, TRAIL3D_MAX_KEYS );
	if( !keys || trail->color_key_count == 0 )
	{
		trail->color_key_count = 0;
		return;
	}

	for( int i = 0; i < trail->color_key_count; i++ )
	{
		trail->color_keys[i] = keys[i];
		trail->color_keys[i].t = bound( 0.0f, keys[i].t, 1.0f );
		for( int c = 0; c < 4; c++ )
			trail->color_keys[i].color[c] = bound( 0.0f, keys[i].color[c], 1.0f );
	}

	for( int i = 0; i < trail->color_key_count - 1; i++ )
	{
		for( int j = i + 1; j < trail->color_key_count; j++ )
		{
			if( trail->color_keys[j].t < trail->color_keys[i].t )
			{
				trail3d_color_key_t temp = trail->color_keys[i];
				trail->color_keys[i] = trail->color_keys[j];
				trail->color_keys[j] = temp;
			}
		}
	}
}

void GAME_EXPORT R_Trail3DClear( TRAIL3D *trail )
{
	if( !trail || !cl_trail3d_pool )
		return;

	trail->count = 0;
	trail->head = 0;
}

void GAME_EXPORT R_Trail3DDestroy( TRAIL3D *trail )
{
	if( trail && cl_trail3d_pool )
		Trail3D_Free( trail );
}

void CL_RunTrail3D( float frametime )
{
	(void)frametime;
	if( !cl_trail3d_pool )
		return;

	if( cl_trail3d_last_update != cl.time )
	{
		TRAIL3D *trail = cl_trail3d_active;
		while( trail )
		{
			TRAIL3D *next = trail->next;

			if( trail->emitting && FBitSet( trail->flags, TRAIL3D_F_FOLLOW_ENTITY ))
			{
				vec3_t origin, up;
				if( Trail3D_GetEntityTransform( trail, origin, up ))
					Trail3D_UpdateHead( trail, origin, up, cl.time );
				else
					trail->emitting = 0;
			}

			if( FBitSet( trail->flags, TRAIL3D_F_LIMIT_LENGTH ))
				Trail3D_TrimLength( trail );
			else
				Trail3D_TrimLifetime( trail, cl.time );

			if( FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
			{
				for( unsigned int i = 0; i < trail->count; i++ )
				{
					trail3d_sample_t *sample = Trail3D_GetSample( trail, i );
					float age = cl.time - sample->time;
					sample->alpha = trail->lifetime > 0.0f ?
						bound( 0.0f, 1.0f - age / trail->lifetime, 1.0f ) : 1.0f;
				}
			}

			if( !trail->emitting && trail->count == 0 )
				Trail3D_Free( trail );

			trail = next;
		}
		cl_trail3d_last_update = cl.time;
	}

	if( cl_draw_trail3d.value && ref.dllFuncs.CL_DrawTrail3D )
		ref.dllFuncs.CL_DrawTrail3D( 1, cl_trail3d_active );
}
