/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The Vulkan loader, opened at run time, and every pointer of vk_fns.h
 * filled from it. The library is never closed (core/dynlib.h).
 *
 * Only vkGetInstanceProcAddr is taken by name from the library; everything
 * else is asked of it, as the specification has an application do. That is
 * also what lets the Mac go without a loader: MoltenVK exports
 * vkGetInstanceProcAddr itself, and is found beside the program, where
 * build.sh puts it, or, of a program in an app bundle, in that bundle's
 * Frameworks folder, where a Mac application keeps its libraries. A loader
 * beside it comes first in either place: a tree has none, and one is put
 * there for a checker round, to bring the validation layer
 * (tools/vulkan_macos.c), MoltenVK then its driver by its manifest. What the
 * machine has comes after, where the program's own rpath says and then where
 * the SDK and Homebrew put it, each by its whole path: dyld looks for a bare
 * name in the current directory too, and a library planted there would be
 * the program's.
 *
 * The name with its soname's version first, as the runtime package
 * installs it; a bare libvulkan.so is the development package's link, kept
 * as a last try for a loader installed by hand.
 */

#include "core/app.h"

#include "core/dynlib.h"
#include "renderer/vulkan/vk_internal.h"

#if defined(__APPLE__)
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdlib.h>
#endif

#define X_DEFINE(f) PFN_##f fnl_##f;
PFN_vkGetInstanceProcAddr fnl_vkGetInstanceProcAddr;
VK_GLOBAL_FNS(X_DEFINE)
VK_INSTANCE_FNS(X_DEFINE)
#undef X_DEFINE

static const char *const LOADER_NAMES[] = {
#if defined(_WIN32)
	"vulkan-1.dll",
#elif defined(__APPLE__)
	"@rpath/libvulkan.1.dylib",
	"@rpath/libMoltenVK.dylib",
	"/usr/local/lib/libvulkan.1.dylib",
	"/opt/homebrew/lib/libvulkan.1.dylib",
	"/usr/local/lib/libMoltenVK.dylib",
	"/opt/homebrew/lib/libMoltenVK.dylib",
#else
	"libvulkan.so.1",
	"libvulkan.so",
#endif
	NULL,
};

#if defined(__APPLE__)

/* The program's own, before the machine's: what it was shipped with is what
 * it was tried with. */
static const char *const BESIDE_NAMES[] = {
	"@executable_path/libvulkan.1.dylib",
	"@executable_path/libMoltenVK.dylib",
	NULL,
};

static const char *const BUNDLE_NAMES[] = {
	"@executable_path/../Frameworks/libvulkan.1.dylib",
	"@executable_path/../Frameworks/libMoltenVK.dylib",
	NULL,
};

/* Whether the program is an application bundle's, whose ../Frameworks is then
 * its own. Of any other program that is a directory beside the one it is in,
 * which for a program unpacked under /tmp anybody may make. Its links
 * followed, as dyld follows them for @executable_path. */
static bool in_app_bundle(void)
{
	static const char DIR[] = "/Contents/MacOS";
	char said[PATH_MAX], path[PATH_MAX];
	uint32_t n = sizeof said;
	if (_NSGetExecutablePath(said, &n) != 0 || !realpath(said, path))
		return false;
	char *slash = strrchr(path, '/');
	if (!slash)
		return false;
	*slash           = '\0';
	const size_t len = strlen(path), tail = sizeof DIR - 1;
	return len > tail && strcmp(path + len - tail, DIR) == 0;
}

#endif

/* From make_instance(), on three threads: fnl_init()'s and the render
 * thread's (renderer_swap()) for the renderer's own instance, and the
 * listing thread's for vk_list_gpus()'s while another renderer draws. A
 * plain static remembers the answer, refusal included, because no two run
 * at once: the first two are one thread at a time, and the listing makes
 * its instance only while Vulkan is not drawing and is over before
 * another renderer is built (renderer_swap()). */
FnlResult vk_load_global(void)
{
	static int  state;      /* 0 untried, 1 loaded, -1 refused */
	static char reason[256];
	/* A refusal is said the first time and only recorded after: every
	 * later ask would say the same line again. */
	if (state)
		return state > 0 ? FNL_OK
						 : fnl_fail_quiet(FNL_ERR_NO_DEVICE, "%s", reason);

	char  why[200];
	void *lib = NULL;
#if defined(__APPLE__)
	lib = fnl_lib_open(BESIDE_NAMES, why, sizeof why);
	if (!lib && in_app_bundle())
		lib = fnl_lib_open(BUNDLE_NAMES, why, sizeof why);
#endif
	if (!lib)
		lib = fnl_lib_open(LOADER_NAMES, why, sizeof why);
	state = -1;
	if (!lib) {
		snprintf(reason, sizeof reason, "no Vulkan loader: %s", why);
		return fnl_fail(FNL_ERR_NO_DEVICE, "%s", reason);
	}
	fnl_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)
		fnl_lib_sym(lib, "vkGetInstanceProcAddr");
	if (!fnl_vkGetInstanceProcAddr) {
		snprintf(reason, sizeof reason, "no Vulkan loader: the library "
				 "found exports no vkGetInstanceProcAddr");
		return fnl_fail(FNL_ERR_NO_DEVICE, "%s", reason);
	}
	/* The first entry missing is the one named; the pointers already
	 * filled are never called, since the answer stays no. */
#define X_GLOBAL(f)                                                           \
	fnl_##f = (PFN_##f)vkGetInstanceProcAddr(NULL, #f);                       \
	if (!fnl_##f) {                                                           \
		snprintf(reason, sizeof reason, "no Vulkan loader: the library "      \
				 "has no %s", #f);                                            \
		return fnl_fail(FNL_ERR_NO_DEVICE, "%s", reason);                     \
	}
	VK_GLOBAL_FNS(X_GLOBAL)
#undef X_GLOBAL
	state = 1;
	return FNL_OK;
}

/* Asked of the instance every time, never remembered: each instance's
 * answers are its own, and the device's entries come back as the loader's
 * trampolines, which find each device's driver through the handle. */
FnlResult vk_load_instance(VkInstance instance)
{
#define X_INSTANCE(f)                                                         \
	fnl_##f = (PFN_##f)vkGetInstanceProcAddr(instance, #f);                   \
	if (!fnl_##f)                                                             \
		return fnl_fail(FNL_ERR_NO_DEVICE, "the Vulkan loader has no %s",     \
						#f);
	VK_INSTANCE_FNS(X_INSTANCE)
#undef X_INSTANCE
	return FNL_OK;
}
