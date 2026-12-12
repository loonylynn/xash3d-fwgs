/*
 * gl_grass.c - BSP-surface grass generation and rendering
 *
 * The surface mapping and deterministic polygon sampling are adapted from
 * the grass systems in XashXT-FWGS and PrimeXT:
 *   XashXT-FWGS client/render/r_grass.cpp
 *   PrimeXT client/render/gl_grass.cpp
 *
 * Original source authors and GPL notices are retained here:
 * Copyright (C) 2014 Uncle Mike
 * Copyright (C) 2018-2022 SNMetamorph
 *
 * This adaptation is distributed under the GNU General Public License,
 * version 3 or (at your option) any later version.
 */

#include "gl_local.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#define GRASS_MAX_TYPES 64
#define GRASS_MAX_INSTANCES 8192
#define GRASS_DEFAULT_DENSITY 3.5f
#define GRASS_DEFAULT_MIN_SCALE 0.65f
#define GRASS_DEFAULT_MAX_SCALE 1.45f
#define GRASS_AREA_SCALE 0.0001f

typedef struct grass_type_s
{
	char surface_name[32];
	char texture_name[128];
	float density;
	float min_scale;
	float max_scale;
	uint32_t seed;
	int texture;
} grass_type_t;

typedef struct grass_instance_s
{
	vec3_t origin;
	float size;
	float angle;
	float phase;
	float light;
	int type;
} grass_instance_t;

static grass_type_t grass_types[GRASS_MAX_TYPES];
static int grass_type_count;
static grass_instance_t *grass_instances;
static int grass_instance_count;
static int grass_instance_capacity;
static model_t *grass_world;
static char grass_world_name[64];
static float grass_built_density = -1.0f;
static qboolean grass_built;
static int grass_builtin_texture;
static float grass_time;
static uint32_t grass_random_state = 0x91e10da5u;

static float Grass_Clamp( float value, float minimum, float maximum )
{
	return bound( minimum, value, maximum );
}

static uint32_t Grass_RandomU32( void )
{
	uint32_t x = grass_random_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	grass_random_state = x ? x : 0x91e10da5u;
	return grass_random_state;
}

static float Grass_Random( void )
{
	return (Grass_RandomU32() & 0x00ffffffu) * (1.0f / 16777216.0f);
}

static int Grass_CreateBuiltinTexture( void )
{
	byte pixels[64 * 64 * 4];
	memset( pixels, 0, sizeof( pixels ));

	for( int y = 0; y < 64; ++y )
	{
		float t = (float)y / 63.0f;
		float center = 0.5f + 0.18f * sinf( t * 2.4f );
		float bladeWidth = 0.025f + (1.0f - t) * 0.15f;

		for( int x = 0; x < 64; ++x )
		{
			float u = ((float)x + 0.5f) / 64.0f;
			float distance = fabsf( u - center );
			float alpha = 1.0f - bound( 0.0f, (distance - bladeWidth * 0.55f) / (bladeWidth * 0.45f), 1.0f );
			int offset = (y * 64 + x) * 4;

			pixels[offset + 0] = (byte)(24.0f + 24.0f * t);
			pixels[offset + 1] = (byte)(82.0f + 100.0f * (1.0f - t));
			pixels[offset + 2] = (byte)(18.0f + 14.0f * t);
			pixels[offset + 3] = (byte)(alpha * 255.0f + 0.5f);
		}
	}

	return GL_CreateTexture( "gfx/grass/_builtin_blade", 64, 64, pixels,
		TF_HAS_ALPHA | TF_CLAMP | TF_NOMIPMAP );
}

static void Grass_ReleaseMapData( void )
{
	free( grass_instances );
	grass_instances = NULL;
	grass_instance_count = 0;
	grass_instance_capacity = 0;
	grass_type_count = 0;
	grass_built = false;
	grass_built_density = -1.0f;
}

