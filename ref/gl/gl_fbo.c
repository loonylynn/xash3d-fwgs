/*
gl_fbo.c - offscreen render targets
Copyright (C) 2026 Alibek Omarov

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include <stdint.h>
#include <stdlib.h>

#include "gl_local.h"
#if !XASH_GL_STATIC
#include "gl2_shim/gl2_shim.h"
#endif

#if !XASH_GLES || !XASH_GL_STATIC

static GLuint s_temporalProgram;
static GLint s_temporalLocCurrent = -1;
static GLint s_temporalLocHistory = -1;
static GLint s_temporalLocCurrentDepth = -1;
static GLint s_temporalLocPreviousDepth = -1;
static GLint s_temporalLocInverseCurrent = -1;
static GLint s_temporalLocPreviousVP = -1;
static GLint s_temporalLocStrength = -1;
static GLint s_temporalLocCurrentVM = -1;
static GLint s_temporalLocPreviousVM = -1;
static GLint s_temporalLocDepthNear = -1;
static GLint s_temporalLocDepthFar = -1;
static GLint s_temporalLocDepthTolerance = -1;

#define TEMPORAL_VIEWMODEL_STENCIL_BIT 0x01u

static qboolean s_filmGrainSourceFailed;
static qboolean s_postfxBloomPrepared;
static float s_postfxBloomIntensity;
static qboolean s_postfxScratchValid;

typedef struct
{
	GLint framebuffer;
	GLint viewport[4];
	GLint scissorBox[4];
	GLint drawBuffer;
	GLint readBuffer;
	GLint depthFunc;
	GLint cullFace;
	GLint activeTMU;
	GLboolean depthWrite;
	GLboolean colorWrite[4];
	GLboolean depthTest;
	GLboolean blend;
	GLboolean alphaTest;
	GLboolean fog;
	GLboolean scissor;
	GLboolean stencil;
	GLboolean cull;
	GLboolean polygonOffset;
	qboolean active;
} gl_shadowmap_saved_state_t;

static GLuint s_shadowMapFBO;
static GLuint s_shadowMapTexture;
static int s_shadowMapSize;
static gl_shadowmap_saved_state_t s_shadowMapSaved;

static void GL_RestoreCapability( GLenum capability, GLboolean enabled )
{
	if( enabled ) pglEnable( capability );
	else pglDisable( capability );
}


#if XASH_GL_STATIC
static qboolean s_bloomProgramFailed;
static GLuint s_bloomProgram;
static GLint s_bloomLocScene = -1;
static GLint s_bloomLocThreshold = -1;
static GLint s_bloomLocExtract = -1;
static GLint s_bloomLocOffset = -1;
#endif

#if XASH_GL_STATIC
static qboolean s_filmGrainFailed;
static GLuint s_filmGrainProgram;
static GLint s_filmGrainLocStrength = -1;
static GLint s_filmGrainLocSoftness = -1;
static GLint s_filmGrainLocFrame = -1;
static GLint s_filmGrainLocScene = -1;
#endif

static void GL_FreeTemporalProgram( void );
static void GL_FreeHDRResources( void );
#if !XASH_GL_STATIC
static qboolean GL_EnsureHDRResources( int width, int height );
static qboolean GL_RenderHDRToScreen( void );
#endif
static void GL_FreeTemporalResources( void );
static void GL_FreeClassicDOFResources( void );
static void GL_FreeFilmGrainResources( void );
static void GL_FreeBloomResources( void );
static qboolean GL_EnsureBloomResources( int width, int height );
#if XASH_GL_STATIC
static void GL_FreeBloomProgram( void );
#endif
static qboolean GL_EnsureClassicDOFSource( int width, int height );
static qboolean GL_EnsureFilmGrainSource( int width, int height );
static void GL_TemporalDebugDrainErrors( const char *stage, unsigned int stageBit );
static void GL_DrawTargetQuad( const gl_rendertarget_t *rt, int x, int y, int width, int height, GLint filter, float alpha );
static void GL_DrawBloomComposite( const gl_rendertarget_t *source, int width, int height, float intensity );
static qboolean GL_PostFXCombineAvailable( void );
static qboolean GL_PostFXFilmGrainEnabled( void );
static void GL_CommitPostFXScratchToScreen( void );
#if !XASH_GL_STATIC
static qboolean GL_ApplyCombinedPostFX( float strength );
#endif

static void GL_FreeRenderTarget( gl_rendertarget_t *target )
{
	if( target->fbo )
		pglDeleteFramebuffers( 1, &target->fbo );

	if( target->color )
		pglDeleteRenderbuffers( 1, &target->color );

	if( target->depth )
		pglDeleteRenderbuffers( 1, &target->depth );

	if( target->texnum )
		GL_FreeTexture( target->texnum );

	memset( target, 0, sizeof( *target ));
}


static void GL_FreeTemporalResources( void )
{
	// The viewmodel mask FBO borrows the scene depth/stencil renderbuffer.
	// Free it before the scene target that owns that renderbuffer.
	GL_FreeRenderTarget( &tr.targets.viewmodel_mask );
	GL_FreeRenderTarget( &tr.targets.viewmodel_mask_history );
	GL_FreeRenderTarget( &tr.targets.history );
	GL_FreeRenderTarget( &tr.targets.feedback_source );

	if( tr.targets.depth_current )
		pglDeleteTextures( 1, &tr.targets.depth_current );

	if( tr.targets.depth_history )
		pglDeleteTextures( 1, &tr.targets.depth_history );

	tr.targets.depth_current = 0;
	tr.targets.depth_history = 0;
	tr.targets.depth_width = 0;
	tr.targets.depth_height = 0;
	tr.targets.temporal_depth_valid = false;

	tr.targets.history_valid = false;
	tr.targets.history_failed = false;
	tr.targets.previous_view_projection_valid = false;

	GL_FreeTemporalProgram();
}


static void GL_FreeClassicDOFResources( void )
{
	GL_FreeRenderTarget( &tr.targets.classic_dof_source );
	GL_FreeRenderTarget( &tr.targets.classic_dof_half );
	tr.targets.classic_dof_failed = false;
}


static GLuint GL_CreateRenderbuffer( GLenum format, int width, int height, int samples )
{
	GLuint rb;

	pglGenRenderbuffers( 1, &rb );
	pglBindRenderbuffer( GL_RENDERBUFFER, rb );

	if( samples )
		pglRenderbufferStorageMultisample( GL_RENDERBUFFER, samples, format, width, height );
	else
		pglRenderbufferStorage( GL_RENDERBUFFER, format, width, height );

	return rb;
}

static qboolean GL_CreateRenderTarget( gl_rendertarget_t *rt, const char *name, int width, int height, int samples, rt_flags_t flags )
{
	if( unlikely( samples && FBitSet( flags, RT_COLOR_TEXTURE )))
	{
		// MSAA doesn't need texture, so it's unused path
		gEngfuncs.Con_Printf( S_ERROR "%s: multisampled color textures are not supported yet (%s)\n", __func__, name );
		return false;
	}

	pglGenFramebuffers( 1, &rt->fbo );
	pglBindFramebuffer( GL_FRAMEBUFFER, rt->fbo );

	if( !FBitSet( flags, RT_COLOR_TEXTURE ))
	{
		GLenum colorFormat = FBitSet( flags, RT_FLOAT_COLOR ) ? GL_RGBA16F_ARB : GL_RGBA8;
		rt->color = GL_CreateRenderbuffer( colorFormat, width, height, samples );
		pglFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rt->color );
	}
	else
	{
		int textureFlags = TF_NOMIPMAP|TF_CLAMP|TF_HAS_ALPHA;
		if( FBitSet( flags, RT_FLOAT_COLOR ))
			SetBits( textureFlags, TF_ARB_16BIT|TF_ARB_FLOAT );
		rt->texnum = GL_CreateTexture( name, width, height, NULL, textureFlags );
		if( !rt->texnum )
		{
			gEngfuncs.Con_Printf( S_ERROR "%s: can't create %dx%d color texture for %s\n", __func__, width, height, name );
			pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
			GL_FreeRenderTarget( rt );
			return false;
		}

		gl_texture_t *tex = R_GetTexture( rt->texnum );

		if( tex->width != width || tex->height != height )
		{
			gEngfuncs.Con_Printf( S_ERROR "%s: for %s got %dx%d texture, expected %dx%d\n", __func__, name, tex->width, tex->height, width, height );
			pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
			GL_FreeRenderTarget( rt );
			return false;
		}

		pglFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex->texnum, 0 );
	}

	if( FBitSet( flags, RT_DEPTH ))
	{
		rt->depth = GL_CreateRenderbuffer( GL_DEPTH24_STENCIL8, width, height, samples );
		pglFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rt->depth );
		if( glState.stencilEnabled )
			pglFramebufferRenderbuffer( GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rt->depth );
	}

	GLenum status = pglCheckFramebufferStatus( GL_FRAMEBUFFER );

	pglBindRenderbuffer( GL_RENDERBUFFER, 0 );
	pglBindFramebuffer( GL_FRAMEBUFFER, 0 );

	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		gEngfuncs.Con_Printf( S_ERROR "%s: %s is incomplete (0x%x)\n", __func__, name, status );
		GL_FreeRenderTarget( rt );
		return false;
	}

	rt->width = width;
	rt->height = height;
	rt->samples = samples;

	return true;
}


static void GL_HDRClearExposure( const gl_rendertarget_t *target )
{
	GLint oldFramebuffer = 0;
	GLint oldViewport[4];
	GLfloat oldClearColor[4];
	GLboolean oldColorMask[4];
	GLboolean oldScissor = pglIsEnabled( GL_SCISSOR_TEST );

	pglGetIntegerv( GL_FRAMEBUFFER_BINDING, &oldFramebuffer );
	pglGetIntegerv( GL_VIEWPORT, oldViewport );
	pglGetFloatv( GL_COLOR_CLEAR_VALUE, oldClearColor );
	pglGetBooleanv( GL_COLOR_WRITEMASK, oldColorMask );

	pglBindFramebuffer( GL_FRAMEBUFFER, target->fbo );
	pglViewport( 0, 0, 1, 1 );
	pglDisable( GL_SCISSOR_TEST );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	pglClearColor( 1.0f, 1.0f, 1.0f, 1.0f );
	pglClear( GL_COLOR_BUFFER_BIT );

	pglClearColor( oldClearColor[0], oldClearColor[1], oldClearColor[2], oldClearColor[3] );
	pglColorMask( oldColorMask[0], oldColorMask[1], oldColorMask[2], oldColorMask[3] );
	if( oldScissor ) pglEnable( GL_SCISSOR_TEST );
	else pglDisable( GL_SCISSOR_TEST );
	pglViewport( oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3] );
	pglBindFramebuffer( GL_FRAMEBUFFER, oldFramebuffer );
}

static void GL_FreeHDRResources( void )
{
	for( int i = 0; i < MAX_HDR_LUMINANCE_LEVELS; ++i )
		GL_FreeRenderTarget( &tr.targets.hdr_luminance[i] );

	GL_FreeRenderTarget( &tr.targets.hdr_exposure[0] );
	GL_FreeRenderTarget( &tr.targets.hdr_exposure[1] );

	tr.targets.hdr_luminance_count = 0;
	tr.targets.hdr_exposure_index = 0;
	tr.targets.hdr_active = false;
}

#if !XASH_GL_STATIC
static qboolean GL_EnsureHDRResources( int width, int height )
{
	int levelWidth = Q_max( 1, width / 8 );
	int levelHeight = Q_max( 1, height / 8 );
	char targetName[64];

	if( width < 1 || height < 1 )
		return false;

	// Keep every luminance target two-dimensional. GL_SetTextureTarget treats
	// textures wider than one pixel and one pixel high as GL_TEXTURE_1D, while
	// GL_CreateRenderTarget attaches its color texture as GL_TEXTURE_2D.
	if( levelWidth == 1 || levelHeight == 1 )
		levelWidth = levelHeight = 1;

	GL_FreeHDRResources();

	while( tr.targets.hdr_luminance_count < MAX_HDR_LUMINANCE_LEVELS )
	{
		const int level = tr.targets.hdr_luminance_count;
		Q_snprintf( targetName, sizeof( targetName ), "*fbo_hdr_luminance_%d", level );
		if( !GL_CreateRenderTarget( &tr.targets.hdr_luminance[level], targetName,
			levelWidth, levelHeight, 0, (rt_flags_t)( RT_COLOR_TEXTURE | RT_FLOAT_COLOR )))
			goto fail;

		++tr.targets.hdr_luminance_count;
		if( levelWidth == 1 && levelHeight == 1 )
			break;

		int nextWidth = Q_max( 1, ( levelWidth + 1 ) / 2 );
		int nextHeight = Q_max( 1, ( levelHeight + 1 ) / 2 );

		// Collapse the last reduction directly to 1x1 instead of creating a
		// 2x1 (or 1xN) texture that the texture loader may classify as 1D.
		if( nextWidth == 1 || nextHeight == 1 )
			nextWidth = nextHeight = 1;

		levelWidth = nextWidth;
		levelHeight = nextHeight;
	}

	if( tr.targets.hdr_luminance_count < 1 ||
		tr.targets.hdr_luminance[tr.targets.hdr_luminance_count - 1].width != 1 ||
		tr.targets.hdr_luminance[tr.targets.hdr_luminance_count - 1].height != 1 )
		goto fail;

	for( int i = 0; i < 2; ++i )
	{
		Q_snprintf( targetName, sizeof( targetName ), "*fbo_hdr_exposure_%d", i );
		if( !GL_CreateRenderTarget( &tr.targets.hdr_exposure[i], targetName,
			1, 1, 0, (rt_flags_t)( RT_COLOR_TEXTURE | RT_FLOAT_COLOR )))
			goto fail;
		GL_HDRClearExposure( &tr.targets.hdr_exposure[i] );
	}

	tr.targets.hdr_exposure_index = 0;
	tr.targets.hdr_active = true;
	return true;

fail:
	GL_FreeHDRResources();
	return false;
}

static GLuint GL_HDRTextureObject( const gl_rendertarget_t *target )
{
	gl_texture_t *texture = target && target->texnum ? R_GetTexture( target->texnum ) : NULL;
	return texture ? texture->texnum : 0;
}

static qboolean GL_RenderHDRToScreen( void )
{
	const gl_rendertarget_t *scene = &tr.targets.scene;
	const gl_rendertarget_t *screen = &tr.targets.screen;
	const GLint filter = gl_fbo_nearest.value ? GL_NEAREST : GL_LINEAR;

	if( !tr.targets.hdr_active || tr.targets.hdr_failed ||
		tr.targets.hdr_luminance_count < 1 ||
		!tr.targets.hdr_exposure[0].fbo || !tr.targets.hdr_exposure[1].fbo )
		return false;

	// Stage 0: extract weighted luminance from the FP16 scene into a reduced
	// resolution floating-point target. Stage 1 then reduces to a 1x1 average.
	gl_rendertarget_t *firstLevel = &tr.targets.hdr_luminance[0];
	pglBindFramebuffer( GL_FRAMEBUFFER, firstLevel->fbo );
	if( !GL2_SetHDREffect( true, 0, 0,
		1.0f / (float)Q_max( scene->width, 1 ),
		1.0f / (float)Q_max( scene->height, 1 ),
		(float)tr.frametime, r_hdr_key.value, r_hdr_exposure_bias.value,
		r_hdr_exposure_min.value, r_hdr_exposure_max.value,
		r_hdr_adapt_dark.value, r_hdr_adapt_bright.value,
		r_hdr_adaptation.value > 0.0f ))
		return false;
	GL_DrawTargetQuad( scene, 0, 0, firstLevel->width, firstLevel->height, GL_LINEAR, 1.0f );
	GL2_SetHDREffect( false, 0, 0, 0, 0, 0, 1, 1, 0.01f, 1, 0.6f, 1.6f, false );

	for( int i = 1; i < tr.targets.hdr_luminance_count; ++i )
	{
		const gl_rendertarget_t *source = &tr.targets.hdr_luminance[i - 1];
		gl_rendertarget_t *destination = &tr.targets.hdr_luminance[i];

		pglBindFramebuffer( GL_FRAMEBUFFER, destination->fbo );
		if( !GL2_SetHDREffect( true, 1, 0,
			1.0f / (float)Q_max( source->width, 1 ),
			1.0f / (float)Q_max( source->height, 1 ),
			(float)tr.frametime, r_hdr_key.value, r_hdr_exposure_bias.value,
			r_hdr_exposure_min.value, r_hdr_exposure_max.value,
			r_hdr_adapt_dark.value, r_hdr_adapt_bright.value,
			r_hdr_adaptation.value > 0.0f ))
		{
			pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
			return false;
		}
		GL_DrawTargetQuad( source, 0, 0, destination->width, destination->height, GL_LINEAR, 1.0f );
		GL2_SetHDREffect( false, 0, 0, 0, 0, 0, 1, 1, 0.01f, 1, 0.6f, 1.6f, false );
	}

	// Adapt exposure from the previous frame using PrimeXT's EV100 calculation
	// and asymmetric dark/bright transition speeds.
	const int previousIndex = tr.targets.hdr_exposure_index;
	const int nextIndex = 1 - previousIndex;
	const gl_rendertarget_t *lastLuminance = &tr.targets.hdr_luminance[tr.targets.hdr_luminance_count - 1];
	const GLuint previousExposure = GL_HDRTextureObject( &tr.targets.hdr_exposure[previousIndex] );
	if( !previousExposure )
	{
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
		return false;
	}

	pglBindFramebuffer( GL_FRAMEBUFFER, tr.targets.hdr_exposure[nextIndex].fbo );
	if( !GL2_SetHDREffect( true, 2, previousExposure, 0, 0,
		(float)tr.frametime, r_hdr_key.value, r_hdr_exposure_bias.value,
		r_hdr_exposure_min.value, r_hdr_exposure_max.value,
		r_hdr_adapt_dark.value, r_hdr_adapt_bright.value,
		r_hdr_adaptation.value > 0.0f ))
	{
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
		return false;
	}
	GL_DrawTargetQuad( lastLuminance, 0, 0, 1, 1, GL_NEAREST, 1.0f );
	GL2_SetHDREffect( false, 0, 0, 0, 0, 0, 1, 1, 0.01f, 1, 0.6f, 1.6f, false );
	tr.targets.hdr_exposure_index = nextIndex;

	// Stage 3: tone-map the HDR scene to the ordinary 8-bit screen target.
	const GLuint currentExposure = GL_HDRTextureObject( &tr.targets.hdr_exposure[nextIndex] );
	if( !currentExposure )
	{
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
		return false;
	}

	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	if( !GL2_SetHDREffect( true, 3, currentExposure, 0, 0,
		(float)tr.frametime, r_hdr_key.value, r_hdr_exposure_bias.value,
		r_hdr_exposure_min.value, r_hdr_exposure_max.value,
		r_hdr_adapt_dark.value, r_hdr_adapt_bright.value,
		r_hdr_adaptation.value > 0.0f ))
		return false;

	GL_DrawTargetQuad( scene, 0, 0, screen->width, screen->height, filter, 1.0f );
	GL2_SetHDREffect( false, 0, 0, 0, 0, 0, 1, 1, 0.01f, 1, 0.6f, 1.6f, false );
	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	return true;
}
#endif


static qboolean GL_EnsureShadowMap( int size )
{
	// The atlas has two square cascades arranged side by side.
	if( size < 512 || size > 4096 || ( size & 1 ))
		return false;

	if( s_shadowMapFBO && s_shadowMapTexture && s_shadowMapSize == size )
		return true;

	if( s_shadowMapFBO )
		pglDeleteFramebuffers( 1, &s_shadowMapFBO );
	if( s_shadowMapTexture )
		pglDeleteTextures( 1, &s_shadowMapTexture );

	s_shadowMapFBO = 0;
	s_shadowMapTexture = 0;
	s_shadowMapSize = 0;

	if( !GL_Support( GL_FRAMEBUFFER_OBJECT_EXT ) ||
		!GL_Support( GL_DEPTH_TEXTURE ) ||
		!GL_Support( GL_SHADER_OBJECTS_EXT ) ||
		!GL_Support( GL_SHADER_GLSL100_EXT ) ||
		glConfig.max_teximage_units < 3 )
		return false;

	const int previousTMU = glState.activeTMU;
	GL_SelectTexture( XASH_TEXTURE0 );
	GLint previousTexture = 0;
	pglGetIntegerv( GL_TEXTURE_BINDING_2D, &previousTexture );

	pglGenTextures( 1, &s_shadowMapTexture );
	pglBindTexture( GL_TEXTURE_2D, s_shadowMapTexture );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	pglTexImage2D(
		GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24,
		size, size / 2, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL );

	GLint previousFramebuffer = 0;
	pglGetIntegerv( GL_FRAMEBUFFER_BINDING, &previousFramebuffer );
	pglGenFramebuffers( 1, &s_shadowMapFBO );
	pglBindFramebuffer( GL_FRAMEBUFFER, s_shadowMapFBO );
	pglFramebufferTexture2D(
		GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, s_shadowMapTexture, 0 );
	pglDrawBuffer( GL_NONE );
	pglReadBuffer( GL_NONE );

	GLenum status = pglCheckFramebufferStatus( GL_FRAMEBUFFER );
	pglBindFramebuffer( GL_FRAMEBUFFER, previousFramebuffer );
	pglBindTexture( GL_TEXTURE_2D, previousTexture );
	glState.currentTextures[0] = 0;
	glState.currentTextureTargets[0] = GL_TEXTURE_2D;
	GL_SelectTexture( XASH_TEXTURE0 + previousTMU );

	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		gEngfuncs.Con_Printf( S_WARN "Directional shadow map: depth framebuffer incomplete (0x%x)\n", status );
		if( s_shadowMapFBO )
			pglDeleteFramebuffers( 1, &s_shadowMapFBO );
		if( s_shadowMapTexture )
			pglDeleteTextures( 1, &s_shadowMapTexture );
		s_shadowMapFBO = s_shadowMapTexture = 0;
		return false;
	}

	s_shadowMapSize = size;
	return true;
}


qboolean GL_BeginShadowMap( int size )
{
	if( s_shadowMapSaved.active || !GL_EnsureShadowMap( size ))
		return false;

	memset( &s_shadowMapSaved, 0, sizeof( s_shadowMapSaved ));
	pglGetIntegerv( GL_FRAMEBUFFER_BINDING, &s_shadowMapSaved.framebuffer );
	pglGetIntegerv( GL_VIEWPORT, s_shadowMapSaved.viewport );
	pglGetIntegerv( GL_SCISSOR_BOX, s_shadowMapSaved.scissorBox );
	pglGetIntegerv( GL_DRAW_BUFFER, &s_shadowMapSaved.drawBuffer );
	pglGetIntegerv( GL_READ_BUFFER, &s_shadowMapSaved.readBuffer );
	pglGetIntegerv( GL_DEPTH_FUNC, &s_shadowMapSaved.depthFunc );
	pglGetIntegerv( GL_CULL_FACE_MODE, &s_shadowMapSaved.cullFace );
	s_shadowMapSaved.activeTMU = glState.activeTMU;
	pglGetBooleanv( GL_DEPTH_WRITEMASK, &s_shadowMapSaved.depthWrite );
	pglGetBooleanv( GL_COLOR_WRITEMASK, s_shadowMapSaved.colorWrite );
	s_shadowMapSaved.depthTest = pglIsEnabled( GL_DEPTH_TEST );
	s_shadowMapSaved.blend = pglIsEnabled( GL_BLEND );
	s_shadowMapSaved.alphaTest = pglIsEnabled( GL_ALPHA_TEST );
	s_shadowMapSaved.fog = pglIsEnabled( GL_FOG );
	s_shadowMapSaved.scissor = pglIsEnabled( GL_SCISSOR_TEST );
	s_shadowMapSaved.stencil = pglIsEnabled( GL_STENCIL_TEST );
	s_shadowMapSaved.cull = pglIsEnabled( GL_CULL_FACE );
	s_shadowMapSaved.polygonOffset = pglIsEnabled( GL_POLYGON_OFFSET_FILL );

	pglBindFramebuffer( GL_FRAMEBUFFER, s_shadowMapFBO );
	pglDrawBuffer( GL_NONE );
	pglReadBuffer( GL_NONE );
	pglViewport( 0, 0, size / 2, size / 2 );
	pglColorMask( GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglDepthFunc( GL_LESS );
	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_STENCIL_TEST );
	pglDisable( GL_POLYGON_OFFSET_FILL );
	GL_Cull( GL_NONE );
	s_shadowMapSaved.active = true;
	if( !GL_SetShadowMapCascade( 0, size ))
	{
		GL_EndShadowMap();
		return false;
	}
	return true;
}


qboolean GL_SetShadowMapCascade( int cascade, int atlasSize )
{
	if( !s_shadowMapSaved.active || atlasSize != s_shadowMapSize ||
		cascade < 0 || cascade > 1 )
		return false;

	const int tileSize = atlasSize / 2;
	const int tileX = cascade * tileSize;
	pglViewport( tileX, 0, tileSize, tileSize );
	pglScissor( tileX, 0, tileSize, tileSize );
	pglEnable( GL_SCISSOR_TEST );
	pglClearDepth( 1.0 );
	pglClear( GL_DEPTH_BUFFER_BIT );
	return true;
}


void GL_EndShadowMap( void )
{
	if( !s_shadowMapSaved.active )
		return;

	pglBindFramebuffer( GL_FRAMEBUFFER, s_shadowMapSaved.framebuffer );
	pglDrawBuffer( s_shadowMapSaved.drawBuffer );
	pglReadBuffer( s_shadowMapSaved.readBuffer );
	pglViewport(
		s_shadowMapSaved.viewport[0], s_shadowMapSaved.viewport[1],
		s_shadowMapSaved.viewport[2], s_shadowMapSaved.viewport[3] );
	pglScissor(
		s_shadowMapSaved.scissorBox[0], s_shadowMapSaved.scissorBox[1],
		s_shadowMapSaved.scissorBox[2], s_shadowMapSaved.scissorBox[3] );

	pglColorMask(
		s_shadowMapSaved.colorWrite[0], s_shadowMapSaved.colorWrite[1],
		s_shadowMapSaved.colorWrite[2], s_shadowMapSaved.colorWrite[3] );
	pglDepthMask( s_shadowMapSaved.depthWrite );
	pglDepthFunc( s_shadowMapSaved.depthFunc );
	GL_RestoreCapability( GL_DEPTH_TEST, s_shadowMapSaved.depthTest );
	GL_RestoreCapability( GL_BLEND, s_shadowMapSaved.blend );
	GL_RestoreCapability( GL_ALPHA_TEST, s_shadowMapSaved.alphaTest );
	GL_RestoreCapability( GL_FOG, s_shadowMapSaved.fog );
	GL_RestoreCapability( GL_SCISSOR_TEST, s_shadowMapSaved.scissor );
	GL_RestoreCapability( GL_STENCIL_TEST, s_shadowMapSaved.stencil );
	GL_RestoreCapability( GL_POLYGON_OFFSET_FILL, s_shadowMapSaved.polygonOffset );
	if( s_shadowMapSaved.cull )
		GL_Cull( s_shadowMapSaved.cullFace );
	else
		GL_Cull( GL_NONE );

	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( RI.projectionMatrix );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( RI.worldviewMatrix );
	GL_SelectTexture( XASH_TEXTURE0 + s_shadowMapSaved.activeTMU );

	s_shadowMapSaved.active = false;
}


GLuint GL_GetShadowMapTexture( void )
{
	return s_shadowMapTexture;
}


void GL_FreeShadowMap( void )
{
	if( s_shadowMapSaved.active )
		GL_EndShadowMap();
	if( s_shadowMapFBO )
		pglDeleteFramebuffers( 1, &s_shadowMapFBO );
	if( s_shadowMapTexture )
		pglDeleteTextures( 1, &s_shadowMapTexture );
	s_shadowMapFBO = 0;
	s_shadowMapTexture = 0;
	s_shadowMapSize = 0;
}


static qboolean GL_EnsureTemporalDepth( int width, int height )
{
	if( width <= 0 || height <= 0 )
		return false;

	if( !GL_Support( GL_DEPTH_TEXTURE ) ||
		!GL_Support( GL_SHADER_OBJECTS_EXT ) ||
		!GL_Support( GL_SHADER_GLSL100_EXT ) ||
		glConfig.max_teximage_units < 6 )
	{
		gEngfuncs.Con_Printf(
			S_WARN "Temporal reprojection requires depth textures, GLSL and six texture units\n" );
		tr.targets.history_failed = true;
		return false;
	}

	if( tr.targets.depth_current && tr.targets.depth_history &&
		tr.targets.depth_width == width &&
		tr.targets.depth_height == height )
		return true;

	tr.targets.temporal_depth_valid = false;

	if( tr.targets.depth_current )
		pglDeleteTextures( 1, &tr.targets.depth_current );

	if( tr.targets.depth_history )
		pglDeleteTextures( 1, &tr.targets.depth_history );

	tr.targets.depth_current = 0;
	tr.targets.depth_history = 0;

	GL_SelectTexture( XASH_TEXTURE0 );

	pglGenTextures( 1, &tr.targets.depth_current );
	pglGenTextures( 1, &tr.targets.depth_history );

	GLuint textures[2] = {
		tr.targets.depth_current,
		tr.targets.depth_history
	};

	for( int i = 0; i < 2; i++ )
	{
		if( !textures[i] )
			continue;

		pglBindTexture( GL_TEXTURE_2D, textures[i] );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );

		pglTexImage2D(
			GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24,
			width, height, 0,
			GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL );
	}

	pglBindTexture( GL_TEXTURE_2D, 0 );
	glState.currentTextures[glState.activeTMU] = 0;

	if( !tr.targets.depth_current || !tr.targets.depth_history )
	{
		gEngfuncs.Con_Printf( S_WARN "Temporal reprojection: depth texture allocation failed\n" );
		tr.targets.history_failed = true;
		return false;
	}

	tr.targets.depth_width = width;
	tr.targets.depth_height = height;
	tr.targets.history_valid = false;
	tr.targets.previous_view_projection_valid = false;

	return true;
}


static qboolean GL_EnsureTemporalViewModelMask( int width, int height )
{
#if XASH_GLES
	(void)width;
	(void)height;
	return false;
#else
	gl_rendertarget_t *mask = &tr.targets.viewmodel_mask;
	gl_rendertarget_t *history = &tr.targets.viewmodel_mask_history;
	gl_rendertarget_t *scene = &tr.targets.scene;
	if( width <= 0 || height <= 0 || !glState.stencilEnabled ||
		glConfig.stencil_bits < 1 || !scene->fbo || !scene->depth ||
		tr.targets.msaa.fbo )
	{
		gEngfuncs.Con_Printf(
			S_WARN "Temporal reprojection requires a scene stencil buffer for the viewmodel mask\n" );
		return false;
	}

	if( mask->fbo && history->fbo &&
		mask->width == width && mask->height == height &&
		history->width == width && history->height == height )
		return true;

	GL_FreeRenderTarget( mask );
	GL_FreeRenderTarget( history );

	if( !GL_CreateRenderTarget(
			mask, "*fbo_temporal_viewmodel_mask",
			width, height, 0, RT_COLOR_TEXTURE ) )
	{
		gEngfuncs.Con_Printf(
			S_WARN "Temporal reprojection: couldn't create viewmodel mask target\n" );
		return false;
	}

	if( !GL_CreateRenderTarget(
			history, "*fbo_temporal_viewmodel_mask_history",
			width, height, 0, RT_COLOR_TEXTURE ) )
	{
		GL_FreeRenderTarget( mask );
		gEngfuncs.Con_Printf(
			S_WARN "Temporal reprojection: couldn't create viewmodel mask history target\n" );
		return false;
	}

	// Reuse the scene's packed depth/stencil renderbuffer. The second FBO
	// exposes the same stencil samples as a color texture without redrawing
	// the viewmodel or reading pixels back to the CPU.
	pglBindFramebuffer( GL_FRAMEBUFFER, mask->fbo );
	pglFramebufferRenderbuffer(
		GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, scene->depth );
	pglFramebufferRenderbuffer(
		GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, scene->depth );

	GLenum status = pglCheckFramebufferStatus( GL_FRAMEBUFFER );
	pglBindFramebuffer( GL_FRAMEBUFFER, 0 );

	if( status != GL_FRAMEBUFFER_COMPLETE )
	{
		gEngfuncs.Con_Printf(
			S_WARN "Temporal reprojection: viewmodel mask framebuffer is incomplete (0x%x)\n", status );
		GL_FreeRenderTarget( mask );
		GL_FreeRenderTarget( history );
		return false;
	}

	tr.targets.history_valid = false;
	tr.targets.previous_view_projection_valid = false;
	return true;
#endif
}


static void GL_EnsureTemporalHistory( int width, int height )
{
	if( width <= 0 || height <= 0 || tr.targets.history_failed )
		return;

	if( tr.targets.history.fbo &&
		tr.targets.history.width == width &&
		tr.targets.history.height == height )
		return;

	// Temporal feedback needs only a previous completed colour frame. It does
	// not require depth reprojection, a viewmodel mask, or a second source copy.
	GL_FreeRenderTarget( &tr.targets.history );
	GL_FreeRenderTarget( &tr.targets.feedback_source );

	tr.targets.history_valid = false;

	if( !GL_CreateRenderTarget(
			&tr.targets.history,
			"*fbo_temporal_history",
			width, height, 0, RT_COLOR_TEXTURE ) )
	{
		tr.targets.history_failed = true;
		gEngfuncs.Con_Printf(
			S_ERROR "Screen-space feedback: couldn't create history target\n" );
		return;
	}
}

static qboolean GL_EnsureClassicDOFSource( int width, int height )
{
	gl_rendertarget_t *source = &tr.targets.classic_dof_source;
	gl_rendertarget_t *half = &tr.targets.classic_dof_half;
	int halfWidth = Q_max( 1, width >> 1 );
	int halfHeight = Q_max( 1, height >> 1 );

	if( width <= 0 || height <= 0 || tr.targets.classic_dof_failed )
		return false;

	if( source->fbo && source->width == width && source->height == height &&
		half->fbo && half->width == halfWidth && half->height == halfHeight )
		return true;

	GL_FreeRenderTarget( source );
	GL_FreeRenderTarget( half );

	if( !GL_CreateRenderTarget(
			source,
			"*fbo_classic_depth_blur_source",
			width, height, 0, RT_COLOR_TEXTURE ) )
	{
		tr.targets.classic_dof_failed = true;
		gEngfuncs.Con_Printf(
			S_WARN "Depth-tested blur: couldn't create source target\\n" );
		return false;
	}

	if( !GL_CreateRenderTarget(
			half,
			"*fbo_classic_depth_blur_half",
			halfWidth, halfHeight, 0, RT_COLOR_TEXTURE ) )
	{
		GL_FreeRenderTarget( source );
		tr.targets.classic_dof_failed = true;
		gEngfuncs.Con_Printf(
			S_WARN "Depth-tested blur: couldn't create half-resolution target\\n" );
		return false;
	}

	return true;
}

static qboolean GL_EnsureFilmGrainSource( int width, int height )
{
	gl_rendertarget_t *source = &tr.targets.film_grain_source;

	if( width <= 0 || height <= 0 || s_filmGrainSourceFailed )
		return false;

	if( source->fbo && source->texnum &&
		source->width == width && source->height == height )
		return true;

	s_postfxScratchValid = false;
	GL_FreeRenderTarget( source );

	if( !GL_CreateRenderTarget(
			source, "*fbo_film_grain_source",
			width, height, 0, RT_COLOR_TEXTURE ) )
	{
		s_filmGrainSourceFailed = true;
		gEngfuncs.Con_Printf(
			S_WARN "Film grain: couldn't create source target\n" );
		return false;
	}

	return true;
}


static void GL_FreeBloomResources( void )
{
	GL_FreeRenderTarget( &tr.targets.bloom[0] );
	GL_FreeRenderTarget( &tr.targets.bloom[1] );
	tr.targets.bloom_width = 0;
	tr.targets.bloom_height = 0;
	tr.targets.bloom_failed = false;
#if XASH_GL_STATIC
	GL_FreeBloomProgram();
#endif
}


static qboolean GL_EnsureBloomResources( int width, int height )
{
	if( width < 1 || height < 1 )
		return false;

	if( tr.targets.bloom_width != width || tr.targets.bloom_height != height )
	{
		GL_FreeRenderTarget( &tr.targets.bloom[0] );
		GL_FreeRenderTarget( &tr.targets.bloom[1] );
		tr.targets.bloom_width = width;
		tr.targets.bloom_height = height;
		tr.targets.bloom_failed = false;
	}

	if( tr.targets.bloom_failed )
		return false;

	if( tr.targets.bloom[0].fbo && tr.targets.bloom[0].texnum &&
		tr.targets.bloom[1].fbo && tr.targets.bloom[1].texnum )
		return true;

	if( !GL_CreateRenderTarget( &tr.targets.bloom[0], "*fbo_bloom_a", width, height, 0, RT_COLOR_TEXTURE ) ||
		!GL_CreateRenderTarget( &tr.targets.bloom[1], "*fbo_bloom_b", width, height, 0, RT_COLOR_TEXTURE ) )
	{
		GL_FreeRenderTarget( &tr.targets.bloom[0] );
		GL_FreeRenderTarget( &tr.targets.bloom[1] );
		tr.targets.bloom_failed = true;
		gEngfuncs.Con_Printf( S_WARN "Bloom: couldn't create %dx%d reduced-resolution targets; bloom disabled until resize or toggle\n", width, height );
		return false;
	}

	return true;
}

#if !XASH_GL_STATIC
static void GL_FreeSunShaftResources( void )
{
	GL_FreeRenderTarget( &tr.targets.sunshafts_source );
	GL_FreeRenderTarget( &tr.targets.sunshafts );
	GL_FreeRenderTarget( &tr.targets.sunshafts_blur );

	if( tr.targets.sunshafts_depth_fbo )
		pglDeleteFramebuffers( 1, &tr.targets.sunshafts_depth_fbo );
	if( tr.targets.sunshafts_depth )
		pglDeleteTextures( 1, &tr.targets.sunshafts_depth );

	tr.targets.sunshafts_depth_fbo = 0;
	tr.targets.sunshafts_depth = 0;
	tr.targets.sunshafts_depth_width = 0;
	tr.targets.sunshafts_depth_height = 0;
	tr.targets.sunshafts_failed = false;
}


static qboolean GL_EnsureSunShaftResources( int screenWidth, int screenHeight,
	int depthWidth, int depthHeight, int shaftWidth, int shaftHeight )
{
	GLint oldFramebuffer = 0;

	if( screenWidth < 1 || screenHeight < 1 || depthWidth < 1 || depthHeight < 1 ||
		shaftWidth < 1 || shaftHeight < 1 )
		return false;

	if( !GL_Support( GL_FRAMEBUFFER_OBJECT_EXT ) ||
		!GL_Support( GL_FRAMEBUFFER_BLIT_EXT ) ||
		!GL_Support( GL_DEPTH_TEXTURE ) || glConfig.max_teximage_units < 2 )
	{
		if( !tr.targets.sunshafts_failed )
			gEngfuncs.Con_Printf( S_WARN "Sunshafts require framebuffer blits, depth textures and two texture units; disabled\\n" );
		tr.targets.sunshafts_failed = true;
		return false;
	}

	if( tr.targets.sunshafts_failed )
		return false;

	if( tr.targets.sunshafts_source.fbo &&
		tr.targets.sunshafts_source.width == screenWidth &&
		tr.targets.sunshafts_source.height == screenHeight &&
		tr.targets.sunshafts.fbo &&
		tr.targets.sunshafts.width == shaftWidth &&
		tr.targets.sunshafts.height == shaftHeight &&
		tr.targets.sunshafts_blur.fbo &&
		tr.targets.sunshafts_blur.width == shaftWidth &&
		tr.targets.sunshafts_blur.height == shaftHeight &&
		tr.targets.sunshafts_depth_fbo &&
		tr.targets.sunshafts_depth &&
		tr.targets.sunshafts_depth_width == depthWidth &&
		tr.targets.sunshafts_depth_height == depthHeight )
		return true;

	GL_FreeSunShaftResources();

	if( !GL_CreateRenderTarget( &tr.targets.sunshafts_source,
		"*fbo_sunshafts_source", screenWidth, screenHeight, 0, RT_COLOR_TEXTURE ) ||
		!GL_CreateRenderTarget( &tr.targets.sunshafts,
		"*fbo_sunshafts_mask", shaftWidth, shaftHeight, 0, RT_COLOR_TEXTURE ) ||
		!GL_CreateRenderTarget( &tr.targets.sunshafts_blur,
		"*fbo_sunshafts_blur", shaftWidth, shaftHeight, 0, RT_COLOR_TEXTURE ) )
	{
		GL_FreeSunShaftResources();
		tr.targets.sunshafts_failed = true;
		gEngfuncs.Con_Printf( S_WARN "Sunshafts: couldn't create color targets; effect disabled until resize or toggle\\n" );
		return false;
	}

	pglGetIntegerv( GL_FRAMEBUFFER_BINDING, &oldFramebuffer );
	pglGenTextures( 1, &tr.targets.sunshafts_depth );
	if( tr.targets.sunshafts_depth )
	{
		GL_SelectTexture( XASH_TEXTURE0 );
		pglBindTexture( GL_TEXTURE_2D, tr.targets.sunshafts_depth );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		pglTexImage2D( GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24,
			depthWidth, depthHeight, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL );
		pglBindTexture( GL_TEXTURE_2D, 0 );
		glState.currentTextures[glState.activeTMU] = 0;
	}

	if( tr.targets.sunshafts_depth )
	{
		pglGenFramebuffers( 1, &tr.targets.sunshafts_depth_fbo );
		if( tr.targets.sunshafts_depth_fbo )
		{
			pglBindFramebuffer( GL_FRAMEBUFFER, tr.targets.sunshafts_depth_fbo );
			pglFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
				GL_TEXTURE_2D, tr.targets.sunshafts_depth, 0 );
			pglDrawBuffer( GL_NONE );
			pglReadBuffer( GL_NONE );

			if( pglCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
			{
				gEngfuncs.Con_Printf( S_WARN "Sunshafts: depth-copy framebuffer is incomplete; effect disabled\\n" );
				pglDeleteFramebuffers( 1, &tr.targets.sunshafts_depth_fbo );
				tr.targets.sunshafts_depth_fbo = 0;
			}
		}
	}

	pglBindFramebuffer( GL_FRAMEBUFFER, oldFramebuffer );
	GL_SelectTexture( XASH_TEXTURE0 );

	if( !tr.targets.sunshafts_depth || !tr.targets.sunshafts_depth_fbo )
	{
		GL_FreeSunShaftResources();
		tr.targets.sunshafts_failed = true;
		return false;
	}

	tr.targets.sunshafts_depth_width = depthWidth;
	tr.targets.sunshafts_depth_height = depthHeight;
	return true;
}
#endif


/*
================
GL_FreeRenderTargets

deletes all render targets, rendering goes directly to the window afterwards
================
*/
void GL_FreeRenderTargets( void )
{
	GL_FreeBloomResources();
#if !XASH_GL_STATIC
	GL_FreeSunShaftResources();
#endif
	GL_FreeFilmGrainResources();
	GL_FreeClassicDOFResources();
	GL_FreeTemporalResources();
	GL_FreeHDRResources();
	GL_FreeRenderTarget( &tr.targets.msaa );
	GL_FreeRenderTarget( &tr.targets.scene );
	GL_FreeRenderTarget( &tr.targets.screen );
	glState.sceneTargetDrawn = false;
}

