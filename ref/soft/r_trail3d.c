/*
r_trail3d.c - runtime Trail3D ribbon rendering for the software renderer
Copyright (C) 2026 Xash3D FWGS contributors

Ribbon generation follows the Godot Trail3D design, adapted to the Xash3D
Triangle API and sprite/material model. See engine/client/cl_trail3d.c for
upstream MIT attribution and license notices. This file is part of Xash3D
FWGS (GPL-3.0-or-later).
*/

#include "r_local.h"
#include "entity_types.h"

static unsigned int Trail3D_OldestIndex( const TRAIL3D *trail )
{
	return ( trail->head + TRAIL3D_MAX_POINTS - trail->count + 1 ) % TRAIL3D_MAX_POINTS;
}

static const trail3d_sample_t *Trail3D_GetSample( const TRAIL3D *trail, unsigned int chronologicalIndex )
{
	unsigned int index = ( Trail3D_OldestIndex( trail ) + chronologicalIndex ) % TRAIL3D_MAX_POINTS;
	return &trail->points[index];
}

static float Trail3D_SampleWidth( const TRAIL3D *trail, float t )
{
	if( trail->width_key_count <= 0 )
		return 1.0f;
	if( trail->width_key_count == 1 || t <= trail->width_keys[0].t )
		return trail->width_keys[0].value;

	for( int i = 1; i < trail->width_key_count; i++ )
	{
		const trail3d_curve_key_t *a = &trail->width_keys[i - 1];
		const trail3d_curve_key_t *b = &trail->width_keys[i];
		if( t <= b->t )
		{
			float f = ( t - a->t ) / Q_max( b->t - a->t, 0.0001f );
			return a->value + ( b->value - a->value ) * f;
		}
	}
	return trail->width_keys[trail->width_key_count - 1].value;
}

static void Trail3D_SampleColor( const TRAIL3D *trail, float t, float out[4] )
{
	if( trail->color_key_count <= 0 )
	{
		for( int i = 0; i < 4; i++ )
			out[i] = trail->color[i];
		return;
	}

	const trail3d_color_key_t *a = &trail->color_keys[0];
	const trail3d_color_key_t *b = a;

	if( trail->color_key_count > 1 && t > a->t )
	{
		for( int i = 1; i < trail->color_key_count; i++ )
		{
			b = &trail->color_keys[i];
			if( t <= b->t )
				break;
			a = b;
		}
	}

	float f = ( b->t > a->t ) ? bound( 0.0f, ( t - a->t ) / ( b->t - a->t ), 1.0f ) : 0.0f;
	for( int i = 0; i < 4; i++ )
		out[i] = trail->color[i] * ( a->color[i] + ( b->color[i] - a->color[i] ) * f );
}

static void Trail3D_ComputeBounds( const TRAIL3D *trail, vec3_t mins, vec3_t maxs )
{
	VectorCopy( Trail3D_GetSample( trail, 0 )->origin, mins );
	VectorCopy( mins, maxs );

	for( unsigned int i = 1; i < trail->count; i++ )
	{
		const trail3d_sample_t *sample = Trail3D_GetSample( trail, i );
		for( int axis = 0; axis < 3; axis++ )
		{
			mins[axis] = Q_min( mins[axis], sample->origin[axis] );
			maxs[axis] = Q_max( maxs[axis], sample->origin[axis] );
		}
	}

	float maxWidthScale = 1.0f;
	for( int i = 0; i < trail->width_key_count; i++ )
		maxWidthScale = Q_max( maxWidthScale, trail->width_keys[i].value );
	float padding = trail->width * maxWidthScale;
	for( int axis = 0; axis < 3; axis++ )
	{
		mins[axis] -= padding;
		maxs[axis] += padding;
	}
}

static float Trail3D_Normalize( vec3_t vector )
{
	float length = VectorLength( vector );

	if( length > 0.000001f )
		VectorScale( vector, 1.0f / length, vector );
	else
		VectorClear( vector );

	return length;
}