static void Grass_AddType( const char *surface, const char *texture, float density,
	float minScale, float maxScale, uint32_t seed )
{
	grass_type_t *type;

	if( !surface || !surface[0] || grass_type_count >= GRASS_MAX_TYPES )
		return;

	type = &grass_types[grass_type_count++];
	memset( type, 0, sizeof( *type ));
	Q_strncpy( type->surface_name, surface, sizeof( type->surface_name ));
	if( texture && texture[0] )
		Q_strncpy( type->texture_name, texture, sizeof( type->texture_name ));

	type->density = Grass_Clamp( density, 0.0f, 32.0f );
	type->min_scale = Grass_Clamp( minScale, 0.1f, 8.0f );
	type->max_scale = Grass_Clamp( maxScale, type->min_scale, 8.0f );
	type->seed = seed;

	if( texture && texture[0] && !(texture[0] == '-' && texture[1] == '\0') )
		type->texture = GL_LoadTexture( texture, NULL, 0, TF_HAS_ALPHA | TF_CLAMP );
	if( !type->texture )
	{
		if( !grass_builtin_texture )
			grass_builtin_texture = Grass_CreateBuiltinTexture();
		type->texture = grass_builtin_texture;
	}
}

static void Grass_LoadTypes( void )
{
	fs_offset_t fileSize = 0;
	byte *fileData;

	grass_type_count = 0;
	if( !gEngfuncs.fsapi || !gEngfuncs.fsapi->LoadFileMalloc )
		return;

	fileData = gEngfuncs.fsapi->LoadFileMalloc( "gfx/grass/grassinfo.txt", &fileSize, true );
	if( !fileData || fileSize <= 0 )
	{
		if( fileData )
			free( fileData );
		return;
	}

	char *cursor = (char *)fileData;
	char *end = cursor + fileSize;

	while( cursor < end )
	{
		char line[512];
		size_t length = 0;
		while( cursor < end && *cursor != '\n' && length < sizeof( line ) - 1 )
			line[length++] = *cursor++;
		if( cursor < end && *cursor == '\n' )
			cursor++;
		line[length] = '\0';

		char *comment = strchr( line, '#' );
		if( comment )
			*comment = '\0';

		char surface[32], texture[128];
		float density, minScale, maxScale;
		unsigned int seed;
		if( sscanf( line, " %31s %127s %f %f %f %u",
			surface, texture, &density, &minScale, &maxScale, &seed ) == 6 )
		{
			Grass_AddType( surface, texture, density, minScale, maxScale, seed );
		}
	}

	free( fileData );
}

static qboolean Grass_ContainsCase( const char *text, const char *needle )
{
	if( !text || !needle || !needle[0] )
		return false;

	size_t length = strlen( needle );
	for( const char *p = text; *p; ++p )
	{
		if( !strncasecmp( p, needle, length ))
			return true;
	}
	return false;
}

static int Grass_FindType( const char *surfaceName )
{
	for( int i = 0; i < grass_type_count; ++i )
	{
		if( !Q_stricmp( grass_types[i].surface_name, surfaceName ))
			return i;
	}

	// Preserve the useful zero-configuration behaviour: surfaces whose texture
	// name explicitly contains "grass" receive the built-in blade texture.
	if( surfaceName && Grass_ContainsCase( surfaceName, "grass" ) &&
		grass_type_count < GRASS_MAX_TYPES )
	{
		Grass_AddType( surfaceName, NULL, GRASS_DEFAULT_DENSITY,
			GRASS_DEFAULT_MIN_SCALE, GRASS_DEFAULT_MAX_SCALE, (uint32_t)grass_type_count + 17u );
		return grass_type_count - 1;
	}

	return -1;
}

static void Grass_AddInstance( const vec3_t origin, int typeIndex, float light )
{
	grass_instance_t *instance;
	grass_type_t *type;

	if( grass_instance_count >= GRASS_MAX_INSTANCES ||
		typeIndex < 0 || typeIndex >= grass_type_count )
		return;

	if( grass_instance_count >= grass_instance_capacity )
	{
		int newCapacity = grass_instance_capacity ? grass_instance_capacity * 2 : 256;
		if( newCapacity > GRASS_MAX_INSTANCES )
			newCapacity = GRASS_MAX_INSTANCES;
		grass_instance_t *newInstances = (grass_instance_t *)realloc( grass_instances,
			sizeof( grass_instance_t ) * newCapacity );
		if( !newInstances )
			return;
		grass_instances = newInstances;
		grass_instance_capacity = newCapacity;
	}

	type = &grass_types[typeIndex];
	instance = &grass_instances[grass_instance_count++];
	VectorCopy( origin, instance->origin );
	instance->size = (type->min_scale + Grass_Random() * (type->max_scale - type->min_scale)) * 16.0f;
	instance->angle = Grass_Random() * 3.14159265358979323846f * 2.0f;
	instance->phase = Grass_Random() * M_PI_F * 2.0f;
	instance->light = Grass_Clamp( light, 0.25f, 1.15f );
	instance->type = typeIndex;
}