static int GL_SceneTargetSamples( void )
{
	if( r_temporal_feedback.value > 0.0001f )
		return 0;

	if( glConfig.max_multisamples <= 1 || !gl_msaa.value )
		return 0;

	if( !GL_Support( GL_FRAMEBUFFER_MULTISAMPLE_EXT ) ||
		!GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
		return 0;

	GLint max_samples = 0;
	pglGetIntegerv( GL_MAX_SAMPLES, &max_samples );

	return Q_min( glConfig.max_multisamples, max_samples );
}

static void GL_GetWindowSize( int *width, int *height )
{
	if( tr.rotation & 1 )
	{
		*width = gpGlobals->height;
		*height = gpGlobals->width;
	}
	else
	{
		*width = gpGlobals->width;
		*height = gpGlobals->height;
	}
}

/*
================
GL_GetSceneTargetSize

size of the 3D scene surface in the same orientation as gpGlobals,
window size when render targets are inactive
================
*/
void GL_GetSceneTargetSize( int *width, int *height )
{
	if( !GL_RenderTargetsActive( ))
	{
		*width = gpGlobals->width;
		*height = gpGlobals->height;
	}
	else if( tr.rotation & 1 )
	{
		*width = tr.targets.scene.height;
		*height = tr.targets.scene.width;
	}
	else
	{
		*width = tr.targets.scene.width;
		*height = tr.targets.scene.height;
	}
}

/*
================
GL_CheckRenderTargets

called at frame start, creates, resizes or frees render targets
to match r_scene_scale and MSAA settings, binds the screen target
================
*/
void GL_CheckRenderTargets( void )
{
	int width, height;
	float scale = bound( 0.1f, r_scene_scale.value, 8.0f );
	float blurStrength = bound( 0.0f, r_temporal_feedback.value, 0.95f );
	qboolean blurWanted = blurStrength > 0.0001f;
	qboolean dofWanted = r_classic_dof.value > 0.0001f;
	qboolean grainWanted = r_film_grain.value > 0.0001f;
	qboolean bloomWanted = r_bloom.value > 0.0001f;
#if !XASH_GL_STATIC
	if( FBitSet( gl_hdr.flags, FCVAR_CHANGED ))
	{
		ClearBits( gl_hdr.flags, FCVAR_CHANGED );
		tr.targets.hdr_failed = false;
	}
	qboolean hdrWanted = gl_hdr.value > 0.0001f && !tr.targets.hdr_failed;
	if( hdrWanted && ( !GL_Support( GL_FRAMEBUFFER_OBJECT_EXT ) ||
		!GL_Support( GL_ARB_TEXTURE_FLOAT_EXT ) ||
		!GL_Support( GL_SHADER_OBJECTS_EXT ) ||
		!GL_Support( GL_SHADER_GLSL100_EXT ) || glConfig.max_teximage_units < 2 ))
	{
		gEngfuncs.Con_Printf( S_WARN "HDR requires framebuffer objects, floating-point textures, GLSL shaders and two texture units; using LDR rendering\n" );
		tr.targets.hdr_failed = true;
		hdrWanted = false;
	}
	qboolean sunshaftsWanted = r_sunshafts.value > 0.0001f && r_sunshafts_strength.value > 0.0001f;
#else
	qboolean hdrWanted = false;
	qboolean sunshaftsWanted = false;
#endif
	qboolean wanted = scale != 1.0f || blurWanted || dofWanted || grainWanted || bloomWanted || sunshaftsWanted || hdrWanted;

	GL_GetWindowSize( &width, &height );
	const int bloomHeight = Q_min( height, Q_max( 1, Q_rint( r_bloom_resolution.value * 0.75f )));
	const int bloomWidth = Q_min( width, Q_max( 1, Q_rint( (float)width * bloomHeight / Q_max( height, 1 ))));
	const int shaftHeight = Q_min( height, Q_max( 1, Q_rint( r_sunshafts_resolution.value )));
	const int shaftWidth = Q_min( width, Q_max( 1, Q_rint( (float)width * shaftHeight / Q_max( height, 1 ))));

        if( !blurWanted )
		GL_FreeTemporalResources();

	if( !dofWanted )
		GL_FreeClassicDOFResources();

	qboolean combineScratchWanted = r_postfx_combine.value > 0.0001f &&
		(( blurWanted && ( grainWanted || bloomWanted )) ||
		 ( grainWanted && bloomWanted ));

	if( !grainWanted && !combineScratchWanted )
		GL_FreeFilmGrainResources();

	if( !bloomWanted )
		GL_FreeBloomResources();
#if !XASH_GL_STATIC
	if( !sunshaftsWanted )
		GL_FreeSunShaftResources();
#endif

	if( FBitSet( r_scene_scale.flags, FCVAR_CHANGED ))
	{
		ClearBits( r_scene_scale.flags, FCVAR_CHANGED );
		tr.targets.failed = false;

		if( wanted && !GL_Support( GL_FRAMEBUFFER_OBJECT_EXT ))
			gEngfuncs.Con_Printf( S_WARN "Offscreen rendering requires framebuffer objects, which are not supported\n" );
	}

	if( !wanted || !GL_Support( GL_FRAMEBUFFER_OBJECT_EXT ))
	{
		GL_FreeRenderTargets();
		return;
	}

	int scene_width = Q_max( 1, Q_rint( width * scale ));
	int scene_height = Q_max( 1, Q_rint( height * scale ));
	int samples = GL_SceneTargetSamples();

	if( GL_RenderTargetsActive( ) && tr.targets.scene.width == scene_width && tr.targets.scene.height == scene_height
		&& tr.targets.screen.width == width && tr.targets.screen.height == height
		&& tr.targets.msaa.samples == samples
		&& tr.targets.hdr_active == hdrWanted )
	{
	        if( blurWanted )
	        	GL_EnsureTemporalHistory( width, height );
		if( dofWanted )
			GL_EnsureClassicDOFSource( scene_width, scene_height );
		if( grainWanted || combineScratchWanted )
			GL_EnsureFilmGrainSource( width, height );
		if( bloomWanted )
			GL_EnsureBloomResources( bloomWidth, bloomHeight );
#if !XASH_GL_STATIC
		if( sunshaftsWanted )
			GL_EnsureSunShaftResources( width, height, scene_width, scene_height, shaftWidth, shaftHeight );
#endif

		pglBindFramebuffer( GL_FRAMEBUFFER, tr.targets.screen.fbo );
		glState.sceneTargetDrawn = false;
		return;
	}

	GL_FreeRenderTargets();

	if( tr.targets.failed )
		return;


	rt_flags_t msaa_flags = RT_DEPTH;
	if( hdrWanted )
		SetBits( msaa_flags, RT_FLOAT_COLOR );
	if( samples && !GL_CreateRenderTarget( &tr.targets.msaa, "*fbo_msaa", scene_width, scene_height, samples, msaa_flags ))
	{
		gEngfuncs.Con_Printf( S_WARN "r_scene_scale: can't create %dx multisampled render target, continuing without\n", samples );
		samples = 0;
	}

	rt_flags_t scene_flags = RT_COLOR_TEXTURE;
	if( hdrWanted )
		SetBits( scene_flags, RT_FLOAT_COLOR );
	if( !samples )
		SetBits( scene_flags, RT_DEPTH );

	if( !GL_CreateRenderTarget( &tr.targets.scene, "*fbo_scene", scene_width, scene_height, 0, scene_flags ))
	{
		if( hdrWanted )
		{
			// Some drivers expose float textures but reject the selected FP16
			// framebuffer format. Fall back cleanly to the normal RGBA8 scene.
			tr.targets.hdr_failed = true;
			hdrWanted = false;
			GL_FreeRenderTarget( &tr.targets.msaa );
			samples = 0;
			scene_flags = (rt_flags_t)( RT_COLOR_TEXTURE | RT_DEPTH );
		}
		if( !GL_CreateRenderTarget( &tr.targets.scene, "*fbo_scene", scene_width, scene_height, 0, scene_flags ))
		{
			GL_FreeRenderTargets();
			tr.targets.failed = true;
			gEngfuncs.Con_Printf( S_ERROR "r_scene_scale: can't create scene target, rendering directly to the window\n" );
			return;
		}
	}

	if( !GL_CreateRenderTarget( &tr.targets.screen, "*fbo_screen", width, height, 0, RT_COLOR_TEXTURE|RT_DEPTH ))
	{
		GL_FreeRenderTargets();
		tr.targets.failed = true;
		gEngfuncs.Con_Printf( S_ERROR "r_scene_scale: can't create screen target, rendering directly to the window\n" );
		return;
	}

#if !XASH_GL_STATIC
	if( hdrWanted && !GL_EnsureHDRResources( scene_width, scene_height ))
	{
		gEngfuncs.Con_Printf( S_WARN "HDR: couldn't create FP16 luminance/exposure targets; using LDR rendering\n" );
		tr.targets.hdr_failed = true;
		GL_FreeHDRResources();
		GL_FreeRenderTarget( &tr.targets.msaa );
		GL_FreeRenderTarget( &tr.targets.scene );
		samples = 0;
		if( !GL_CreateRenderTarget( &tr.targets.scene, "*fbo_scene", scene_width, scene_height, 0,
			(rt_flags_t)( RT_COLOR_TEXTURE | RT_DEPTH )))
		{
			GL_FreeRenderTargets();
			tr.targets.failed = true;
			gEngfuncs.Con_Printf( S_ERROR "HDR fallback: couldn't recreate the LDR scene target\n" );
			return;
		}
	}
#endif

	if( blurWanted )
		GL_EnsureTemporalHistory( width, height );
	if( dofWanted )
		GL_EnsureClassicDOFSource( scene_width, scene_height );
	if( grainWanted || combineScratchWanted )
		GL_EnsureFilmGrainSource( width, height );
	if( bloomWanted )
		GL_EnsureBloomResources( bloomWidth, bloomHeight );
#if !XASH_GL_STATIC
	if( sunshaftsWanted )
		GL_EnsureSunShaftResources( width, height, scene_width, scene_height, shaftWidth, shaftHeight );
#endif
	gEngfuncs.Con_Reportf( "%s: scene %dx%d (%dx MSAA), screen %dx%d\n", __func__, scene_width, scene_height, samples, width, height );

	pglBindFramebuffer( GL_FRAMEBUFFER, tr.targets.screen.fbo );
}

static void GL_DrawTargetQuad( const gl_rendertarget_t *rt, int x, int y, int width, int height, GLint filter, float alpha )
{
        alpha = bound( 0.0f, alpha, 1.0f );
	matrix4x4 m;

	if( !rt->texnum )
	{
		gEngfuncs.Con_Printf( S_ERROR "%s: render target has no color texture\n", __func__ );
		return;
	}

	pglViewport( x, y, width, height );
	Matrix4x4_CreateOrtho( m, 0, width, height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( m );

	Matrix4x4_LoadIdentity( m );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( m );

	GL_Cull( GL_NONE );
	pglDisable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	if( alpha < 0.9999f )
        {
                pglEnable( GL_BLEND );
                pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
        }
        else
        {
                pglDisable( GL_BLEND );
        }
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglColor4f( 1.0f, 1.0f, 1.0f, alpha );

	GL_Bind( XASH_TEXTURE0, rt->texnum );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter );
	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE,
        alpha < 0.9999f ? GL_MODULATE : GL_REPLACE );

	pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 1.0f );
		pglVertex2f( 0.0f, 0.0f );
		pglTexCoord2f( 1.0f, 1.0f );
		pglVertex2f( width, 0.0f );
		pglTexCoord2f( 1.0f, 0.0f );
		pglVertex2f( width, height );
		pglTexCoord2f( 0.0f, 0.0f );
		pglVertex2f( 0.0f, height );
	pglEnd();

        if( alpha < 0.9999f )
        {
                pglDisable( GL_BLEND );
                pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE );
        }

	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
}

