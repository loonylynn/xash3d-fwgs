/*
gl_trail3d.c - runtime Trail3D ribbon rendering
Copyright (C) 2026 Xash3D FWGS contributors

Ribbon generation follows the Godot Trail3D design, adapted to the Xash3D
Triangle API and sprite/material model. See cl_trail3d.c for upstream MIT
attribution and license notices. This file is part of Xash3D FWGS (GPL-3.0-or-later).
*/

#include "gl_local.h"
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
	const trail3d_sample_t *first = Trail3D_GetSample( trail, 0 );
	VectorCopy( first->origin, mins );
	VectorCopy( mins, maxs );
	if( FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
	{
		for( int axis = 0; axis < 3; axis++ )
		{
			mins[axis] = Q_min( mins[axis], first->tip[axis] );
			maxs[axis] = Q_max( maxs[axis], first->tip[axis] );
		}
	}

	for( unsigned int i = 1; i < trail->count; i++ )
	{
		const trail3d_sample_t *sample = Trail3D_GetSample( trail, i );
		for( int axis = 0; axis < 3; axis++ )
		{
			mins[axis] = Q_min( mins[axis], sample->origin[axis] );
			maxs[axis] = Q_max( maxs[axis], sample->origin[axis] );
			if( FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
			{
				mins[axis] = Q_min( mins[axis], sample->tip[axis] );
				maxs[axis] = Q_max( maxs[axis], sample->tip[axis] );
			}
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


static float Trail3D_SampleSegmentLength( const TRAIL3D *trail,
	const trail3d_sample_t *a, const trail3d_sample_t *b )
{
	vec3_t delta;
	if( FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
	{
		vec3_t tipDelta;
		VectorSubtract( b->origin, a->origin, delta );
		VectorSubtract( b->tip, a->tip, tipDelta );
		return Q_max( VectorLength( delta ), VectorLength( tipDelta ) );
	}

	VectorSubtract( b->origin, a->origin, delta );
	return VectorLength( delta );
}

static float Trail3D_BladeTurnDot( const TRAIL3D *trail, unsigned int index )
{
	const trail3d_sample_t *previous, *current, *next;
	float smallestDot = 1.0f;

	if( index == 0 || index + 1 >= trail->count )
		return 1.0f;

	previous = Trail3D_GetSample( trail, index - 1 );
	current = Trail3D_GetSample( trail, index );
	next = Trail3D_GetSample( trail, index + 1 );

	int validEdges = 0;
	for( int edge = 0; edge < 2; edge++ )
	{
		vec3_t incoming, outgoing;
		const vec3_t *p = edge ? &previous->tip : &previous->origin;
		const vec3_t *c = edge ? &current->tip : &current->origin;
		const vec3_t *n = edge ? &next->tip : &next->origin;

		VectorSubtract( *c, *p, incoming );
		VectorSubtract( *n, *c, outgoing );
		if( Trail3D_Normalize( incoming ) < 0.001f ||
			Trail3D_Normalize( outgoing ) < 0.001f )
			continue;

		smallestDot = Q_min( smallestDot, DotProduct( incoming, outgoing ) );
		validEdges++;
	}

	return validEdges ? smallestDot : 1.0f;
}

static qboolean Trail3D_BladeCanSmooth( const TRAIL3D *trail, unsigned int segment )
{
	if( trail->count < 3 )
		return false;
	if( segment > 0 && Trail3D_BladeTurnDot( trail, segment ) < 0.55f )
		return false;
	if( segment + 2 < trail->count &&
		Trail3D_BladeTurnDot( trail, segment + 1 ) < 0.55f )
		return false;
	return true;
}

static float Trail3D_BladeCoordinate( const trail3d_sample_t *sample, qboolean tip, int axis )
{
	return tip ? sample->tip[axis] : sample->origin[axis];
}

static void Trail3D_BladeCatmullRom( const TRAIL3D *trail, unsigned int segment,
	qboolean tip, float t, vec3_t output )
{
	const trail3d_sample_t *p0 = Trail3D_GetSample( trail, segment > 0 ? segment - 1 : segment );
	const trail3d_sample_t *p1 = Trail3D_GetSample( trail, segment );
	const trail3d_sample_t *p2 = Trail3D_GetSample( trail, segment + 1 );
	const trail3d_sample_t *p3 = Trail3D_GetSample( trail,
		segment + 2 < trail->count ? segment + 2 : segment + 1 );
	float t2 = t * t;
	float t3 = t2 * t;

	for( int axis = 0; axis < 3; axis++ )
	{
		float a = Trail3D_BladeCoordinate( p0, tip, axis );
		float b = Trail3D_BladeCoordinate( p1, tip, axis );
		float c = Trail3D_BladeCoordinate( p2, tip, axis );
		float d = Trail3D_BladeCoordinate( p3, tip, axis );
		output[axis] = 0.5f * ( 2.0f * b + ( -a + c ) * t +
			( 2.0f * a - 5.0f * b + 4.0f * c - d ) * t2 +
			( -a + 3.0f * b - 3.0f * c + d ) * t3 );
	}
}

static void Trail3D_EmitBladeSection( const TRAIL3D *trail,
	const vec3_t base, const vec3_t tip, float ratio, float alpha )
{
	float color[4];
	Trail3D_SampleColor( trail, ratio, color );
	color[3] = bound( 0.0f, color[3] * alpha, 1.0f );

	// Procedural material: white texture plus generated per-vertex fade.
	TriColor4f( color[0], color[1], color[2], color[3] );
	TriVertex3fv( base );
	TriColor4f( color[0], color[1], color[2], color[3] );
	TriVertex3fv( tip );
}
static float Trail3D_BladeEndpointFade( float distanceFromOldest,
	float totalLength, float fadeLength )
{
	float fromOldest = bound( 0.0f, distanceFromOldest / fadeLength, 1.0f );
	float fromNewest = bound( 0.0f,
		( totalLength - distanceFromOldest ) / fadeLength, 1.0f );

	// Smoothstep removes the visible flat cross-section at either end.
	fromOldest = fromOldest * fromOldest * ( 3.0f - 2.0f * fromOldest );
	fromNewest = fromNewest * fromNewest * ( 3.0f - 2.0f * fromNewest );
	return Q_min( fromOldest, fromNewest );
}

static void Trail3D_DrawBladeVertices( TRAIL3D *trail, float totalLength )
{
	float distanceFromOldest = 0.0f;
	float endpointFadeLength = Q_max( 0.001f, Q_min( totalLength * 0.075f, 5.0f ) );

	for( unsigned int i = 0; i < trail->count; i++ )
	{
		const trail3d_sample_t *sample = Trail3D_GetSample( trail, i );
		float ratio = bound( 0.0f, 1.0f - distanceFromOldest / totalLength, 1.0f );
		float endpointFade = Trail3D_BladeEndpointFade(
			distanceFromOldest, totalLength, endpointFadeLength );
		Trail3D_EmitBladeSection( trail, sample->origin, sample->tip,
			ratio, sample->alpha * endpointFade );

		if( i + 1 >= trail->count )
			continue;

		const trail3d_sample_t *next = Trail3D_GetSample( trail, i + 1 );
		float segmentLength = Trail3D_SampleSegmentLength( trail, sample, next );

		qboolean smooth = Trail3D_BladeCanSmooth( trail, i );
		for( int subdivision = 1; subdivision <= 3; subdivision++ )
		{
			float t = (float)subdivision / 4.0f;
			float interpolatedRatio = bound( 0.0f,
				1.0f - ( distanceFromOldest + segmentLength * t ) / totalLength, 1.0f );
			float interpolatedAlpha = sample->alpha +
				( next->alpha - sample->alpha ) * t;
			float sectionDistance = distanceFromOldest + segmentLength * t;
			float endpointFade = Trail3D_BladeEndpointFade(
				sectionDistance, totalLength, endpointFadeLength );
			vec3_t base, tip;

			if( smooth )
			{
				Trail3D_BladeCatmullRom( trail, i, false, t, base );
				Trail3D_BladeCatmullRom( trail, i, true, t, tip );
			}
			else
			{
				// Keep sharp turns and two-sample ribbons visible without
				// allowing a spline to overshoot the captured blade path.
				for( int axis = 0; axis < 3; axis++ )
				{
					base[axis] = sample->origin[axis] +
						( next->origin[axis] - sample->origin[axis] ) * t;
					tip[axis] = sample->tip[axis] +
						( next->tip[axis] - sample->tip[axis] ) * t;
				}
			}

			Trail3D_EmitBladeSection( trail, base, tip,
				interpolatedRatio, interpolatedAlpha * endpointFade );
		}

		distanceFromOldest += segmentLength;
	}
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
		totalLength += Trail3D_SampleSegmentLength( trail,
			Trail3D_GetSample( trail, i - 1 ), Trail3D_GetSample( trail, i ));
	}
	if( totalLength < 0.001f )
		return;

	Trail3D_ComputeBounds( trail, mins, maxs );
	if( R_CullBox( mins, maxs ))
		return;

	if( FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
	{
		// Blade sweeps are generated from vertex positions and vertex alpha;
		// use the renderer's built-in white texture instead of a sprite.
		if( !tr.whiteTexture )
			return;
		GL_Bind( XASH_TEXTURE0, tr.whiteTexture );
	}
	else
	{
		model = trail->modelIndex > 0 ? CL_ModelHandle( trail->modelIndex ) : NULL;
		if( !model || model->type != mod_sprite )
			return;
		int frame = model->numframes > 0 ? trail->frame % model->numframes : 0;
		if( !TriSpriteTexture( model, frame ))
			return;
	}

	TriRenderMode( FBitSet( trail->flags, TRAIL3D_F_ADDITIVE ) ? kRenderTransAdd : kRenderTransTexture );
	TriCullFace( TRI_NONE );
	TriBegin( TRI_TRIANGLE_STRIP );

	if( FBitSet( trail->flags, TRAIL3D_F_BLADE_SWEEP ))
	{
		Trail3D_DrawBladeVertices( trail, totalLength );
	}
	else for( unsigned int i = 0; i < trail->count; i++ )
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
			u = ( FBitSet( trail->flags, TRAIL3D_F_PIN_UV ) ? sample->uv_distance : distanceFromOldest ) * trail->tiling_multiplier;
		}
		else
		{
			u = distanceFromOldest * trail->tiling_multiplier;
		}

		Trail3D_SampleColor( trail, ratio, color );
		VectorMA( sample->origin, halfWidth, side, left );
		VectorMA( sample->origin, -halfWidth, side, right );

		TriColor4f( color[0], color[1], color[2], color[3] );
		TriTexCoord2f( 0.0f, u );
		TriVertex3fv( left );
		TriColor4f( color[0], color[1], color[2], color[3] );
		TriTexCoord2f( 1.0f, u );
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