static void Grass_SampleTriangle( const vec3_t a, const vec3_t b, const vec3_t c,
	int typeIndex, float area, float light, uint32_t surfaceSeed )
{
	grass_type_t *type = &grass_types[typeIndex];
	float amount = area * type->density * GRASS_AREA_SCALE * r_grass_density.value;
	int count = (int)amount;
	if( Grass_Random() < amount - (float)count )
		count++;

	if( count > 512 )
		count = 512;

	grass_random_state ^= surfaceSeed + type->seed * 0x9e3779b9u;
	for( int i = 0; i < count; ++i )
	{
		float root = sqrtf( Grass_Random() );
		float v = Grass_Random();
		float wa = 1.0f - root;
		float wb = root * (1.0f - v);
		float wc = root * v;
		vec3_t point;

		for( int axis = 0; axis < 3; ++axis )
			point[axis] = a[axis] * wa + b[axis] * wb + c[axis] * wc;

		point[2] += 0.5f;
		Grass_AddInstance( point, typeIndex, light );
		if( grass_instance_count >= GRASS_MAX_INSTANCES )
			break;
	}
}

static void Grass_BuildWorld( void )
{
	model_t *world = tr.worldmodel;

	Grass_ReleaseMapData();
	grass_world = world;
	grass_world_name[0] = '\0';
	if( world )
		Q_strncpy( grass_world_name, world->name, sizeof( grass_world_name ));
	Grass_LoadTypes();

	if( !world || !world->surfaces )
	{
		grass_built = true;
		grass_built_density = r_grass_density.value;
		return;
	}

	for( int surfaceIndex = world->firstmodelsurface;
		surfaceIndex < world->firstmodelsurface + world->nummodelsurfaces; ++surfaceIndex )
	{
		msurface_t *surface = &world->surfaces[surfaceIndex];
		mplane_t *plane = surface->plane;
		const char *surfaceName;
		int typeIndex;
		float normalZ, light = 0.75f;

		if( !plane || !surface->polys || !surface->texinfo ||
			!surface->texinfo->texture )
			continue;

		if( (surface->flags & (SURF_DRAWSKY | SURF_DRAWTURB |
			SURF_TRANSPARENT | SURF_DRAWTILED)))
			continue;

		normalZ = plane->normal[2];
		if( FBitSet( surface->flags, SURF_PLANEBACK ))
			normalZ = -normalZ;
		if( normalZ < 0.82f )
			continue;

		surfaceName = surface->texinfo->texture->name;
		typeIndex = Grass_FindType( surfaceName );
		if( typeIndex < 0 )
			continue;

		if( surface->samples )
			light = ((float)surface->samples[0].r +
				(float)surface->samples[0].g + (float)surface->samples[0].b) / (3.0f * 255.0f);

		uint32_t surfaceSeed = (uint32_t)surfaceIndex * 0x85ebca6bu + 0xc2b2ae35u;

		for( glpoly2_t *poly = surface->polys; poly; poly = poly->next )
		{
			if( poly->numverts < 3 )
				continue;

			const float *v0 = poly->verts[0];
			for( int v = 1; v < poly->numverts - 1; ++v )
			{
				const float *v1 = poly->verts[v];
				const float *v2 = poly->verts[v + 1];
				vec3_t edge1, edge2, cross;
				VectorSubtract( v1, v0, edge1 );
				VectorSubtract( v2, v0, edge2 );
				CrossProduct( edge1, edge2, cross );
				float area = VectorLength( cross ) * 0.5f;
				if( area > 0.01f )
					Grass_SampleTriangle( v0, v1, v2, typeIndex, area, light,
						surfaceSeed + (uint32_t)v * 0x27d4eb2du );
				if( grass_instance_count >= GRASS_MAX_INSTANCES )
					break;
			}
			if( grass_instance_count >= GRASS_MAX_INSTANCES )
				break;
		}
		if( grass_instance_count >= GRASS_MAX_INSTANCES )
			break;
	}

	grass_built = true;
	grass_built_density = r_grass_density.value;
	gEngfuncs.Con_DPrintf( "R_Grass: generated %d grass clumps from %d material types\n",
		grass_instance_count, grass_type_count );
}