static void GL_BlitTarget( const gl_rendertarget_t *src, GLuint dst_fbo, int dst_x, int dst_y, int dst_width, int dst_height, GLenum filter )
{
	pglBindFramebuffer( GL_READ_FRAMEBUFFER, src->fbo );
	pglBindFramebuffer( GL_DRAW_FRAMEBUFFER, dst_fbo );
	pglBlitFramebuffer( 0, 0, src->width, src->height, dst_x, dst_y, dst_x + dst_width, dst_y + dst_height, GL_COLOR_BUFFER_BIT, filter );
}

static const char s_temporalVertexShader[] =
	"#version 120\n"
	"varying vec2 v_uv;\n"
	"void main()\n"
	"{\n"
	"    gl_Position = gl_Vertex;\n"
	"    v_uv = gl_MultiTexCoord0.st;\n"
	"}\n";

static const char s_temporalFragmentShader[] =
	"#version 120\n"
	"uniform sampler2D uCurrent;\n"
	"uniform sampler2D uHistory;\n"
	"uniform sampler2D uCurrentDepth;\n"
	"uniform sampler2D uPreviousDepth;\n"
	"uniform sampler2D uCurrentVM;\n"
	"uniform sampler2D uPreviousVM;\n"
	"uniform mat4 uInverseCurrentVP;\n"
	"uniform mat4 uPreviousVP;\n"
	"uniform float uStrength;\n"
	"uniform float uDepthNear;\n"
	"uniform float uDepthFar;\n"
	"uniform float uDepthTolerance;\n"
	"varying vec2 v_uv;\n"
	"\n"
	"void main()\n"
	"{\n"
	"    vec4 currentColor = texture2D( uCurrent, v_uv );\n"
	"    float currentDepth = texture2D( uCurrentDepth, v_uv ).r;\n"
	"    float currentIsViewmodel = texture2D( uCurrentVM, v_uv ).r;\n"
	"    float previousIsViewmodelAtCurrentUV = texture2D( uPreviousVM, v_uv ).r;\n"
	"    vec2 previousUV = v_uv;\n"
	"    bool historyValid = false;\n"
	"\n"
	"    if( currentIsViewmodel > 0.5 )\n"
	"    {\n"
	"        // Blend weapon history only where the previous frame also had\n"
	"        // weapon coverage at this screen position.\n"
	"        historyValid = previousIsViewmodelAtCurrentUV > 0.01;\n"
	"    }\n"
	"    else if( previousIsViewmodelAtCurrentUV > 0.01 )\n"
	"    {\n"
	"        // Preserve the decaying old weapon silhouette in screen space.\n"
	"        historyValid = true;\n"
	"    }\n"
	"    else\n"
	"    {\n"
	"        float range = max( 0.00001, uDepthFar - uDepthNear );\n"
	"        float currentNdcDepth =\n"
	"            (( currentDepth - uDepthNear ) / range ) * 2.0 - 1.0;\n"
	"\n"
	"        vec4 currentClip = vec4(\n"
	"            v_uv * 2.0 - 1.0, currentNdcDepth, 1.0 );\n"
	"        vec4 worldPosition = uInverseCurrentVP * currentClip;\n"
	"\n"
	"        if( abs( worldPosition.w ) > 0.00001 )\n"
	"        {\n"
	"            worldPosition /= worldPosition.w;\n"
	"            vec4 previousClip = uPreviousVP * worldPosition;\n"
	"\n"
	"            if( previousClip.w > 0.00001 )\n"
	"            {\n"
	"                previousUV =\n"
	"                    previousClip.xy / previousClip.w * 0.5 + 0.5;\n"
	"\n"
	"                float previousNdcDepth =\n"
	"                    previousClip.z / previousClip.w;\n"
	"                float expectedDepth =\n"
	"                    ( previousNdcDepth * 0.5 + 0.5 ) * range + uDepthNear;\n"
	"\n"
	"                bool insideImage =\n"
	"                    previousUV.x >= 0.0 && previousUV.x <= 1.0 &&\n"
	"                    previousUV.y >= 0.0 && previousUV.y <= 1.0;\n"
	"\n"
	"                if( insideImage && expectedDepth >= 0.0 && expectedDepth <= 1.0 )\n"
	"                {\n"
	"                    float previousDepth =\n"
	"                        texture2D( uPreviousDepth, previousUV ).r;\n"
	"\n"
	"                    bool previousWasViewmodel =\n"
	"                        texture2D( uPreviousVM, previousUV ).r > 0.01;\n"
	"\n"
	"                    float tolerance =\n"
	"                        uDepthTolerance * max( 1.0, abs( expectedDepth ));\n"
	"\n"
	"                    historyValid = !previousWasViewmodel &&\n"
	"                        abs( previousDepth - expectedDepth ) <= tolerance;\n"
	"                }\n"
	"            }\n"
	"        }\n"
	"    }\n"
	"\n"
	"    vec4 previousColor = currentColor;\n"
	"    if( historyValid )\n"
	"        previousColor = texture2D( uHistory, previousUV );\n"
	"\n"
	"    gl_FragColor = mix( currentColor, previousColor, uStrength );\n"
	"}\n";

