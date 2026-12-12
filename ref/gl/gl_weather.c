/*
 * gl_weather.c - camera-relative rain and snow rendering
 *
 * Weather particle behaviour adapted from XashXT-FWGS r_weather.cpp and
 * PrimeXT client/render/r_weather.cpp.
 *
 * Original weather work:
 *   Copyright (C) 2004 BUzer
 *   Copyright (C) 2011 Uncle Mike
 *
 * This adaptation is distributed under the GNU General Public License,
 * version 3 or (at your option) any later version.
 */

#include "gl_local.h"

#include <math.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#ifndef PM_STUDIO_IGNORE
#define PM_STUDIO_IGNORE 0x00000001
#endif

#define WEATHER_MAX_PARTICLES 4096
#define WEATHER_DEFAULT_HEIGHT 1024.0f
#define WEATHER_MIN_DISTANCE 128.0f
#define WEATHER_MAX_DISTANCE 8192.0f
#define WEATHER_MIN_HEIGHT 128.0f
#define WEATHER_MAX_HEIGHT 8192.0f
#define WEATHER_RAIN_SPEED 900.0f
#define WEATHER_SNOW_SPEED 190.0f

typedef struct weather_particle_s
{
	vec3_t origin;
	float end_z;
	float phase;
	float size;
	float drift_x;
	float drift_y;
	qboolean active;
} weather_particle_t;

static weather_particle_t weather_particles[WEATHER_MAX_PARTICLES];
static int weather_particle_count;
static int weather_active_count;
static int weather_mode = -1;
static model_t *weather_world;
static char weather_world_name[64];
static int weather_rain_texture;
static int weather_snow_texture;
static float weather_emission;
static float weather_clock;
static uint32_t weather_random_state = 0x6d2b79f5u;

static float Weather_Clamp( float value, float minimum, float maximum )
{
	return bound( minimum, value, maximum );
}

static uint32_t Weather_RandomU32( void )
{
	uint32_t x = weather_random_state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	weather_random_state = x ? x : 0x6d2b79f5u;
	return weather_random_state;
}

static float Weather_Random( void )
{
	return (Weather_RandomU32() & 0x00ffffffu) * (1.0f / 16777216.0f);
}

static int Weather_CreateParticleTexture( qboolean snow )
{
	byte pixels[32 * 32 * 4];

	memset( pixels, 0, sizeof( pixels ));

	for( int y = 0; y < 32; ++y )
	{
		for( int x = 0; x < 32; ++x )
		{
			float nx = ((float)x + 0.5f) / 16.0f - 1.0f;
			float ny = ((float)y + 0.5f) / 16.0f - 1.0f;
			float alpha;

			if( snow )
			{
				float radius = sqrtf( nx * nx + ny * ny );
				alpha = 1.0f - bound( 0.0f, (radius - 0.45f) / 0.55f, 1.0f );
				alpha *= alpha;
			}
			else
			{
				float width = fabsf( nx );
				float verticalFade = 1.0f - fabsf( ny ) * 0.35f;
				alpha = (1.0f - bound( 0.0f, (width - 0.08f) / 0.30f, 1.0f )) * verticalFade;
				alpha *= 1.0f - bound( 0.0f, (fabsf( ny ) - 0.78f) / 0.22f, 1.0f );
			}

			int offset = (y * 32 + x) * 4;
			pixels[offset + 0] = 224;
			pixels[offset + 1] = 238;
			pixels[offset + 2] = 255;
			pixels[offset + 3] = (byte)(bound( 0.0f, alpha, 1.0f ) * 255.0f + 0.5f);
		}
	}

	return GL_CreateTexture(
		snow ? "*weather_snow" : "*weather_rain",
		32, 32, pixels, TF_HAS_ALPHA | TF_CLAMP | TF_NOMIPMAP );
}

static void Weather_EnsureTextures( void )
{
	if( !weather_rain_texture )
		weather_rain_texture = Weather_CreateParticleTexture( false );
	if( !weather_snow_texture )
		weather_snow_texture = Weather_CreateParticleTexture( true );
}

void R_WeatherReset( void )
{
	memset( weather_particles, 0, sizeof( weather_particles ));
	weather_particle_count = 0;
	weather_active_count = 0;
	weather_emission = 0.0f;
	weather_mode = -1;
	weather_clock = 0.0f;
	weather_random_state = 0x6d2b79f5u;
}

