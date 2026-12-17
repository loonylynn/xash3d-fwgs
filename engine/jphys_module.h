/*
 * Engine-loaded Xash Jolt backend module ABI.
 *
 * This is a C-compatible bootstrap interface. Jolt implementation details
 * remain private to libjphys; opaque native handles are used only by the
 * lockstep SDK integration while the remaining backend calls are migrated
 * behind this interface.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XASH_JPHYS_MODULE_API_VERSION 1u
#define XASH_JPHYS_MODULE_NATIVE_OBJECT "xash_jphys_backend_v1"
#define XASH_JPHYS_MODULE_ENTRYPOINT "XashJPhys_GetInterface"

#if defined(_WIN32)
# define XASH_JPHYS_MODULE_LIBRARY "jphys.dll"
#elif defined(__APPLE__)
# define XASH_JPHYS_MODULE_LIBRARY "libjphys.dylib"
#else
# define XASH_JPHYS_MODULE_LIBRARY "libjphys.so"
#endif

#if defined(_WIN32)
# if defined(XASH_JPHYS_BUILD_MODULE)
#  define XASH_JPHYS_MODULE_EXPORT __declspec(dllexport)
# else
#  define XASH_JPHYS_MODULE_EXPORT __declspec(dllimport)
# endif
#elif defined(__GNUC__)
# define XASH_JPHYS_MODULE_EXPORT __attribute__((visibility("default")))
#else
# define XASH_JPHYS_MODULE_EXPORT
#endif

typedef struct xash_jphys_runtime_desc_s
{
	uint32_t struct_size;
	uint32_t max_bodies;
	uint32_t max_body_pairs;
	uint32_t max_contact_constraints;
	void *broad_phase_layer_interface;
	void *object_vs_broad_phase_filter;
	void *object_layer_pair_filter;
	void *contact_listener;
} xash_jphys_runtime_desc_t;

typedef struct xash_jphys_runtime_handles_s
{
	uint32_t struct_size;
	void *runtime;
	void *physics_system;
	void *temp_allocator;
	void *job_system;
} xash_jphys_runtime_handles_t;

typedef struct xash_jphys_module_api_s
{
	uint32_t version;
	uint32_t struct_size;

	int (*CreateRuntime)(
		const xash_jphys_runtime_desc_t *desc,
		xash_jphys_runtime_handles_t *handles
	);
	void (*SetContactListener)( void *runtime, void *contact_listener );
	void (*DestroyRuntime)( void *runtime );
} xash_jphys_module_api_t;

typedef int (*xash_jphys_get_interface_fn)(
	uint32_t requested_version,
	xash_jphys_module_api_t *api
);

XASH_JPHYS_MODULE_EXPORT int XashJPhys_GetInterface(
	uint32_t requested_version,
	xash_jphys_module_api_t *api
);

#ifdef __cplusplus
}
#endif