static GLuint GL_CompileTemporalShader( GLenum type, const char *source )
{
	GLuint shader = pglCreateShaderObjectARB( type );
	if( !shader )
		return 0;

	const GLcharARB *shaderSource = (const GLcharARB *)source;
	pglShaderSourceARB( shader, 1, &shaderSource, NULL );
	pglCompileShaderARB( shader );

	GLint compiled = 0;
	pglGetObjectParameterivARB(
		shader, GL_OBJECT_COMPILE_STATUS_ARB, &compiled );

	if( !compiled )
	{
		GLint logLength = 0;
		pglGetObjectParameterivARB(
			shader, GL_OBJECT_INFO_LOG_LENGTH_ARB, &logLength );

		if( logLength > 1 )
		{
			char log[2048] = { 0 };
			GLsizei written = 0;
			pglGetInfoLogARB(
				shader, sizeof( log ) - 1, &written, (GLcharARB *)log );
			gEngfuncs.Con_Printf(
				S_WARN "Temporal reprojection shader compile error:\n%s\n", log );
		}

		pglDeleteObjectARB( shader );
		return 0;
	}

	return shader;
}

static void GL_FreeTemporalProgram( void )
{
	if( s_temporalProgram && GL_Support( GL_SHADER_OBJECTS_EXT ))
		pglDeleteObjectARB( s_temporalProgram );

	s_temporalProgram = 0;
	s_temporalLocCurrent = -1;
	s_temporalLocHistory = -1;
	s_temporalLocCurrentDepth = -1;
	s_temporalLocPreviousDepth = -1;
	s_temporalLocInverseCurrent = -1;
	s_temporalLocPreviousVP = -1;
	s_temporalLocStrength = -1;
	s_temporalLocCurrentVM = -1;
	s_temporalLocPreviousVM = -1;
	s_temporalLocDepthNear = -1;
	s_temporalLocDepthFar = -1;
	s_temporalLocDepthTolerance = -1;
}

static qboolean GL_EnsureTemporalProgram( void )
{
	if( s_temporalProgram )
		return true;

	if( !GL_Support( GL_SHADER_OBJECTS_EXT ) ||
		!GL_Support( GL_SHADER_GLSL100_EXT ) ||
		glConfig.max_teximage_units < 6 )
		return false;

	GLuint vertexShader =
		GL_CompileTemporalShader( GL_VERTEX_SHADER_ARB, s_temporalVertexShader );
	if( !vertexShader )
		return false;

	GLuint fragmentShader =
		GL_CompileTemporalShader( GL_FRAGMENT_SHADER_ARB, s_temporalFragmentShader );
	if( !fragmentShader )
	{
		pglDeleteObjectARB( vertexShader );
		return false;
	}

	GLuint program = pglCreateProgramObjectARB();
	if( !program )
	{
		pglDeleteObjectARB( vertexShader );
		pglDeleteObjectARB( fragmentShader );
		return false;
	}

	pglAttachObjectARB( program, vertexShader );
	pglAttachObjectARB( program, fragmentShader );
	pglLinkProgramARB( program );

	pglDeleteObjectARB( vertexShader );
	pglDeleteObjectARB( fragmentShader );

	GLint linked = 0;
	pglGetObjectParameterivARB(
		program, GL_OBJECT_LINK_STATUS_ARB, &linked );

	if( !linked )
	{
		GLint logLength = 0;
		pglGetObjectParameterivARB(
			program, GL_OBJECT_INFO_LOG_LENGTH_ARB, &logLength );

		if( logLength > 1 )
		{
			char log[2048] = { 0 };
			GLsizei written = 0;
			pglGetInfoLogARB(
				program, sizeof( log ) - 1, &written, (GLcharARB *)log );
			gEngfuncs.Con_Printf(
				S_WARN "Temporal reprojection program link error:\n%s\n", log );
		}

		pglDeleteObjectARB( program );
		return false;
	}

	s_temporalProgram = program;

	s_temporalLocCurrent =
		pglGetUniformLocationARB( program, "uCurrent" );
	s_temporalLocHistory =
		pglGetUniformLocationARB( program, "uHistory" );
	s_temporalLocCurrentDepth =
		pglGetUniformLocationARB( program, "uCurrentDepth" );
	s_temporalLocPreviousDepth =
		pglGetUniformLocationARB( program, "uPreviousDepth" );
	s_temporalLocInverseCurrent =
		pglGetUniformLocationARB( program, "uInverseCurrentVP" );
	s_temporalLocPreviousVP =
		pglGetUniformLocationARB( program, "uPreviousVP" );
	s_temporalLocStrength =
		pglGetUniformLocationARB( program, "uStrength" );
	s_temporalLocCurrentVM =
		pglGetUniformLocationARB( program, "uCurrentVM" );
	s_temporalLocPreviousVM =
		pglGetUniformLocationARB( program, "uPreviousVM" );
	s_temporalLocDepthNear =
		pglGetUniformLocationARB( program, "uDepthNear" );
	s_temporalLocDepthFar =
		pglGetUniformLocationARB( program, "uDepthFar" );
	s_temporalLocDepthTolerance =
		pglGetUniformLocationARB( program, "uDepthTolerance" );

	if( s_temporalLocCurrent < 0 || s_temporalLocHistory < 0 ||
		s_temporalLocCurrentDepth < 0 || s_temporalLocPreviousDepth < 0 ||
		s_temporalLocInverseCurrent < 0 || s_temporalLocPreviousVP < 0 ||
		s_temporalLocStrength < 0 || s_temporalLocCurrentVM < 0 ||
		s_temporalLocPreviousVM < 0 || s_temporalLocDepthNear < 0 ||
		s_temporalLocDepthFar < 0 || s_temporalLocDepthTolerance < 0 )
	{
		GL_FreeTemporalProgram();
		return false;
	}

	return true;
}

qboolean GL_BeginTemporalViewModelMask( void )
{
#if XASH_GLES
	return false;
#else
	if( r_temporal_feedback.value <= 0.0001f || !GL_RenderTargetsActive() ||
		FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP | RF_DRAW_OVERVIEW ) ||
		!glState.stencilEnabled || glConfig.stencil_bits < 1 ||
		!tr.targets.scene.fbo || !tr.targets.scene.depth ||
		tr.targets.msaa.fbo || !tr.targets.viewmodel_mask.fbo )
		return false;

	// The scene's packed depth/stencil buffer is shared by the mask FBO.
	// Mark only bit zero; the shadow overlay has already completed.
	GL_BindSceneTarget();
	pglPushAttrib( GL_ENABLE_BIT | GL_STENCIL_BUFFER_BIT );
	pglEnable( GL_STENCIL_TEST );
	pglStencilMask( TEMPORAL_VIEWMODEL_STENCIL_BIT );
	pglPushAttrib( GL_SCISSOR_BIT );
	pglDisable( GL_SCISSOR_TEST );
	pglClearStencil( 0 );
	pglClear( GL_STENCIL_BUFFER_BIT );
	pglPopAttrib();
	pglStencilFunc( GL_ALWAYS, 1, TEMPORAL_VIEWMODEL_STENCIL_BIT );
	pglStencilOp( GL_KEEP, GL_KEEP, GL_REPLACE );
	return true;
#endif
}


void GL_EndTemporalViewModelMask( qboolean active )
{
#if !XASH_GLES
	if( active )
		pglPopAttrib();
#else
	(void)active;
#endif
}


static qboolean GL_CaptureTemporalViewModelMask( void )
{
#if XASH_GLES
	return false;
#else
	gl_rendertarget_t *scene = &tr.targets.scene;
	gl_rendertarget_t *mask = &tr.targets.viewmodel_mask;

	if( !scene->depth || !mask->fbo || !mask->texnum ||
		!tr.targets.viewmodel_mask_history.fbo )
		return false;

	/* TEMPORAL_MASK_INTERNAL_DIAGNOSTIC_V6 */
	GL_TemporalDebugDrainErrors( "mask capture entry", 1u << 14 );
	// The viewmodel was marked into the scene stencil buffer during its
	// original draw. Render that bit into a texture with no model redraw.
	GL_CleanupAllTextureUnits();
	GL_TemporalDebugDrainErrors( "mask after initial texture cleanup", 1u << 14 );
	GL_SelectTexture( XASH_TEXTURE0 );
	GL_TemporalDebugDrainErrors( "mask after selecting texture unit zero", 1u << 14 );
	pglBindFramebuffer( GL_FRAMEBUFFER, mask->fbo );
	GL_TemporalDebugDrainErrors( "mask after binding mask framebuffer", 1u << 14 );

	GLint oldMatrixMode = GL_MODELVIEW;
	pglGetIntegerv( GL_MATRIX_MODE, &oldMatrixMode );
	pglPushAttrib( GL_ALL_ATTRIB_BITS );
	GL_TemporalDebugDrainErrors( "mask after pushing attributes", 1u << 14 );
	pglViewport( 0, 0, mask->width, mask->height );

	pglMatrixMode( GL_PROJECTION );
	pglPushMatrix();
	pglLoadIdentity();
	pglMatrixMode( GL_MODELVIEW );
	pglPushMatrix();
	pglLoadIdentity();
	GL_TemporalDebugDrainErrors( "mask after matrix setup", 1u << 14 );

	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglDisable( GL_CULL_FACE );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	pglClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
	pglClear( GL_COLOR_BUFFER_BIT );
	GL_TemporalDebugDrainErrors( "mask after color clear", 1u << 14 );
	pglDisable( GL_STENCIL_TEST );
	GL_TemporalDebugDrainErrors( "mask before history accumulation", 1u << 14 );

		/* TEMPORAL_MASK_PROGRAM_ORDER_TEST_V8_1: keep fixed-function history quad out of any scene shader program. */
	pglUseProgramObjectARB( 0 );

	// Keep this texture as the current frame's viewmodel coverage only.
	// The previous frame's mask lives in viewmodel_mask_history. Accumulating
	// old coverage here would misclassify old weapon positions as current
	// viewmodel pixels in the reprojection shader.

	pglEnable( GL_STENCIL_TEST );
	pglStencilMask( 0 );
	pglStencilFunc( GL_EQUAL, 1, TEMPORAL_VIEWMODEL_STENCIL_BIT );
	pglStencilOp( GL_KEEP, GL_KEEP, GL_KEEP );
	GL_TemporalDebugDrainErrors( "mask after stencil test setup", 1u << 14 );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	pglBegin( GL_QUADS );
		pglVertex2f( -1.0f, -1.0f );
		pglVertex2f(  1.0f, -1.0f );
		pglVertex2f(  1.0f,  1.0f );
		pglVertex2f( -1.0f,  1.0f );
	pglEnd();
	GL_TemporalDebugDrainErrors( "mask after stencil extraction quad", 1u << 14 );

	// One-shot readback: determine whether the stencil extraction actually
	// produced viewmodel coverage before changing reprojection behavior.
	static qboolean temporalMaskCoverageReported = false;
	if( !temporalMaskCoverageReported &&
		r_temporal_feedback.value > 0.0001f )
	{
		size_t pixelCount = (size_t)mask->width * (size_t)mask->height;
		byte *pixels = (byte *)malloc( pixelCount * 4 );
		if( pixels )
		{
			unsigned int coveredPixels = 0;
			pglReadPixels(
				0, 0, mask->width, mask->height,
				GL_RGBA, GL_UNSIGNED_BYTE, pixels );
			GLenum readError = pglGetError();
			if( readError == GL_NO_ERROR )
			{
				for( size_t i = 0; i < pixelCount; i++ )
				{
					if( pixels[i * 4] > 127 )
						coveredPixels++;
				}
				gEngfuncs.Con_Printf(
					S_WARN "Temporal mask readback: %u/%zu pixels covered (%.3f%%)\n",
					coveredPixels, pixelCount,
					pixelCount ? (100.0 * coveredPixels / pixelCount) : 0.0 );
				temporalMaskCoverageReported = true;
			}
			else
			{
				gEngfuncs.Con_Printf(
					S_WARN "Temporal mask readback failed: GL error 0x%x\n",
					(unsigned int)readError );
			}
			free( pixels );
		}
		else
		{
			gEngfuncs.Con_Printf(
				S_WARN "Temporal mask readback failed: couldn't allocate %zu bytes\n",
				pixelCount * 4 );
		}
	}

	pglMatrixMode( GL_MODELVIEW );
	pglPopMatrix();
	pglMatrixMode( GL_PROJECTION );
	pglPopMatrix();
	pglPopAttrib();
	pglMatrixMode( oldMatrixMode );
	GL_TemporalDebugDrainErrors( "mask after matrix and attribute restoration", 1u << 14 );
	// GL_Bind updated the renderer's texture cache inside the pushed state;
	// reconcile it after attrib restoration before normal rendering resumes.
	GL_CleanupAllTextureUnits();
	GL_TemporalDebugDrainErrors( "mask after final texture cleanup", 1u << 14 );
	GL_SelectTexture( XASH_TEXTURE0 );

	// Return to the scene target before the color resolve. The shared stencil
	// attachment remains untouched by this extraction pass.
	pglBindFramebuffer( GL_FRAMEBUFFER, scene->fbo );
	GL_TemporalDebugDrainErrors( "mask after restoring scene framebuffer", 1u << 14 );
	return true;
#endif
}