static void Weather_Spawn( weather_particle_t *particle, qboolean snow )
{
	const float distance = Weather_Clamp( r_weather_distance.value, WEATHER_MIN_DISTANCE, WEATHER_MAX_DISTANCE );
	const float height = Weather_Clamp( r_weather_height.value, WEATHER_MIN_HEIGHT, WEATHER_MAX_HEIGHT );
	const float angle = Weather_Random() * 3.14159265358979323846f * 2.0f;
	const float radius = sqrtf( Weather_Random() ) * distance * 0.5f;
	vec3_t start, end;
	float worldFloor = RI.rvp.vieworigin[2] - height - distance;

	start[0] = RI.rvp.vieworigin[0] + cosf( angle ) * radius;
	start[1] = RI.rvp.vieworigin[1] + sinf( angle ) * radius;
	start[2] = RI.rvp.vieworigin[2] + height * (0.25f + Weather_Random() * 0.75f);

	VectorCopy( start, end );
	if( tr.worldmodel )
		end[2] = tr.worldmodel->mins[2] - 128.0f;
	else
		end[2] = start[2] - height - distance;

	particle->end_z = worldFloor;
	if( gEngfuncs.CL_TraceLine )
	{
		struct pmtrace_s trace = gEngfuncs.CL_TraceLine( start, end, PM_STUDIO_IGNORE );
		if( !trace.startsolid && !trace.allsolid && trace.fraction < 1.0f )
		{
			particle->end_z = trace.endpos[2];
			if( gEngfuncs.CL_GetWaterEntity &&
				gEngfuncs.CL_GetWaterEntity( trace.endpos ))
			{
				// Retain the water surface as the particle's terminal height.
				particle->end_z = trace.endpos[2];
			}
		}
	}

	VectorCopy( start, particle->origin );
	particle->phase = Weather_Random() * M_PI_F * 2.0f;
	particle->size = snow ? (2.5f + Weather_Random() * 3.0f) : (0.6f + Weather_Random() * 0.5f);
	particle->drift_x = (Weather_Random() * 2.0f - 1.0f) * r_weather_random_x.value;
	particle->drift_y = (Weather_Random() * 2.0f - 1.0f) * r_weather_random_y.value;
	particle->active = true;
}

static void Weather_Update( void )
{
	int mode = (int)r_weather.value;
	float dt = bound( 0.0f, tr.frametime, 0.1f );
	float density, height, speed;
	int desired;

	if( tr.worldmodel && (weather_world != tr.worldmodel ||
		Q_strcmp( weather_world_name, tr.worldmodel->name )))
	{
		R_WeatherReset();
		weather_world = tr.worldmodel;
		Q_strncpy( weather_world_name, tr.worldmodel->name, sizeof( weather_world_name ));
	}

	if( mode < 1 || mode > 2 )
	{
		if( weather_mode != 0 )
			R_WeatherReset();
		weather_mode = 0;
		return;
	}

	if( weather_mode != mode )
	{
		R_WeatherReset();
		weather_mode = mode;
	}

	if( dt <= 0.0f )
		return;

	weather_clock += dt;
	height = Weather_Clamp( r_weather_height.value, WEATHER_MIN_HEIGHT, WEATHER_MAX_HEIGHT );
	density = Weather_Clamp( r_weather_density.value, 0.0f, 5000.0f );
	speed = (mode == 2) ? WEATHER_SNOW_SPEED : WEATHER_RAIN_SPEED;
	desired = (int)( density * height / speed );
	desired = bound( 0, desired, WEATHER_MAX_PARTICLES );

	for( int i = 0; i < weather_particle_count; ++i )
	{
		weather_particle_t *particle = &weather_particles[i];
		if( !particle->active )
			continue;

		particle->origin[0] += (r_weather_wind_x.value + particle->drift_x) * dt;
		particle->origin[1] += (r_weather_wind_y.value + particle->drift_y) * dt;
		if( mode == 2 )
		{
			particle->origin[0] += sinf( weather_clock * 1.7f + particle->phase ) * 7.0f * dt;
			particle->origin[1] += cosf( weather_clock * 1.3f + particle->phase ) * 5.0f * dt;
		}
		particle->origin[2] -= speed * dt;

		if( particle->origin[2] <= particle->end_z + 1.0f )
		{
			particle->active = false;
			if( weather_active_count > 0 )
				weather_active_count--;
		}
	}

	weather_emission += density * dt;
	int spawnCount = (int)weather_emission;
	spawnCount = bound( 0, spawnCount, 96 );
	weather_emission -= (float)spawnCount;

	while( spawnCount-- > 0 && weather_active_count < desired &&
		weather_particle_count < WEATHER_MAX_PARTICLES )
	{
		int index = weather_particle_count++;
		Weather_Spawn( &weather_particles[index], mode == 2 );
		weather_active_count++;
	}

	// Reuse dead slots before growing the particle pool.
	for( int i = 0; i < weather_particle_count && weather_active_count < desired; ++i )
	{
		if( !weather_particles[i].active )
		{
			Weather_Spawn( &weather_particles[i], mode == 2 );
			weather_active_count++;
			weather_emission = 0.0f;
		}
	}
}