static void Grass_DrawQuad( const vec3_t base, const vec3_t tip, const vec3_t side )
{
	vec3_t v0, v1, v2, v3;
	VectorSubtract( base, side, v0 );
	VectorAdd( base, side, v1 );
	VectorAdd( tip, side, v2 );
	VectorSubtract( tip, side, v3 );

	pglTexCoord2f( 0.0f, 0.0f ); pglVertex3fv( v0 );
	pglTexCoord2f( 1.0f, 0.0f ); pglVertex3fv( v1 );
	pglTexCoord2f( 1.0f, 1.0f ); pglVertex3fv( v2 );
	pglTexCoord2f( 0.0f, 1.0f ); pglVertex3fv( v3 );
}

void R_GrassDraw( void )
{
	float distance, distanceSquared, wind;
	qboolean anyDrawn = false;

	if( !r_grass.value || !FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) ||
		(RI.rvp.flags & (RF_DRAW_CUBEMAP | RF_DRAW_OVERVIEW | RF_ONLY_CLIENTDRAW)) ||
		!tr.worldmodel )
		return;

	if( !grass_built || grass_world != tr.worldmodel ||
		Q_strcmp( grass_world_name, tr.worldmodel->name ) ||
		fabsf( grass_built_density - r_grass_density.value ) > 0.001f )
		Grass_BuildWorld();

	if( grass_instance_count <= 0 )
		return;

	grass_time += bound( 0.0f, tr.frametime, 0.1f );
	distance = Grass_Clamp( r_grass_distance.value, 128.0f, 8192.0f );
	distanceSquared = distance * distance;
	wind = Grass_Clamp( r_grass_wind.value, 0.0f, 4.0f );

	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	pglEnable( GL_BLEND );
	pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	pglEnable( GL_ALPHA_TEST );
	pglAlphaFunc( GL_GREATER, 0.08f );
	GL_Cull( GL_NONE );

	for( int typeIndex = 0; typeIndex < grass_type_count; ++typeIndex )
	{
		if( !grass_types[typeIndex].texture )
			continue;

		GL_Bind( XASH_TEXTURE0, grass_types[typeIndex].texture );
		pglBegin( GL_QUADS );

		for( int i = 0; i < grass_instance_count; ++i )
		{
			grass_instance_t *instance = &grass_instances[i];
			vec3_t delta, tip, side;
			float fade, sway, alpha;

			if( instance->type != typeIndex )
				continue;

			VectorSubtract( instance->origin, RI.rvp.vieworigin, delta );
			float distSquared = DotProduct( delta, delta );
			if( distSquared > distanceSquared )
				continue;

			fade = 1.0f - bound( 0.0f, (sqrtf( distSquared ) - distance * 0.78f) /
				(distance * 0.22f), 1.0f );
			alpha = fade;
			if( alpha <= 0.01f )
				continue;

			sway = sinf( grass_time * 1.7f + instance->phase ) *
				instance->size * 0.13f * wind;
			VectorCopy( instance->origin, tip );
			tip[0] += sway;
			tip[1] += cosf( grass_time * 1.25f + instance->phase ) * instance->size * 0.05f * wind;
			tip[2] += instance->size;

			pglColor4f( instance->light, instance->light, instance->light, alpha );

			for( int plane = 0; plane < 2; ++plane )
			{
				float angle = instance->angle + (float)plane * (M_PI_F * 0.5f);
				float halfWidth = instance->size * 0.19f;
				side[0] = cosf( angle ) * halfWidth;
				side[1] = sinf( angle ) * halfWidth;
				side[2] = 0.0f;
				Grass_DrawQuad( instance->origin, tip, side );
			}
			anyDrawn = true;
		}
		pglEnd();
	}

	if( anyDrawn )
	{
		pglDepthMask( GL_TRUE );
		pglDisable( GL_BLEND );
		pglEnable( GL_ALPHA_TEST );
		pglAlphaFunc( GL_GREATER, DEFAULT_ALPHATEST );
		GL_Cull( GL_FRONT );
		GL_Bind( XASH_TEXTURE0, tr.defaultTexture );
	}
	else
	{
		pglDepthMask( GL_TRUE );
		pglDisable( GL_BLEND );
		pglEnable( GL_ALPHA_TEST );
		pglAlphaFunc( GL_GREATER, DEFAULT_ALPHATEST );
		GL_Cull( GL_FRONT );
		GL_Bind( XASH_TEXTURE0, tr.defaultTexture );
	}
}