qboolean GL_CaptureTemporalDepth( void )
{
	gl_rendertarget_t *scene = &tr.targets.scene;

	// Reset first so a failed or skipped capture can never reuse last frame's depth.
	tr.targets.temporal_depth_valid = false;

	if( r_temporal_feedback.value <= 0.0001f ||
		FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP | RF_DRAW_OVERVIEW | RF_ONLY_CLIENTDRAW ))
		return false;

	// Depth copying from a multisampled target is not used by this pass.
	if( !scene->fbo || tr.targets.msaa.fbo ||
		!tr.targets.depth_current ||
		!glState.sceneTargetDrawn ||
		scene->width != tr.targets.depth_width ||
		scene->height != tr.targets.depth_height )
		return false;

	pglBindFramebuffer( GL_FRAMEBUFFER, scene->fbo );

	GL_SelectTexture( XASH_TEXTURE0 );
	pglBindTexture( GL_TEXTURE_2D, tr.targets.depth_current );

	pglCopyTexSubImage2D(
		GL_TEXTURE_2D, 0, 0, 0, 0, 0,
		scene->width, scene->height );

	// The raw texture binding is not an engine texture-pool index.
	glState.currentTextures[glState.activeTMU] = 0;
	tr.targets.temporal_depth_valid = true;
	GL_TemporalDebugDrainErrors( "pre-viewmodel world depth capture", 1u << 1 );

	return true;
}

/* TEMPORAL_GL_ERROR_STAGES_V5: temporary GL error-queue probes. */
static void GL_TemporalDebugDrainErrors( const char *stage, unsigned int stageBit )
{
        static unsigned int reportedStages;
        GLenum error;
        GLenum firstError = GL_NO_ERROR;
        int drained = 0;

        while( drained < 32 && ( error = pglGetError() ) != GL_NO_ERROR )
        {
                if( firstError == GL_NO_ERROR )
                        firstError = error;
                drained++;
        }

        if( firstError != GL_NO_ERROR && !( reportedStages & stageBit ))
        {
                reportedStages |= stageBit;
                gEngfuncs.Con_Printf(
                        S_WARN "Temporal GL probe [%s]: %s (0x%x), drained=%d\n",
                        stage, GL_ErrorString( firstError ), (unsigned int)firstError, drained );
        }
}

static void GL_DrawTemporalReprojection(
	int width, int height, float strength )
{
	const gl_rendertarget_t *source = &tr.targets.feedback_source;
	const gl_rendertarget_t *history = &tr.targets.history;

	matrix4x4 inverseCurrent;
	GLfloat inverseCurrentArray[16];
	GLfloat previousArray[16];

	Matrix4x4_Invert_Full(
		inverseCurrent, RI.worldviewProjectionMatrix );
	Matrix4x4_ToArrayFloatGL( inverseCurrent, inverseCurrentArray );
	Matrix4x4_ToArrayFloatGL(
		tr.targets.previous_view_projection, previousArray );

	GLint oldCull = glState.faceCull;

	pglViewport( 0, 0, width, height );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_DEPTH_TEST );
	pglDisable( GL_STENCIL_TEST );
	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglDepthMask( GL_FALSE );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	GL_Cull( GL_NONE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );

	GL_CleanupAllTextureUnits();

	GL_Bind( XASH_TEXTURE0, source->texnum );
	GL_Bind( XASH_TEXTURE0 + 1, history->texnum );

	GL_SelectTexture( XASH_TEXTURE0 + 2 );
	pglEnable( GL_TEXTURE_2D );
	pglBindTexture( GL_TEXTURE_2D, tr.targets.depth_current );
	glState.currentTextures[glState.activeTMU] = 0;
	glState.currentTextureTargets[glState.activeTMU] = GL_TEXTURE_2D;

	GL_SelectTexture( XASH_TEXTURE0 + 3 );
	pglEnable( GL_TEXTURE_2D );
	pglBindTexture( GL_TEXTURE_2D, tr.targets.depth_history );
	glState.currentTextures[glState.activeTMU] = 0;
	glState.currentTextureTargets[glState.activeTMU] = GL_TEXTURE_2D;

	GL_Bind( XASH_TEXTURE0 + 4, tr.targets.viewmodel_mask.texnum );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	GL_Bind( XASH_TEXTURE0 + 5, tr.targets.viewmodel_mask_history.texnum );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );

	/* TEMPORAL_PROGRAM_BIND_DIAGNOSTIC_V2: one-shot binding/link probe */
	static qboolean temporalProgramBindDiagnosticPrinted = false;
	if( !temporalProgramBindDiagnosticPrinted )
	{
		GLenum temporalPreError = pglGetError();
		GLint temporalLinkedBefore = 0;
		GLint temporalCurrentBefore = 0;
		pglGetObjectParameterivARB( s_temporalProgram, GL_OBJECT_LINK_STATUS_ARB, &temporalLinkedBefore );
		pglGetIntegerv( 0x8B8D, &temporalCurrentBefore ); /* GL_CURRENT_PROGRAM */
		GLenum temporalQueryError = pglGetError();
		gEngfuncs.Con_Printf( S_WARN "Temporal bind diag BEFORE: handle=%u linked=%d current=%d preError=0x%x queryError=0x%x\n",
			(unsigned int)s_temporalProgram, temporalLinkedBefore, temporalCurrentBefore,
			(unsigned int)temporalPreError, (unsigned int)temporalQueryError );
	}
	pglUseProgramObjectARB( s_temporalProgram );
	if( !temporalProgramBindDiagnosticPrinted )
	{
		GLint temporalLinkedAfter = 0;
		GLint temporalCurrentAfter = 0;
		pglGetIntegerv( 0x8B8D, &temporalCurrentAfter ); /* GL_CURRENT_PROGRAM */
		pglGetObjectParameterivARB( s_temporalProgram, GL_OBJECT_LINK_STATUS_ARB, &temporalLinkedAfter );
		GLenum temporalBindError = pglGetError();
		gEngfuncs.Con_Printf( S_WARN "Temporal bind diag AFTER: handle=%u linked=%d current=%d bindError=0x%x\n",
			(unsigned int)s_temporalProgram, temporalLinkedAfter, temporalCurrentAfter,
			(unsigned int)temporalBindError );
	}

	pglUniform1iARB( s_temporalLocCurrent, 0 );
	if( !temporalProgramBindDiagnosticPrinted )
	{
		GLenum temporalFirstUniformError = pglGetError();
		gEngfuncs.Con_Printf( S_WARN "Temporal bind diag FIRST uniform: location=%d error=0x%x\n",
			s_temporalLocCurrent, (unsigned int)temporalFirstUniformError );
		temporalProgramBindDiagnosticPrinted = true;
	}
	pglUniform1iARB( s_temporalLocHistory, 1 );
	pglUniform1iARB( s_temporalLocCurrentDepth, 2 );
	pglUniform1iARB( s_temporalLocPreviousDepth, 3 );
	pglUniform1iARB( s_temporalLocCurrentVM, 4 );
	pglUniform1iARB( s_temporalLocPreviousVM, 5 );
	GL_TemporalDebugDrainErrors( "sampler uniform uploads", 1u << 7 );

	pglUniformMatrix4fvARB(
		s_temporalLocInverseCurrent, 1, GL_FALSE, inverseCurrentArray );
	pglUniformMatrix4fvARB(
		s_temporalLocPreviousVP, 1, GL_FALSE, previousArray );
		GL_TemporalDebugDrainErrors( "matrix uniform uploads", 1u << 8 );

	pglUniform1fARB( s_temporalLocStrength, strength );
	pglUniform1fARB( s_temporalLocDepthNear, gldepthmin );
	pglUniform1fARB( s_temporalLocDepthFar, gldepthmax );
	pglUniform1fARB( s_temporalLocDepthTolerance, 0.015f );
	GL_TemporalDebugDrainErrors( "scalar uniform uploads", 1u << 9 );

	pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 1.0f ); pglVertex2f( -1.0f,  1.0f );
		pglTexCoord2f( 1.0f, 1.0f ); pglVertex2f(  1.0f,  1.0f );
		pglTexCoord2f( 1.0f, 0.0f ); pglVertex2f(  1.0f, -1.0f );
		pglTexCoord2f( 0.0f, 0.0f ); pglVertex2f( -1.0f, -1.0f );
	pglEnd();
	GL_TemporalDebugDrainErrors( "fullscreen draw", 1u << 10 );
		pglUseProgramObjectARB( 0 );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );

	pglDepthMask( GL_TRUE );
	pglEnable( GL_DEPTH_TEST );
	pglDisable( GL_BLEND );
	pglDisable( GL_ALPHA_TEST );
	GL_Cull( oldCull );
	GL_TemporalDebugDrainErrors( "draw cleanup", 1u << 11 );
}


/*
================
GL_BindSceneTarget

binds the surface 3D passes draw into
================
*/
void GL_BindSceneTarget( void )
{
	if( !GL_RenderTargetsActive( ))
		return;

	if( tr.targets.msaa.fbo )
		pglBindFramebuffer( GL_FRAMEBUFFER, tr.targets.msaa.fbo );
	else
		pglBindFramebuffer( GL_FRAMEBUFFER, tr.targets.scene.fbo );

	glState.sceneTargetDrawn = true;
}

/*
================
GL_BindWindowTarget

binds the window framebuffer for passes that read back their result, like cubemap shots
================
*/
void GL_BindWindowTarget( void )
{
	if( !GL_RenderTargetsActive( ))
		return;

	pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
}


static void GL_ApplyTemporalFeedbackPass( void )
{
	const gl_rendertarget_t *screen = &tr.targets.screen;
	gl_rendertarget_t *history = &tr.targets.history;
	gl_rendertarget_t *source = &tr.targets.feedback_source;
	float strength = bound( 0.0f, r_temporal_feedback.value, 0.80f );

	if( !screen->fbo || !history->fbo || !history->texnum ||
			!source->fbo || !source->texnum ||
			!tr.targets.viewmodel_mask.fbo || !tr.targets.viewmodel_mask.texnum ||
			!tr.targets.viewmodel_mask_history.fbo || !tr.targets.viewmodel_mask_history.texnum ||
			!tr.targets.depth_current || !tr.targets.depth_history ||
		strength <= 0.0001f || tr.targets.history_failed )
		return;

	if( !GL_EnsureTemporalProgram() )
	{
		tr.targets.history_failed = true;
		gEngfuncs.Con_Printf(
			S_WARN "Temporal reprojection: shader initialization failed\n" );
		return;
	}

	GL_TemporalDebugDrainErrors( "shader initialization", 1u << 5 );
	// Snapshot the current composed image before writing the new result.
	GL_BlitTarget(
		screen, source->fbo, 0, 0,
		screen->width, screen->height, GL_NEAREST );
		GL_TemporalDebugDrainErrors( "source snapshot blit", 1u << 6 );

	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );

	// First valid frame establishes matching color, depth and matrices.
	if( !tr.targets.history_valid ||
		!tr.targets.previous_view_projection_valid )
	{
		GL_BlitTarget(
			source, history->fbo, 0, 0,
			screen->width, screen->height, GL_NEAREST );

		Matrix4x4_Copy(
			tr.targets.previous_view_projection,
			RI.worldviewProjectionMatrix );

		tr.targets.previous_view_projection_valid = true;
		tr.targets.history_valid = true;

		GL_BlitTarget(
			&tr.targets.viewmodel_mask,
			tr.targets.viewmodel_mask_history.fbo, 0, 0,
			tr.targets.viewmodel_mask.width,
			tr.targets.viewmodel_mask.height, GL_NEAREST );

		GLuint temporary = tr.targets.depth_history;
		tr.targets.depth_history = tr.targets.depth_current;
		tr.targets.depth_current = temporary;

		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
		return;
	}

	GL_DrawTemporalReprojection(
		screen->width, screen->height, strength );
	GL_TemporalDebugDrainErrors( "reprojection draw return", 1u << 12 );

	// Store the newly composited color and corresponding depth history.
	GL_BlitTarget(
		screen, history->fbo, 0, 0,
		screen->width, screen->height, GL_NEAREST );

	GL_BlitTarget(
		&tr.targets.viewmodel_mask,
		tr.targets.viewmodel_mask_history.fbo, 0, 0,
		tr.targets.viewmodel_mask.width,
		tr.targets.viewmodel_mask.height, GL_NEAREST );

	Matrix4x4_Copy(
		tr.targets.previous_view_projection,
		RI.worldviewProjectionMatrix );

	tr.targets.previous_view_projection_valid = true;

	GLuint temporary = tr.targets.depth_history;
	tr.targets.depth_history = tr.targets.depth_current;
	tr.targets.depth_current = temporary;

	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	GL_TemporalDebugDrainErrors( "history update and final framebuffer bind", 1u << 13 );
}

/*
================
GL_BindScreenTarget

resolves and upscales the scene into the screen target if it was drawn this frame,
then binds the screen target for 2D drawing
================
*/
void GL_BindScreenTarget( void )
{
	const gl_rendertarget_t *screen = &tr.targets.screen;

	if( !GL_RenderTargetsActive( ))
		return;

	if( glState.sceneTargetDrawn )
	{
		GLint filter = gl_fbo_nearest.value ? GL_NEAREST : GL_LINEAR;

		if( tr.targets.msaa.fbo )
			GL_BlitTarget( &tr.targets.msaa, tr.targets.scene.fbo, 0, 0, tr.targets.scene.width, tr.targets.scene.height, GL_NEAREST );

		qboolean hdrResolved = false;
#if !XASH_GL_STATIC
		if( tr.targets.hdr_active && !tr.targets.hdr_failed &&
			!FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP | RF_ONLY_CLIENTDRAW | RF_DRAW_OVERVIEW ))
		{
			hdrResolved = GL_RenderHDRToScreen();
			if( !hdrResolved )
			{
				tr.targets.hdr_failed = true;
				gEngfuncs.Con_Printf( S_WARN "HDR: tone-map shader failed; disabling HDR and rebuilding in LDR\n" );
			}
		}
#endif
		if( !hdrResolved )
		{
			if( tr.targets.hdr_active )
			{
				pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
				GL_DrawTargetQuad( &tr.targets.scene, 0, 0, screen->width, screen->height, filter, 1.0f );
			}
			else if( GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
			{
				GL_BlitTarget( &tr.targets.scene, screen->fbo, 0, 0, screen->width, screen->height, filter );
			}
			else
			{
				pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
				GL_DrawTargetQuad( &tr.targets.scene, 0, 0, screen->width, screen->height, filter, 1.0f );
			}
		}

		glState.sceneTargetDrawn = false;

	}

	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
}

/*
================
GL_ApplyTemporalFeedback

Resolve the finished scene and apply temporal history once
after all 3D elements, including the first-person viewmodel.
================
*/
void GL_ApplyTemporalFeedback( void )
{
	const gl_rendertarget_t *screen = &tr.targets.screen;
	gl_rendertarget_t *history = &tr.targets.history;
	float strength = bound( 0.0f, r_temporal_feedback.value, 0.95f );

	if( !GL_RenderTargetsActive() ||
		FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP | RF_ONLY_CLIENTDRAW | RF_DRAW_OVERVIEW ))
		return;

	// Resolve the complete 3D image first. R_RenderFrame calls this only after
	// R_RenderScene has drawn the world, entities, water and first-person weapon.
	GL_BindScreenTarget();

#if !XASH_GL_STATIC
	if( GL_PostFXCombineAvailable() &&
		( s_postfxBloomPrepared ||
			( strength > 0.0001f && GL_PostFXFilmGrainEnabled() )))
	{
		if( GL_ApplyCombinedPostFX( strength ))
			return;
	}
#endif

	// If combined-shader initialization failed, preserve the deferred bloom pass.
	if( s_postfxBloomPrepared )
	{
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
		GL_DrawBloomComposite(
			&tr.targets.bloom[0], screen->width, screen->height,
			s_postfxBloomIntensity );
		s_postfxBloomPrepared = false;
		s_postfxBloomIntensity = 0.0f;
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	}

	if( strength <= 0.0001f || tr.targets.history_failed ||
		!history->fbo || !history->texnum )
		return;

	// Seed history with the first complete frame. There is no valid previous
	// image yet, so the first frame must remain unchanged.
	if( !tr.targets.history_valid )
	{
		GL_BlitTarget(
			screen, history->fbo, 0, 0,
			screen->width, screen->height, GL_NEAREST );
		tr.targets.history_valid = true;
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
		return;
	}

	// Screen-space temporal feedback blends the previous completed frame over the
	// current one at unchanged screen UVs.
	// No depth reconstruction, camera reprojection, entity classification,
	// or viewmodel stencil mask is involved.
	GLint oldCull = glState.faceCull;

	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_STENCIL_TEST );
	/*
	 * The non-static GL2 shim owns its active-program cache. Resetting the
	 * program directly here would desynchronize that cache before the
	 * fullscreen quad is submitted through GL_DrawTargetQuad.
	 */
#if XASH_GL_STATIC
	if( GL_Support( GL_SHADER_OBJECTS_EXT ))
		pglUseProgramObjectARB( 0 );
#endif

	GL_DrawTargetQuad(
		history, 0, 0,
		screen->width, screen->height,
		gl_fbo_nearest.value ? GL_NEAREST : GL_LINEAR,
		strength );

	// GL_DrawTargetQuad uses a fullscreen fixed-function pass. Restore the
	// normal 3D defaults before the engine continues into its 2D interface.
	GL_Cull( oldCull );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );

	// Save the newly composited frame, so the effect feeds back recursively
	// just like UpdateBlur() copying BackBuffer() after RenderWorld2().
	GL_BlitTarget(
		screen, history->fbo, 0, 0,
		screen->width, screen->height, GL_NEAREST );
	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
}

