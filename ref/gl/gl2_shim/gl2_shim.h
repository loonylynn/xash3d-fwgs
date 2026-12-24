/*
vgl_shim.h - vitaGL custom immediate mode shim
Copyright (C) 2023 fgsfds

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#pragma once

// max verts in a single frame
#define GL2_MAX_VERTS 32768

int GL2_ShimInit( void );
void GL2_ShimInstall( void );
void GL2_ShimShutdown( void );
void GL2_ShimEndFrame( void );
void GL2_SetFogParamsEx( float maxDensity, int radial, int extended );
qboolean GL2_SetFilmGrainEffect( qboolean enabled, float strength, float softness, float frame );
qboolean GL2_SetBloomEffect( qboolean enabled, float threshold, float extract, float offsetX, float offsetY );
qboolean GL2_SetPostFXCombineEffect( qboolean enabled, GLuint historyTexture, GLuint bloomTexture, float bloomIntensity, float historyStrength, GLint historyFilter );
qboolean GL2_SetHDREffect( qboolean enabled, int stage, GLuint auxiliaryTexture, float offsetX, float offsetY, float deltaTime, float exposureKey, float exposureBias, float exposureMin, float exposureMax, float adaptDark, float adaptBright, qboolean adaptation );
qboolean GL2_SetSunShaftEffect( qboolean enabled, GLuint auxiliaryTexture, int stage, const float sunOrigin[3], const float sunColor[3], float strength, float farClip, float blurOffsetX, float blurOffsetY );
qboolean GL2_SetShadowMapEffect( qboolean enabled, GLuint texture, const float nearMatrix[16], const float farMatrix[16], const float viewOrigin[3], const float viewForward[3], float splitDistance, float blendDistance, float strength, float bias, float filterRadius, int atlasSize );
qboolean GL2_SetWaterEffect( qboolean enabled, GLuint normalTexture, GLuint dudvTexture, GLuint sceneTexture,
	GLuint depthTexture, const GLuint skyTextures[6], const float sceneViewport[4],
	const float sceneTexel[2], const float depthParams[2], const float cameraPosition[3],
	float time, float opacity, float normalScale, float refraction, float reflection,
	float absorption, qboolean hasDepth );