static void Trail3D_DrawOne( TRAIL3D *trail )
{
	model_t *model;
	vec3_t mins, maxs;
	float totalLength = 0.0f;
	float distanceFromOldest = 0.0f;
	vec3_t previousSide = { 0.0f, 0.0f, 0.0f };

	if( trail->count < 2 || trail->width <= 0.0f )
		return;

	for( unsigned int i = 1; i < trail->count; i++ )
	{
		vec3_t delta;
		VectorSubtract( Trail3D_GetSample( trail, i )->origin, Trail3D_GetSample( trail, i - 1 )->origin, delta );
		totalLength += VectorLength( delta );
	}
	if( totalLength < 0.001f )
		return;

	Trail3D_ComputeBounds( trail, mins, maxs );
	if( R_CullBox( mins, maxs ))
		return;

	model = trail->modelIndex > 0 ? CL_ModelHandle( trail->modelIndex ) : NULL;
	if( !model || model->type != mod_sprite )
		return;
	int frame = model->numframes > 0 ? trail->frame % model->numframes : 0;
	if( !TriSpriteTexture( model, frame ))
		return;

	TriRenderMode( FBitSet( trail->flags, TRAIL3D_F_ADDITIVE ) ? kRenderTransAdd : kRenderTransTexture );
	TriCullFace( TRI_NONE );
	TriBegin( TRI_TRIANGLE_STRIP );

	for( unsigned int i = 0; i < trail->count; i++ )
	{
		const trail3d_sample_t *sample = Trail3D_GetSample( trail, i );
		vec3_t tangent, side, viewDirection, left, right;
		float ratio = bound( 0.0f, 1.0f - distanceFromOldest / totalLength, 1.0f );
		float halfWidth = trail->width * 0.5f * Trail3D_SampleWidth( trail, ratio );
		float color[4];
		float u;

		if( i == 0 )
			VectorSubtract( Trail3D_GetSample( trail, 1 )->origin, sample->origin, tangent );
		else if( i == trail->count - 1 )
			VectorSubtract( sample->origin, Trail3D_GetSample( trail, i - 1 )->origin, tangent );
		else
			VectorSubtract( Trail3D_GetSample( trail, i + 1 )->origin, Trail3D_GetSample( trail, i - 1 )->origin, tangent );

		if( Trail3D_Normalize( tangent  ) < 0.001f )
		{
			if( i > 0 )
				VectorCopy( previousSide, side );
			else
				VectorCopy( RI.vright, side );
		}
		else if( FBitSet( trail->flags, TRAIL3D_F_LOCAL ))
		{
			CrossProduct( sample->up, tangent, side );
			if( Trail3D_Normalize( side  ) < 0.001f )
				VectorCopy( RI.vright, side );
		}
		else
		{
			VectorSubtract( RI.rvp.vieworigin, sample->origin, viewDirection );
			CrossProduct( tangent, viewDirection, side );
			if( Trail3D_Normalize( side  ) < 0.001f )
			{
				CrossProduct( tangent, RI.vup, side );
				if( Trail3D_Normalize( side  ) < 0.001f )
					VectorCopy( RI.vright, side );
			}
		}

		if( i > 0 && DotProduct( side, previousSide ) < 0.0f )
			VectorScale( side, -1.0f, side );
		VectorCopy( side, previousSide );

		if( FBitSet( trail->flags, TRAIL3D_F_TILE ))
		{
			float distanceFromHead = totalLength - distanceFromOldest;
			u = ( FBitSet( trail->flags, TRAIL3D_F_PIN_UV ) ? sample->uv_distance : distanceFromHead ) * trail->tiling_multiplier;
		}
		else
		{
			u = distanceFromOldest * trail->tiling_multiplier;
		}

		Trail3D_SampleColor( trail, ratio, color );
		VectorMA( sample->origin, halfWidth, side, left );
		VectorMA( sample->origin, -halfWidth, side, right );

		TriColor4f( color[0], color[1], color[2], color[3] );
		TriTexCoord2f( u, 0.0f );
		TriVertex3fv( left );
		TriColor4f( color[0], color[1], color[2], color[3] );
		TriTexCoord2f( u, 1.0f );
		TriVertex3fv( right );

		if( i + 1 < trail->count )
		{
			vec3_t delta;
			VectorSubtract( Trail3D_GetSample( trail, i + 1 )->origin, sample->origin, delta );
			distanceFromOldest += VectorLength( delta );
		}
	}

	TriEnd();
	TriCullFace( TRI_FRONT );
	TriRenderMode( kRenderNormal );
}

void CL_DrawTrail3D( int fTrans, TRAIL3D *active_trails )
{
	if( !fTrans || !active_trails )
		return;

	for( TRAIL3D *trail = active_trails; trail; trail = trail->next )
		Trail3D_DrawOne( trail );
}