/*
================
GL_DrawClassicDOFOverlay

Draw one captured-image copy at a fixed depth-buffer position.
The depth test leaves surfaces in front of the overlay plane untouched.
================
*/
static void GL_DrawClassicDOFOverlay(
	int width,
	int height,
	float offsetX,
	float offsetY,
	float alpha,
	float depthValue )
{
	float depth = bound( 0.0f, depthValue, 65536.0f ) / 65536.0f;

	pglDepthRange( depth, depth );

	pglColor4f( 1.0f, 1.0f, 1.0f, bound( 0.0f, alpha, 1.0f ));

	pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 1.0f );
		pglVertex2f( offsetX, offsetY );

		pglTexCoord2f( 1.0f, 1.0f );
		pglVertex2f( width + offsetX, offsetY );

		pglTexCoord2f( 1.0f, 0.0f );
		pglVertex2f( width + offsetX, height + offsetY );

		pglTexCoord2f( 0.0f, 0.0f );
		pglVertex2f( offsetX, height + offsetY );
	pglEnd();
}


#if XASH_GL_STATIC
static const char s_filmGrainVertexShader[] =
	"#version 120\n"
	"varying vec2 vTexCoord;\n"
	"void main()\n"
	"{\n"
	"    gl_Position = ftransform();\n"
	"    vTexCoord = gl_MultiTexCoord0.st;\n"
	"}\n";

static const char s_filmGrainFragmentShader[] =
	"#version 120\n"
	"uniform sampler2D uScene;\n"
	"uniform float uFilmGrainStrength;\n"
"uniform float uFilmGrainSoftness;\n"
	"uniform float uFilmGrainFrame;\n"
	"varying vec2 vTexCoord;\n"
	"float FilmGrainHash(vec2 p, float frame)\n"
	"{\n"
	"    vec3 p3 = fract(vec3(p.xyx) * vec3(0.1031, 0.1030, 0.0973) +\n"
	"                    frame * vec3(0.754877666, 0.569840296, 0.438289));\n"
	"    p3 += dot(p3, p3.yzx + 33.33);\n"
	"    return fract((p3.x + p3.y) * p3.z);\n"
	"}\n"
	"\n"
	"float FilmGrainGaussian(vec2 p, float frame, vec2 seed)\n"
	"{\n"
	"    float sum = 0.0;\n"
	"    sum += FilmGrainHash(p + seed + vec2(0.0, 0.0), frame);\n"
	"    sum += FilmGrainHash(p + seed + vec2(19.19, 73.71), frame);\n"
	"    sum += FilmGrainHash(p + seed + vec2(113.17, 27.41), frame);\n"
	"    sum += FilmGrainHash(p + seed + vec2(71.83, 149.29), frame);\n"
	"    return (sum - 2.0) * 1.7320508;\n"
	"}\n"
	"\n"
	"float FilmGrainValueNoise(vec2 p, float frame, vec2 seed)\n"
	"{\n"
	"    vec2 cell = floor(p);\n"
	"    vec2 f = fract(p);\n"
	"    f = f * f * (3.0 - 2.0 * f);\n"
	"    float a = FilmGrainHash(cell + seed, frame);\n"
	"    float b = FilmGrainHash(cell + vec2(1.0, 0.0) + seed, frame);\n"
	"    float c = FilmGrainHash(cell + vec2(0.0, 1.0) + seed, frame);\n"
	"    float d = FilmGrainHash(cell + vec2(1.0, 1.0) + seed, frame);\n"
	"    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n"
	"}\n"
	"\n"
	"vec2 FilmGrainRotate(vec2 p, float c, float s)\n"
	"{\n"
	"    return vec2(c * p.x - s * p.y, s * p.x + c * p.y);\n"
	"}\n"
	"\n"
	"float FilmGrainSRGBToLinear(float c)\n"
	"{\n"
	"    if (c <= 0.04045)\n"
	"        return c * (1.0 / 12.92);\n"
	"    return pow((c + 0.055) * (1.0 / 1.055), 2.4);\n"
	"}\n"
	"\n"
	"float FilmGrainLinearToSRGB(float c)\n"
	"{\n"
	"    c = max(c, 0.0);\n"
	"    if (c <= 0.0031308)\n"
	"        return c * 12.92;\n"
	"    return 1.055 * pow(c, 1.0 / 2.4) - 0.055;\n"
	"}\n"
	"\n"
	"vec3 FilmGrainDecodeSRGB(vec3 c)\n"
	"{\n"
	"    return vec3(\n"
	"        FilmGrainSRGBToLinear(c.r),\n"
	"        FilmGrainSRGBToLinear(c.g),\n"
	"        FilmGrainSRGBToLinear(c.b));\n"
	"}\n"
	"\n"
	"vec3 FilmGrainEncodeSRGB(vec3 c)\n"
	"{\n"
	"    return vec3(\n"
	"        FilmGrainLinearToSRGB(c.r),\n"
	"        FilmGrainLinearToSRGB(c.g),\n"
	"        FilmGrainLinearToSRGB(c.b));\n"
	"}\n"
	"void main()\n"
	"{\n"
	"    vec4 sceneColor = texture2D(uScene, vTexCoord);\n"
	"    vec2 pixel = floor(gl_FragCoord.xy);\n"
	"    float frame = mod(uFilmGrainFrame, 4096.0);\n"
	"    vec2 mediumPixel = FilmGrainRotate(pixel, 0.80, 0.60) * 0.25;\n"
	"    vec2 coarsePixel = FilmGrainRotate(pixel, 0.9063078, -0.4226183) * 0.0625;\n"
	"    float fine = FilmGrainGaussian(pixel, frame, vec2(0.0, 0.0));\n"
"    float softness = clamp(uFilmGrainSoftness, 0.0, 1.0);\n"
"    if (softness > 0.0001)\n"
"    {\n"
"        float softScale = mix(1.0, 6.0, softness);\n"
"        vec2 softPixel = FilmGrainRotate(pixel, 0.8660254, 0.5) / softScale;\n"
"        float softFine = (FilmGrainValueNoise(softPixel, frame, vec2(41.17, 93.31)) - 0.5) * 3.4641016;\n"
"        fine = mix(fine, softFine, softness);\n"
"    }\n"
	"    float medium = (FilmGrainValueNoise(mediumPixel, frame, vec2(17.13, 71.77)) - 0.5) * 3.4641016;\n"
	"    float coarse = (FilmGrainValueNoise(coarsePixel, frame, vec2(83.71, 29.37)) - 0.5) * 3.4641016;\n"
	"    float noise = fine * 0.90 + medium * 0.30 + coarse * 0.15;\n"
	"    float densityVariation = noise * (0.060 * uFilmGrainStrength);\n"
	"    float transmission = pow(10.0, -densityVariation);\n"
	"    vec3 linearColor = FilmGrainDecodeSRGB(sceneColor.rgb);\n"
	"    linearColor = clamp(linearColor * transmission, 0.0, 1.0);\n"
	"    vec3 outputColor = FilmGrainEncodeSRGB(linearColor);\n"
	"    gl_FragColor = vec4(outputColor, sceneColor.a);\n"
	"}\n";

static GLuint GL_CompileFilmGrainShader( GLenum type, const char *source )
{
	GLuint shader = pglCreateShaderObjectARB( type );
	if( !shader )
		return 0;

	const GLcharARB *shaderSource = (const GLcharARB *)source;
	pglShaderSourceARB( shader, 1, &shaderSource, NULL );
	pglCompileShaderARB( shader );

	GLint compiled = 0;
	pglGetObjectParameterivARB( shader, GL_OBJECT_COMPILE_STATUS_ARB, &compiled );
	if( !compiled )
	{
		GLint logLength = 0;
		pglGetObjectParameterivARB( shader, GL_OBJECT_INFO_LOG_LENGTH_ARB, &logLength );
		if( logLength > 1 )
		{
			char log[2048] = { 0 };
			GLsizei written = 0;
			pglGetInfoLogARB( shader, sizeof( log ) - 1, &written, (GLcharARB *)log );
			gEngfuncs.Con_Printf( S_WARN "Film grain shader compile error:\\n%s\\n", log );
		}
		pglDeleteObjectARB( shader );
		return 0;
	}

	return shader;
}


static qboolean GL_EnsureFilmGrainProgram( void )
{
	GLuint vertexShader;
	GLuint fragmentShader;
	GLuint program;
	GLint linked = 0;

	if( s_filmGrainFailed )
		return false;
	if( s_filmGrainProgram )
		return true;

	if( !GL_Support( GL_SHADER_OBJECTS_EXT ) || !GL_Support( GL_SHADER_GLSL100_EXT ))
	{
		gEngfuncs.Con_Printf( S_WARN "Film grain requires GLSL support\\n" );
		s_filmGrainFailed = true;
		return false;
	}

	vertexShader = GL_CompileFilmGrainShader( GL_VERTEX_SHADER_ARB, s_filmGrainVertexShader );
	if( !vertexShader )
	{
		s_filmGrainFailed = true;
		return false;
	}

	fragmentShader = GL_CompileFilmGrainShader( GL_FRAGMENT_SHADER_ARB, s_filmGrainFragmentShader );
	if( !fragmentShader )
	{
		pglDeleteObjectARB( vertexShader );
		s_filmGrainFailed = true;
		return false;
	}

	program = pglCreateProgramObjectARB();
	if( !program )
	{
		pglDeleteObjectARB( vertexShader );
		pglDeleteObjectARB( fragmentShader );
		s_filmGrainFailed = true;
		return false;
	}

	pglAttachObjectARB( program, vertexShader );
	pglAttachObjectARB( program, fragmentShader );
	pglLinkProgramARB( program );
	pglDeleteObjectARB( vertexShader );
	pglDeleteObjectARB( fragmentShader );
	pglGetObjectParameterivARB( program, GL_OBJECT_LINK_STATUS_ARB, &linked );

	if( !linked )
	{
		GLint logLength = 0;
		pglGetObjectParameterivARB( program, GL_OBJECT_INFO_LOG_LENGTH_ARB, &logLength );
		if( logLength > 1 )
		{
			char log[2048] = { 0 };
			GLsizei written = 0;
			pglGetInfoLogARB( program, sizeof( log ) - 1, &written, (GLcharARB *)log );
			gEngfuncs.Con_Printf( S_WARN "Film grain program link error:\\n%s\\n", log );
		}
		pglDeleteObjectARB( program );
		s_filmGrainFailed = true;
		return false;
	}

	s_filmGrainProgram = program;
	s_filmGrainLocStrength = pglGetUniformLocationARB( program, "uFilmGrainStrength" );
	s_filmGrainLocSoftness = pglGetUniformLocationARB( program, "uFilmGrainSoftness" );
	s_filmGrainLocFrame = pglGetUniformLocationARB( program, "uFilmGrainFrame" );
	s_filmGrainLocScene = pglGetUniformLocationARB( program, "uScene" );

	if( s_filmGrainLocStrength < 0 || s_filmGrainLocSoftness < 0 || s_filmGrainLocFrame < 0 || s_filmGrainLocScene < 0 )
	{
		pglDeleteObjectARB( program );
		s_filmGrainProgram = 0;
		s_filmGrainFailed = true;
		return false;
	}

	pglUseProgramObjectARB( program );
	pglUniform1iARB( s_filmGrainLocScene, 0 );
	pglUseProgramObjectARB( 0 );

	return true;
}
#endif


/* DarkPlaces-derived bloom shaders and post-process pass. */


#if XASH_GL_STATIC
static const char s_bloomVertexShader[] =
	"#version 120\n"
	"varying vec2 vTexCoord;\n"
	"void main()\n"
	"{\n"
	"    gl_Position = ftransform();\n"
	"    vTexCoord = gl_MultiTexCoord0.st;\n"
	"}\n";

static const char s_bloomFragmentShader[] =
	"#version 120\n"
	"uniform sampler2D uScene;\n"
	"uniform float uBloomThreshold;\n"
	"uniform float uBloomExtract;\n"
	"uniform vec2 uBloomOffset;\n"
	"varying vec2 vTexCoord;\n"
	"void main()\n"
	"{\n"
	"    vec3 bloomColor;\n"
	"    if (uBloomExtract > 0.5)\n"
	"        bloomColor = max(texture2D(uScene, vTexCoord).rgb - vec3(uBloomThreshold), vec3(0.0));\n"
	"    else\n"
	"    {\n"
	"        vec2 offset = uBloomOffset;\n"
	"        bloomColor = texture2D(uScene, vTexCoord).rgb * 0.40;\n"
	"        bloomColor += (texture2D(uScene, vTexCoord + offset).rgb + texture2D(uScene, vTexCoord - offset).rgb) * 0.24;\n"
	"        bloomColor += (texture2D(uScene, vTexCoord + offset * 2.0).rgb + texture2D(uScene, vTexCoord - offset * 2.0).rgb) * 0.06;\n"
	"    }\n"
	"    gl_FragColor = vec4(bloomColor, 1.0);\n"
	"}\n";

static GLuint GL_CompileBloomShader( GLenum type, const char *source )
{
	GLuint shader = pglCreateShaderObjectARB( type );
	if( !shader )
		return 0;

	const GLcharARB *shaderSource = (const GLcharARB *)source;
	pglShaderSourceARB( shader, 1, &shaderSource, NULL );
	pglCompileShaderARB( shader );

	GLint compiled = 0;
	pglGetObjectParameterivARB( shader, GL_OBJECT_COMPILE_STATUS_ARB, &compiled );
	if( !compiled )
	{
		GLint logLength = 0;
		pglGetObjectParameterivARB( shader, GL_OBJECT_INFO_LOG_LENGTH_ARB, &logLength );
		if( logLength > 1 )
		{
			char log[2048] = { 0 };
			GLsizei written = 0;
			pglGetInfoLogARB( shader, sizeof( log ) - 1, &written, (GLcharARB *)log );
			gEngfuncs.Con_Printf( S_WARN "Bloom shader compile error:\n%s\n", log );
		}
		pglDeleteObjectARB( shader );
		return 0;
	}
	return shader;
}

static void GL_FreeBloomProgram( void )
{
	if( s_bloomProgram && GL_Support( GL_SHADER_OBJECTS_EXT ))
		pglDeleteObjectARB( s_bloomProgram );
	s_bloomProgram = 0;
	s_bloomProgramFailed = false;
	s_bloomLocScene = -1;
	s_bloomLocThreshold = -1;
	s_bloomLocExtract = -1;
	s_bloomLocOffset = -1;
}

static qboolean GL_EnsureBloomProgram( void )
{
	if( s_bloomProgram )
		return true;
	if( s_bloomProgramFailed || !GL_Support( GL_SHADER_OBJECTS_EXT ) || !GL_Support( GL_SHADER_GLSL100_EXT ))
	{
		s_bloomProgramFailed = true;
		return false;
	}

	GLuint vertexShader = GL_CompileBloomShader( GL_VERTEX_SHADER_ARB, s_bloomVertexShader );
	if( !vertexShader )
	{
		s_bloomProgramFailed = true;
		return false;
	}
	GLuint fragmentShader = GL_CompileBloomShader( GL_FRAGMENT_SHADER_ARB, s_bloomFragmentShader );
	if( !fragmentShader )
	{
		pglDeleteObjectARB( vertexShader );
		s_bloomProgramFailed = true;
		return false;
	}

	GLuint program = pglCreateProgramObjectARB();
	if( !program )
	{
		pglDeleteObjectARB( vertexShader );
		pglDeleteObjectARB( fragmentShader );
		s_bloomProgramFailed = true;
		return false;
	}
	pglAttachObjectARB( program, vertexShader );
	pglAttachObjectARB( program, fragmentShader );
	pglLinkProgramARB( program );
	pglDeleteObjectARB( vertexShader );
	pglDeleteObjectARB( fragmentShader );

	GLint linked = 0;
	pglGetObjectParameterivARB( program, GL_OBJECT_LINK_STATUS_ARB, &linked );
	if( !linked )
	{
		GLint logLength = 0;
		pglGetObjectParameterivARB( program, GL_OBJECT_INFO_LOG_LENGTH_ARB, &logLength );
		if( logLength > 1 )
		{
			char log[2048] = { 0 };
			GLsizei written = 0;
			pglGetInfoLogARB( program, sizeof( log ) - 1, &written, (GLcharARB *)log );
			gEngfuncs.Con_Printf( S_WARN "Bloom program link error:\n%s\n", log );
		}
		pglDeleteObjectARB( program );
		s_bloomProgramFailed = true;
		return false;
	}

	s_bloomProgram = program;
	s_bloomLocScene = pglGetUniformLocationARB( program, "uScene" );
	s_bloomLocThreshold = pglGetUniformLocationARB( program, "uBloomThreshold" );
	s_bloomLocExtract = pglGetUniformLocationARB( program, "uBloomExtract" );
	s_bloomLocOffset = pglGetUniformLocationARB( program, "uBloomOffset" );
	if( s_bloomLocScene < 0 || s_bloomLocThreshold < 0 || s_bloomLocExtract < 0 || s_bloomLocOffset < 0 )
	{
		GL_FreeBloomProgram();
		s_bloomProgramFailed = true;
		return false;
	}

	pglUseProgramObjectARB( s_bloomProgram );
	pglUniform1iARB( s_bloomLocScene, 0 );
	pglUseProgramObjectARB( 0 );
	return true;
}
#endif

static qboolean GL_SetBloomEffect( qboolean enabled, float threshold, float extract, float offsetX, float offsetY )
{
#if XASH_GL_STATIC
	if( !enabled )
	{
		if( GL_Support( GL_SHADER_OBJECTS_EXT ))
			pglUseProgramObjectARB( 0 );
		return true;
	}
	if( !GL_EnsureBloomProgram() )
		return false;
	pglUseProgramObjectARB( s_bloomProgram );
	pglUniform1fARB( s_bloomLocThreshold, bound( 0.0f, threshold, 1.0f ));
	pglUniform1fARB( s_bloomLocExtract, bound( 0.0f, extract, 1.0f ));
	pglUniform2fARB( s_bloomLocOffset, offsetX, offsetY );
	return true;
#else
	return GL2_SetBloomEffect( enabled, threshold, extract, offsetX, offsetY );
#endif
}