static void Weather_DrawParticle( const weather_particle_t *particle, qboolean snow )
{
	vec3_t side, up, p0, p1, p2, p3;
	float halfWidth = snow ? particle->size : particle->size * 0.35f;
	float halfHeight = snow ? particle->size : 5.0f + particle->size * 3.0f;

	VectorScale( RI.vright, halfWidth, side );
	VectorScale( RI.vup, halfHeight, up );

	if( !snow )
	{
		// Rain streaks lean slightly with the local wind.
		up[0] += r_weather_wind_x.value * 0.01f;
		up[1] += r_weather_wind_y.value * 0.01f;
	}

	VectorSubtract( particle->origin, side, p0 );
	VectorAdd( p0, up, p0 );
	VectorAdd( particle->origin, side, p1 );
	VectorAdd( p1, up, p1 );
	VectorAdd( particle->origin, side, p2 );
	VectorSubtract( p2, up, p2 );
	VectorSubtract( particle->origin, side, p3 );
	VectorSubtract( p3, up, p3 );

	pglTexCoord2f( 0.0f, 1.0f ); pglVertex3fv( p0 );
	pglTexCoord2f( 1.0f, 1.0f ); pglVertex3fv( p1 );
	pglTexCoord2f( 1.0f, 0.0f ); pglVertex3fv( p2 );
	pglTexCoord2f( 0.0f, 0.0f ); pglVertex3fv( p3 );
}

void R_WeatherDraw( void )
{
	qboolean snow;
	float maxDistance, maxDistanceSquared;

	if( !FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) ||
		(RI.rvp.flags & (RF_DRAW_CUBEMAP | RF_DRAW_OVERVIEW | RF_ONLY_CLIENTDRAW)))
		return;

	Weather_Update();
	if( weather_mode == 0 || weather_active_count <= 0 )
		return;

	Weather_EnsureTextures();
	snow = weather_mode == 2;
	maxDistance = Weather_Clamp( r_weather_distance.value, WEATHER_MIN_DISTANCE, WEATHER_MAX_DISTANCE );
	maxDistanceSquared = maxDistance * maxDistance;

	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	pglEnable( GL_BLEND );
	pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	pglEnable( GL_ALPHA_TEST );
	pglAlphaFunc( GL_GREATER, 0.02f );
	GL_Cull( GL_NONE );
	GL_Bind( XASH_TEXTURE0, snow ? weather_snow_texture : weather_rain_texture );
	pglColor4f( 0.88f, 0.94f, 1.0f, snow ? 0.70f : 0.52f );
	pglBegin( GL_QUADS );

	for( int i = 0; i < weather_particle_count; ++i )
	{
		const weather_particle_t *particle = &weather_particles[i];
		vec3_t delta;
		if( !particle->active )
			continue;
		VectorSubtract( particle->origin, RI.rvp.vieworigin, delta );
		if( DotProduct( delta, delta ) > maxDistanceSquared )
			continue;
		Weather_DrawParticle( particle, snow );
	}
	pglEnd();

	pglDepthMask( GL_TRUE );
	pglDisable( GL_BLEND );
	pglEnable( GL_ALPHA_TEST );
	pglAlphaFunc( GL_GREATER, DEFAULT_ALPHATEST );
	GL_Cull( GL_FRONT );
	GL_Bind( XASH_TEXTURE0, tr.defaultTexture );
}