static void GL_DrawBloomComposite( const gl_rendertarget_t *source, int width, int height, float intensity )
{
	if( !source || !source->texnum || intensity <= 0.0001f )
		return;

	GLint oldCull = glState.faceCull;
	pglViewport( 0, 0, width, height );
	matrix4x4 projection, modelview;
	Matrix4x4_CreateOrtho( projection, 0, width, height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( projection );
	Matrix4x4_LoadIdentity( modelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( modelview );

	GL_Cull( GL_NONE );
	pglDisable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglDisable( GL_STENCIL_TEST );
	pglDisable( GL_SCISSOR_TEST );
	pglEnable( GL_BLEND );
	pglBlendFunc( GL_ONE, GL_ONE );
	pglColor4f( intensity, intensity, intensity, 1.0f );

	GL_Bind( XASH_TEXTURE0, source->texnum );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 1.0f ); pglVertex2f( 0.0f, 0.0f );
		pglTexCoord2f( 1.0f, 1.0f ); pglVertex2f( width, 0.0f );
		pglTexCoord2f( 1.0f, 0.0f ); pglVertex2f( width, height );
		pglTexCoord2f( 0.0f, 0.0f ); pglVertex2f( 0.0f, height );
	pglEnd();

	pglDisable( GL_BLEND );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	GL_Cull( oldCull );
	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );
}


static qboolean GL_PostFXCombineAvailable( void )
{
#if !XASH_GL_STATIC
	const qboolean temporalWanted = r_temporal_feedback.value > 0.0001f;
	return r_postfx_combine.value > 0.0001f &&
		glConfig.max_teximage_units >= 3 &&
		(!temporalWanted ||
			(!tr.targets.history_failed && tr.targets.history.fbo && tr.targets.history.texnum)) &&
		tr.targets.film_grain_source.fbo &&
		tr.targets.film_grain_source.texnum &&
		!s_filmGrainSourceFailed;
#else
	return false;
#endif
}

static qboolean GL_PostFXFilmGrainEnabled( void )
{
	return r_film_grain.value > 0.0001f &&
		r_film_grain_strength.value > 0.0001f;
}

static void GL_CommitPostFXScratchToScreen( void )
{
	const gl_rendertarget_t *screen = &tr.targets.screen;
	const gl_rendertarget_t *source = &tr.targets.film_grain_source;

	if( !s_postfxScratchValid )
		return;

	if( screen->fbo && source->fbo && source->texnum )
	{
		if( GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
			GL_BlitTarget( source, screen->fbo, 0, 0, screen->width, screen->height, GL_NEAREST );
		else
		{
			pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
			GL_DrawTargetQuad( source, 0, 0, screen->width, screen->height, GL_NEAREST, 1.0f );
		}
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	}

	s_postfxScratchValid = false;
}

#if !XASH_GL_STATIC
static qboolean GL_ApplyCombinedPostFX( float strength )
{
	const gl_rendertarget_t *screen = &tr.targets.screen;
	gl_rendertarget_t *history = &tr.targets.history;
	gl_rendertarget_t *scratch = &tr.targets.film_grain_source;
	gl_rendertarget_t *bloom = &tr.targets.bloom[0];
	const qboolean temporalEnabled = strength > 0.0001f &&
		!tr.targets.history_failed && history->fbo && history->texnum;
	const qboolean useBloom = s_postfxBloomPrepared &&
		bloom->texnum && s_postfxBloomIntensity > 0.0001f;
	const qboolean useHistory = temporalEnabled && tr.targets.history_valid;
	const float historyStrength = useHistory ? bound( 0.0f, strength, 0.95f ) : 0.0f;
	const float bloomIntensity = useBloom ? s_postfxBloomIntensity : 0.0f;
	const GLuint historyTexture = temporalEnabled ? history->texnum : screen->texnum;
	const GLuint bloomTexture = useBloom ? bloom->texnum : screen->texnum;
	const GLint historyFilter = gl_fbo_nearest.value ? GL_NEAREST : GL_LINEAR;
	const GLint oldCull = glState.faceCull;
	matrix4x4 projection, modelview;

	if( !screen->fbo || !screen->texnum || !scratch->fbo || !scratch->texnum ||
		( strength > 0.0001f &&
			( tr.targets.history_failed || !history->fbo || !history->texnum )))
		return false;

	pglBindFramebuffer( GL_FRAMEBUFFER, scratch->fbo );
	pglViewport( 0, 0, screen->width, screen->height );
	Matrix4x4_CreateOrtho( projection, 0, screen->width, screen->height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( projection );
	Matrix4x4_LoadIdentity( modelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( modelview );

	GL_Cull( GL_NONE );
	pglDisable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglDisable( GL_STENCIL_TEST );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_BLEND );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );

	GL_Bind( XASH_TEXTURE0, screen->texnum );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );

	if( !GL2_SetPostFXCombineEffect(
			true, historyTexture, bloomTexture,
			bloomIntensity, historyStrength, historyFilter ))
		goto combine_failed;

	pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 1.0f ); pglVertex2f( 0.0f, 0.0f );
		pglTexCoord2f( 1.0f, 1.0f ); pglVertex2f( screen->width, 0.0f );
		pglTexCoord2f( 1.0f, 0.0f ); pglVertex2f( screen->width, screen->height );
		pglTexCoord2f( 0.0f, 0.0f ); pglVertex2f( 0.0f, screen->height );
	pglEnd();

	GL2_SetPostFXCombineEffect( false, 0, 0, 0.0f, 0.0f, GL_LINEAR );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );

	// Keep temporal history pre-grain, matching the old sequential ordering.
	// When temporal feedback is disabled, the scratch target is only the
	// intermediate bloom result and no history allocation or copy is needed.
	if( temporalEnabled )
	{
		GL_BlitTarget(
			scratch, history->fbo, 0, 0,
			screen->width, screen->height, GL_NEAREST );
		tr.targets.history_valid = true;
	}

	s_postfxBloomPrepared = false;
	s_postfxBloomIntensity = 0.0f;
	s_postfxScratchValid = true;

	if( !GL_PostFXFilmGrainEnabled() )
		GL_CommitPostFXScratchToScreen();

	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	pglViewport( 0, 0, screen->width, screen->height );
	pglDisable( GL_BLEND );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	GL_Cull( oldCull );
	Matrix4x4_CreateOrtho( projection, 0, screen->width, screen->height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( projection );
	Matrix4x4_LoadIdentity( modelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( modelview );
	return true;

combine_failed:
	GL2_SetPostFXCombineEffect( false, 0, 0, 0.0f, 0.0f, GL_LINEAR );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );
	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	pglViewport( 0, 0, screen->width, screen->height );
	pglDisable( GL_BLEND );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	GL_Cull( oldCull );
	Matrix4x4_CreateOrtho( projection, 0, screen->width, screen->height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( projection );
	Matrix4x4_LoadIdentity( modelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( modelview );
	return false;
}
#endif

/*
================
GL_ApplyBloom

Low-resolution bright-pass extraction, separable blur and additive composite.
The extraction/downsample, two-axis blur and additive composition are adapted
from DarkPlaces Engine's R_Bloom_MakeTexture() / R_BlendView() in gl_rmain.c.
Original source header: Copyright (C) 1996-1997 Id Software, Inc.; GNU GPL
version 2, or (at your option) any later version. See the bloom port note.
================
*/
void GL_ApplyBloom( void )
{
	s_postfxBloomPrepared = false;
	s_postfxBloomIntensity = 0.0f;

	const gl_rendertarget_t *screen = &tr.targets.screen;
	gl_rendertarget_t *bright = &tr.targets.bloom[0];
	gl_rendertarget_t *blur = &tr.targets.bloom[1];
	const float threshold = bound( 0.0f, r_bloom_threshold.value, 1.0f );
	const float intensity = bound( 0.0f, r_bloom_intensity.value, 1.0f );
	const float radius = bound( 0.25f, r_bloom_radius.value, 8.0f );
	GLint oldCull = glState.faceCull;
	matrix4x4 projection, modelview;

	if( r_bloom.value <= 0.0001f || intensity <= 0.0001f ||
		!GL_RenderTargetsActive() || !screen->fbo || !screen->texnum ||
		!bright->fbo || !bright->texnum || !blur->fbo || !blur->texnum ||
		tr.targets.bloom_failed ||
		FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP | RF_ONLY_CLIENTDRAW | RF_DRAW_OVERVIEW ))
		return;

	/* Bloom passes cover their complete targets; do not inherit world scissor/stencil state. */
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_STENCIL_TEST );
	GL_BindScreenTarget();

	/* Pass 1: downsample and isolate bright pixels. */
	pglBindFramebuffer( GL_FRAMEBUFFER, bright->fbo );
	if( !GL_SetBloomEffect( true, threshold, 1.0f, 0.0f, 0.0f ))
	{
		GL_SetBloomEffect( false, 0.0f, 0.0f, 0.0f, 0.0f );
		goto bloom_cleanup;
	}
	GL_DrawTargetQuad( screen, 0, 0, bright->width, bright->height, GL_LINEAR, 1.0f );
	GL_SetBloomEffect( false, 0.0f, 0.0f, 0.0f, 0.0f );

	/* Pass 2: horizontal low-cost five-tap blur. */
	pglBindFramebuffer( GL_FRAMEBUFFER, blur->fbo );
	if( !GL_SetBloomEffect( true, 0.0f, 0.0f, radius / (float)bright->width, 0.0f ))
	{
		GL_SetBloomEffect( false, 0.0f, 0.0f, 0.0f, 0.0f );
		goto bloom_cleanup;
	}
	GL_DrawTargetQuad( bright, 0, 0, blur->width, blur->height, GL_LINEAR, 1.0f );
	GL_SetBloomEffect( false, 0.0f, 0.0f, 0.0f, 0.0f );

	/* Pass 3: vertical blur back into the first target. */
	pglBindFramebuffer( GL_FRAMEBUFFER, bright->fbo );
	if( !GL_SetBloomEffect( true, 0.0f, 0.0f, 0.0f, radius / (float)bright->height ))
	{
		GL_SetBloomEffect( false, 0.0f, 0.0f, 0.0f, 0.0f );
		goto bloom_cleanup;
	}
	GL_DrawTargetQuad( blur, 0, 0, bright->width, bright->height, GL_LINEAR, 1.0f );
	GL_SetBloomEffect( false, 0.0f, 0.0f, 0.0f, 0.0f );

	/*
	 * Defer the additive composite when temporal feedback can share its
	 * full-resolution draw. Bloom extraction and both blur axes stay unchanged.
	 */
	if( GL_PostFXCombineAvailable() &&
		( r_temporal_feedback.value > 0.0001f || GL_PostFXFilmGrainEnabled() ))
	{
		s_postfxBloomPrepared = true;
		s_postfxBloomIntensity = intensity;
	}
	else
	{
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
		GL_DrawBloomComposite( bright, screen->width, screen->height, intensity );
		pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	}

bloom_cleanup:
	GL_SetBloomEffect( false, 0.0f, 0.0f, 0.0f, 0.0f );

	/* Never leave an intermediate bloom framebuffer active. */
	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );

	/* Restore the full-screen viewport and post-process matrices. */
	pglViewport( 0, 0, screen->width, screen->height );
	Matrix4x4_CreateOrtho( projection, 0, screen->width, screen->height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( projection );

	Matrix4x4_LoadIdentity( modelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( modelview );

	/* Restore the state changed by the fullscreen target/composite passes. */
	pglDisable( GL_BLEND );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	GL_Cull( oldCull );

	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );

}

/*
================
GL_ApplySunShafts

PrimeXT sunshafts pipeline adapted to Xash3D:
depth/luminance mask -> horizontal Gaussian blur -> vertical Gaussian
blur -> 32-sample radial gather with PrimeXT's soft-light composition.
================
*/
void GL_ApplySunShafts( void )
{
#if XASH_GL_STATIC
	return;
#else
	enum
	{
		SUNSHAFT_STAGE_MASK = 0,
		SUNSHAFT_STAGE_BLUR_X = 1,
		SUNSHAFT_STAGE_BLUR_Y = 2,
		SUNSHAFT_STAGE_DRAW = 3
	};

	const gl_rendertarget_t *screen = &tr.targets.screen;
	const gl_rendertarget_t *depthSource =
		tr.targets.msaa.fbo ? &tr.targets.msaa : &tr.targets.scene;
	const gl_rendertarget_t *sceneCopy = &tr.targets.sunshafts_source;
	const gl_rendertarget_t *maskTarget = &tr.targets.sunshafts;
	const gl_rendertarget_t *blurTarget = &tr.targets.sunshafts_blur;
	vec3_t lightDirection, sunDirection;
	vec3_t viewForward, viewRight, viewUp;
	/* Xash shares the sunlight direction with PSSM; use a restrained warm daylight tint. */
	const float sunColor[3] = { 1.0f, 0.94f, 0.82f };
	float sunOrigin[3];
	float farClip, fovX, fovY, sunDepth;
	float blurOffsetX, blurOffsetY;
	GLint oldCull = glState.faceCull;
	matrix4x4 projection, modelview;
	qboolean sunEffectEnabled = false;
	gl_texture_t *maskTexture;

	if( r_sunshafts.value <= 0.0001f ||
		r_sunshafts_strength.value <= 0.0001f ||
		!GL_RenderTargetsActive() ||
		!screen->fbo || !screen->texnum ||
		!sceneCopy->fbo || !sceneCopy->texnum ||
		!maskTarget->fbo || !maskTarget->texnum ||
		!blurTarget->fbo || !blurTarget->texnum ||
		!tr.targets.sunshafts_depth_fbo || !tr.targets.sunshafts_depth ||
		tr.targets.sunshafts_failed ||
		!depthSource->fbo || !depthSource->depth ||
		depthSource->width != tr.targets.sunshafts_depth_width ||
		depthSource->height != tr.targets.sunshafts_depth_height ||
		FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP | RF_ONLY_CLIENTDRAW | RF_DRAW_OVERVIEW ) ||
		!FBitSet( RI.rvp.flags, RF_DRAW_WORLD ))
		return;

	/* Match the renderer's directional sunlight; its cvar is light travel direction. */
	VectorSet( lightDirection,
		r_shadowmap_sun_x.value,
		r_shadowmap_sun_y.value,
		r_shadowmap_sun_z.value );
	if( VectorNormalizeLength( lightDirection ) <= 0.0001f )
		return;
	VectorScale( lightDirection, -1.0f, sunDirection );

	AngleVectors( RI.rvp.viewangles, viewForward, viewRight, viewUp );
	if( VectorNormalizeLength( viewForward ) <= 0.0001f ||
		VectorNormalizeLength( viewRight ) <= 0.0001f ||
		VectorNormalizeLength( viewUp ) <= 0.0001f )
		return;

	fovX = RI.rvp.fov_x;
	fovY = RI.rvp.fov_y;
	if( fovX <= 1.0f || fovX >= 179.0f ) fovX = 90.0f;
	if( fovY <= 1.0f || fovY >= 179.0f ) fovY = 60.0f;

	sunDepth = DotProduct( sunDirection, viewForward );
	if( sunDepth <= 0.01f )
		return;

	sunOrigin[0] = 0.5f + 0.5f * DotProduct( sunDirection, viewRight ) /
		( sunDepth * tanf( fovX * 0.00872664625997f ));
	sunOrigin[1] = 0.5f + 0.5f * DotProduct( sunDirection, viewUp ) /
		( sunDepth * tanf( fovY * 0.00872664625997f ));
	sunOrigin[2] = sunDepth;

	/* R_SetupProjectionMatrix uses a 4-unit near plane for the scene depth. */
	farClip = Q_max( 256.0f, RI.farClip );

	/*
	 * PrimeXT's gaussian shader uses 0.01953 * 0.15 UV spacing for its
	 * 256-pixel working target. Keep the same per-texel blur radius when
	 * r_sunshafts_resolution changes.
	 */
	blurOffsetX = 0.75f / Q_max( maskTarget->width, 1 );
	blurOffsetY = 0.75f / Q_max( maskTarget->height, 1 );

	/* Full-frame postprocess passes must not inherit world scissor/stencil state. */
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_STENCIL_TEST );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );

	/* Resolve the completed scene color before copying the source image. */
	GL_BindScreenTarget();

	/*
	 * Resolve depth independently. The color resolve in GL_BindScreenTarget
	 * does not copy depth, so use a single-sample depth texture even with MSAA.
	 */
	pglBindFramebuffer( GL_READ_FRAMEBUFFER, depthSource->fbo );
	pglBindFramebuffer( GL_DRAW_FRAMEBUFFER, tr.targets.sunshafts_depth_fbo );
	pglBlitFramebuffer( 0, 0, depthSource->width, depthSource->height,
		0, 0, tr.targets.sunshafts_depth_width, tr.targets.sunshafts_depth_height,
		GL_DEPTH_BUFFER_BIT, GL_NEAREST );

	/* Keep an untouched full-resolution copy for PrimeXT's final screen blend. */
	GL_BlitTarget( screen, sceneCopy->fbo, 0, 0,
		screen->width, screen->height, GL_NEAREST );
	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );

	/* Stage 0: generate PrimeXT's depth-linearized luminance/sky mask. */
	if( !GL2_SetSunShaftEffect( true, tr.targets.sunshafts_depth,
		SUNSHAFT_STAGE_MASK, sunOrigin, sunColor, r_sunshafts_strength.value,
		farClip, 0.0f, 0.0f ))
		goto sunshafts_cleanup;
	sunEffectEnabled = true;
	pglBindFramebuffer( GL_FRAMEBUFFER, maskTarget->fbo );
	GL_DrawTargetQuad( sceneCopy, 0, 0,
		maskTarget->width, maskTarget->height, GL_LINEAR, 1.0f );

	/* Stage 1: PrimeXT's horizontal Gaussian blur. */
	if( !GL2_SetSunShaftEffect( true, 0, SUNSHAFT_STAGE_BLUR_X,
		sunOrigin, sunColor, r_sunshafts_strength.value,
		farClip, blurOffsetX, 0.0f ))
		goto sunshafts_cleanup;
	pglBindFramebuffer( GL_FRAMEBUFFER, blurTarget->fbo );
	GL_DrawTargetQuad( maskTarget, 0, 0,
		blurTarget->width, blurTarget->height, GL_LINEAR, 1.0f );

	/* Stage 2: PrimeXT's vertical Gaussian blur. */
	if( !GL2_SetSunShaftEffect( true, 0, SUNSHAFT_STAGE_BLUR_Y,
		sunOrigin, sunColor, r_sunshafts_strength.value,
		farClip, 0.0f, blurOffsetY ))
		goto sunshafts_cleanup;
	pglBindFramebuffer( GL_FRAMEBUFFER, maskTarget->fbo );
	GL_DrawTargetQuad( blurTarget, 0, 0,
		maskTarget->width, maskTarget->height, GL_LINEAR, 1.0f );

	/*
	 * Stage 3: run PrimeXT's 32-sample radial gather and original soft-light
	 * composition directly against the scene. The auxiliary uniform expects
	 * an OpenGL object name, not Xash3D's renderer texture handle.
	 */
	maskTexture = R_GetTexture( maskTarget->texnum );
	if( !maskTexture || !maskTexture->texnum )
		goto sunshafts_cleanup;

	if( !GL2_SetSunShaftEffect( true, maskTexture->texnum, SUNSHAFT_STAGE_DRAW,
		sunOrigin, sunColor, r_sunshafts_strength.value,
		farClip, 0.0f, 0.0f ))
		goto sunshafts_cleanup;
	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	GL_DrawTargetQuad( sceneCopy, 0, 0,
		screen->width, screen->height, GL_LINEAR, 1.0f );

sunshafts_cleanup:
	/* Flush the final stage and restore the texture unit borrowed by the shim. */
	if( sunEffectEnabled )
		GL2_SetSunShaftEffect( false, 0, 0, NULL, NULL, 0.0f, farClip, 0.0f, 0.0f );

	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );
	pglViewport( 0, 0, screen->width, screen->height );
	Matrix4x4_CreateOrtho( projection, 0, screen->width, screen->height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( projection );
	Matrix4x4_LoadIdentity( modelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( modelview );

	GL_Cull( oldCull );
	pglDisable( GL_BLEND );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );
#endif
}




/*
================
GL_FreeFilmGrainResources

releases the standalone film grain program in static builds
================
*/
static void GL_FreeFilmGrainResources( void )
{
	GL_FreeRenderTarget( &tr.targets.film_grain_source );
	s_filmGrainSourceFailed = false;
	s_postfxScratchValid = false;
	s_postfxBloomPrepared = false;
	s_postfxBloomIntensity = 0.0f;
#if XASH_GL_STATIC
	if( s_filmGrainProgram && GL_Support( GL_SHADER_OBJECTS_EXT ))
		pglDeleteObjectARB( s_filmGrainProgram );

	s_filmGrainProgram = 0;
	s_filmGrainLocStrength = -1;
	s_filmGrainLocSoftness = -1;
	s_filmGrainLocFrame = -1;
	s_filmGrainLocScene = -1;
	s_filmGrainFailed = false;
#endif
}


/*
================
GL_ApplyFilmGrain

draws procedural multi-scale monochrome grain after temporal feedback,
without CPU noise generation or per-frame texture uploads
================
*/
void GL_ApplyFilmGrain( void )
{
	const gl_rendertarget_t *screen = &tr.targets.screen;
	const gl_rendertarget_t *source = &tr.targets.film_grain_source;
	float strength = bound( 0.0f, r_film_grain_strength.value, 1.0f );
	float softness = bound( 0.0f, r_film_grain_softness.value, 1.0f );
	float frame = (float)((uint32_t)tr.realframecount & 4095u);
	GLint oldCull;
	matrix4x4 projection;
	matrix4x4 modelview;

	if( r_film_grain.value <= 0.0001f || strength <= 0.0001f )
	{
		GL_CommitPostFXScratchToScreen();
		return;
	}

	if( !GL_RenderTargetsActive() || !screen->fbo || !screen->texnum ||
		!source->fbo || !source->texnum || s_filmGrainSourceFailed )
	{
		GL_CommitPostFXScratchToScreen();
		return;
	}

#if XASH_GL_STATIC
	if( !GL_EnsureFilmGrainProgram() )
	{
		GL_CommitPostFXScratchToScreen();
		return;
	}
#endif

	/* Reuse the combined compositor output when it already contains this frame. */
	if( !s_postfxScratchValid )
	{
		GL_BindScreenTarget();
		GL_BlitTarget(
			screen, source->fbo, 0, 0,
			screen->width, screen->height, GL_NEAREST );
	}
	pglBindFramebuffer( GL_FRAMEBUFFER, screen->fbo );

	GL_Bind( XASH_TEXTURE0, source->texnum );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );

#if !XASH_GL_STATIC
	/* Keep shader selection and program-cache state inside the GL2 shim. */
	if( !GL2_SetFilmGrainEffect( true, strength, softness, frame ))
	{
		GL_CleanupAllTextureUnits();
		GL_SelectTexture( XASH_TEXTURE0 );
		GL_CommitPostFXScratchToScreen();
		return;
	}
#endif

	pglViewport( 0, 0, screen->width, screen->height );

	Matrix4x4_CreateOrtho( projection, 0, screen->width, screen->height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( projection );

	Matrix4x4_LoadIdentity( modelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( modelview );

	oldCull = glState.faceCull;
	GL_Cull( GL_NONE );
	pglDisable( GL_DEPTH_TEST );
	pglDepthMask( GL_FALSE );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_STENCIL_TEST );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglDisable( GL_BLEND );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );

#if XASH_GL_STATIC
	pglUseProgramObjectARB( s_filmGrainProgram );
	pglUniform1fARB( s_filmGrainLocStrength, strength );
	pglUniform1fARB( s_filmGrainLocSoftness, softness );
	pglUniform1fARB( s_filmGrainLocFrame, frame );
#endif

	pglBegin( GL_QUADS );
		pglTexCoord2f( 0.0f, 1.0f );
		pglVertex2f( 0.0f, 0.0f );
		pglTexCoord2f( 1.0f, 1.0f );
		pglVertex2f( screen->width, 0.0f );
		pglTexCoord2f( 1.0f, 0.0f );
		pglVertex2f( screen->width, screen->height );
		pglTexCoord2f( 0.0f, 0.0f );
		pglVertex2f( 0.0f, screen->height );
	pglEnd();

#if XASH_GL_STATIC
	pglUseProgramObjectARB( 0 );
#else
	GL2_SetFilmGrainEffect( false, 0.0f, 0.0f, 0.0f );
#endif

	/* Restore state expected by the regular 2D interface. */
	pglDisable( GL_BLEND );
	pglEnable( GL_DEPTH_TEST );
	pglDepthMask( GL_TRUE );
	GL_Cull( oldCull );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( XASH_TEXTURE0 );
	s_postfxScratchValid = false;
}


/*
================
GL_ApplyClassicDOF

Apply the two depth-tested compositing sections in sequence:
four directional overlays, an optional half-resolution fractional overlay,
then the intensity-table-driven directional passes.
================
*/
void GL_ApplyClassicDOF( void )
{
	static const float levelOffsets[11] = {
		0.0f, 0.60f, 1.50f, 2.60f, 1.50f, 1.60f,
		1.60f, 2.50f, 2.60f, 4.50f, 6.60f
	};
	static const int levelPasses[11] = {
		0, 1, 1, 1, 2, 3, 4, 4, 4, 4, 4
	};

	gl_rendertarget_t *source = &tr.targets.classic_dof_source;
	gl_rendertarget_t *half = &tr.targets.classic_dof_half;
	const gl_rendertarget_t *scene = &tr.targets.scene;
	matrix4x4 postProjection, postModelview;
	float level, baseDepth;
	float offsetXScale, offsetYScale;
	int levelIndex, tablePasses;
	int width, height;
	GLuint outputFBO;
	GLuint tableSourceTexture;
	GLint oldMatrixMode, oldViewport[4];
	GLint oldDepthFunc, oldBlendSrc, oldBlendDst, oldTextureEnvMode;
	GLdouble oldDepthRange[2];
	GLboolean oldDepthMask, oldBlend, oldAlphaTest, oldDepthTest;
	GLboolean oldFog, oldStencil, oldScissor;
	GLint oldCull = glState.faceCull;
	int oldTMU = glState.activeTMU;

	if( r_classic_dof.value <= 0.0001f ||
		!GL_RenderTargetsActive() ||
		tr.targets.classic_dof_failed ||
		!source->fbo || !source->texnum || !half->fbo || !half->texnum ||
		FBitSet( RI.rvp.flags, RF_DRAW_CUBEMAP | RF_ONLY_CLIENTDRAW | RF_DRAW_OVERVIEW ) ||
		!FBitSet( RI.rvp.flags, RF_DRAW_WORLD ) ||
		tr.rotation != 0 )
		return;

	// The initial implementation handles a normal full-screen view only.
	if( RI.rvp.viewport[0] != 0 || RI.rvp.viewport[1] != 0 ||
		RI.rvp.viewport[2] != gpGlobals->width ||
		RI.rvp.viewport[3] != gpGlobals->height )
		return;

	level = bound( 0.0f, r_classic_dof_level.value, 10.0f );
	levelIndex = (int)floorf( level );
	tablePasses = levelPasses[levelIndex];
	if( level <= 0.0f )
		return;


	baseDepth = bound( 0.0f, r_classic_dof_depth.value, 65536.0f );
	width = source->width;
	height = source->height;
	offsetXScale = (float)width / 640.0f;
	offsetYScale = (float)height / 448.0f;

	// Save the caller's GL state before either framebuffer copy path.
	pglGetIntegerv( GL_MATRIX_MODE, &oldMatrixMode );
	pglGetIntegerv( GL_VIEWPORT, oldViewport );
	pglGetIntegerv( GL_DEPTH_FUNC, &oldDepthFunc );
	pglGetIntegerv( GL_BLEND_SRC, &oldBlendSrc );
	pglGetIntegerv( GL_BLEND_DST, &oldBlendDst );
	pglGetBooleanv( GL_DEPTH_WRITEMASK, &oldDepthMask );
	pglGetDoublev( GL_DEPTH_RANGE, oldDepthRange );
	oldBlend = pglIsEnabled( GL_BLEND );
	oldAlphaTest = pglIsEnabled( GL_ALPHA_TEST );
	oldDepthTest = pglIsEnabled( GL_DEPTH_TEST );
	oldFog = pglIsEnabled( GL_FOG );
	oldStencil = pglIsEnabled( GL_STENCIL_TEST );
	oldScissor = pglIsEnabled( GL_SCISSOR_TEST );

	GL_SelectTexture( XASH_TEXTURE0 );
	pglGetTexEnviv( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &oldTextureEnvMode );

	// Resolve multisampled color for sampling. Keep the multisampled depth
	// attachment as the destination for depth-tested overlay drawing.
	if( tr.targets.msaa.fbo )
	{
		GL_BlitTarget(
			&tr.targets.msaa, scene->fbo,
			0, 0, scene->width, scene->height, GL_NEAREST );
		outputFBO = tr.targets.msaa.fbo;
	}
	else
	{
		outputFBO = scene->fbo;
	}

	// Preserve the unmodified scene as the source for the first four copies.
	if( GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
	{
		GL_BlitTarget( scene, source->fbo, 0, 0, width, height, GL_NEAREST );
	}
	else
	{
		pglBindFramebuffer( GL_FRAMEBUFFER, source->fbo );
		GL_DrawTargetQuad( scene, 0, 0, width, height, GL_NEAREST, 1.0f );
	}

	pglBindFramebuffer( GL_FRAMEBUFFER, outputFBO );
	pglViewport( 0, 0, width, height );
	Matrix4x4_CreateOrtho( postProjection, 0, width, height, 0, -99999, 99999 );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( postProjection );
	Matrix4x4_LoadIdentity( postModelview );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( postModelview );

	GL_Cull( GL_NONE );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_STENCIL_TEST );
	pglEnable( GL_DEPTH_TEST );
	pglDepthFunc( GL_LEQUAL );
	pglDepthMask( GL_FALSE );
	pglEnable( GL_BLEND );
	pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
	pglDisable( GL_ALPHA_TEST );
	pglDisable( GL_FOG );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	/*
	 * The GL2 shim owns its program cache in non-static builds. Binding
	 * program zero directly here would desynchronize that cache; the next
	 * immediate-mode quad could then skip selecting its shader and attempt
	 * uniform updates with no active program.
	 */
#if XASH_GL_STATIC
	if( GL_Support( GL_SHADER_OBJECTS_EXT ))
		pglUseProgramObjectARB( 0 );
#endif

	// Section one: four fixed diagonal copies at AlphaLevel * 0.33 pixels.
	GL_Bind( XASH_TEXTURE0, source->texnum );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE );

	for( int i = 0; i < 4; i++ )
	{
		float offset = level * 0.33f;
		float dx = ( i == 0 || i == 3 ) ? -offset : offset;
		float dy = ( i == 0 || i == 2 ) ? -offset : offset;
		float depthValue = Q_min( 65536.0f, baseDepth + (float)( i + 1 ) * 100.0f );

		GL_DrawClassicDOFOverlay(
			width, height,
			dx * offsetXScale, dy * offsetYScale,
			0.5f, depthValue );
	}

	// The fractional pass is based on a half-resolution copy of the image
	// after the four initial overlays, not the original unmodified source.
	if( level > 1.0f )
	{
		float alpha = bound( 0.0f, ( level - 1.0f ) * 25.0f / 255.0f, 1.0f );
		float depthValue = Q_min( 65536.0f, baseDepth + 400.0f );

		if( tr.targets.msaa.fbo )
			GL_BlitTarget(
				&tr.targets.msaa, scene->fbo,
				0, 0, scene->width, scene->height, GL_NEAREST );

		if( GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
		{
			GL_BlitTarget(
				scene, half->fbo,
				0, 0, half->width, half->height, GL_LINEAR );
		}
		else
		{
			pglBindFramebuffer( GL_FRAMEBUFFER, half->fbo );
			GL_DrawTargetQuad(
				scene, 0, 0, half->width, half->height, GL_LINEAR, 1.0f );
		}

		pglBindFramebuffer( GL_FRAMEBUFFER, outputFBO );
		pglViewport( 0, 0, width, height );
		pglMatrixMode( GL_PROJECTION );
		GL_LoadMatrix( postProjection );
		pglMatrixMode( GL_MODELVIEW );
		GL_LoadMatrix( postModelview );

		// The textured-quad copy fallback disables depth testing and blending.
		// Re-establish the compositor state before drawing the fractional pass.
		GL_Cull( GL_NONE );
		pglDisable( GL_SCISSOR_TEST );
		pglDisable( GL_STENCIL_TEST );
		pglEnable( GL_DEPTH_TEST );
		pglDepthFunc( GL_LEQUAL );
		pglDepthMask( GL_FALSE );
		pglEnable( GL_BLEND );
		pglBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
		pglDisable( GL_ALPHA_TEST );
		pglDisable( GL_FOG );
		pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );

		GL_Bind( XASH_TEXTURE0, half->texnum );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
		GL_DrawClassicDOFOverlay(
			width, height,
			( 0.25f - level * 0.33f ) * offsetXScale,
			( 0.25f + level * 0.33f ) * offsetYScale,
			alpha, depthValue );

		tableSourceTexture = half->texnum;
	}
	else
	{
		tableSourceTexture = source->texnum;
	}

	// Section two: original level table chooses the offset and pass count.
	if( tablePasses > 0 )
	{
		float depthValue = baseDepth;
		float offset = levelOffsets[levelIndex];

		GL_Bind( XASH_TEXTURE0, tableSourceTexture );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
		pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );

		for( int i = 0; i < tablePasses; i++ )
		{
			float dx = ( i == 0 || i == 3 ) ? -offset : offset;
			float dy = ( i == 0 || i == 2 ) ? -offset : offset;
			depthValue = Q_min( 65536.0f, depthValue + 100.0f );

			GL_DrawClassicDOFOverlay(
				width, height,
				dx * offsetXScale, dy * offsetYScale,
				0.5f, depthValue );
		}
	}

	pglTexEnvi( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, oldTextureEnvMode );
	GL_CleanupAllTextureUnits();
	GL_SelectTexture( oldTMU );
	pglColor4f( 1.0f, 1.0f, 1.0f, 1.0f );
	GL_Cull( oldCull );

	pglViewport( oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3] );
	pglMatrixMode( GL_PROJECTION );
	GL_LoadMatrix( RI.projectionMatrix );
	pglMatrixMode( GL_MODELVIEW );
	GL_LoadMatrix( RI.worldviewMatrix );
	pglMatrixMode( oldMatrixMode );

	pglDepthRange( oldDepthRange[0], oldDepthRange[1] );
	pglDepthFunc( oldDepthFunc );
	pglDepthMask( oldDepthMask );
	pglBlendFunc( oldBlendSrc, oldBlendDst );

	if( oldBlend ) pglEnable( GL_BLEND ); else pglDisable( GL_BLEND );
	if( oldAlphaTest ) pglEnable( GL_ALPHA_TEST ); else pglDisable( GL_ALPHA_TEST );
	if( oldDepthTest ) pglEnable( GL_DEPTH_TEST ); else pglDisable( GL_DEPTH_TEST );
	if( oldFog ) pglEnable( GL_FOG ); else pglDisable( GL_FOG );
	if( oldStencil ) pglEnable( GL_STENCIL_TEST ); else pglDisable( GL_STENCIL_TEST );
	if( oldScissor ) pglEnable( GL_SCISSOR_TEST ); else pglDisable( GL_SCISSOR_TEST );

	glState.sceneTargetDrawn = true;
}

/*
================
GL_PresentScreenTarget

copies the screen target into the window before the buffer swap
================
*/
void GL_PresentScreenTarget( void )
{
	const gl_rendertarget_t *screen = &tr.targets.screen;

	if( !GL_RenderTargetsActive( ))
		return;

	if( GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
	{
		GL_BlitTarget( screen, 0, tr.offset_x, tr.offset_y, screen->width, screen->height, GL_NEAREST );
		pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
	}
	else
	{
		pglBindFramebuffer( GL_FRAMEBUFFER, 0 );
		GL_DrawTargetQuad( screen, tr.offset_x, tr.offset_y, screen->width, screen->height, GL_NEAREST, 1.0f );
	}
}

#endif // !XASH_GLES || !XASH_GL_STATIC
