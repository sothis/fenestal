/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The device: instance, physical and logical device, what the surface resolved
 * to, and the one pair of functions that builds and tears down everything
 * below the instance, for startup and loss recovery alike. Then the renderer
 * seam's table and the public Vulkan interop.
 */

#include "core/app.h"

#include <fenestal/fnl_vulkan.h>

#include "renderer/vulkan/vk_internal.h"

#include "core/dynlib.h"

/* ---- failure + allocation helpers -------------------------------------- */

/* Stringify through the enum name itself, so a typo cannot make the message
 * disagree with the constant it reports. */
#define VK_RESULT_CASE(x)                                                      \
	case x: return #x

const char *vk_result_str(VkResult r)
{
	switch (r) {
	VK_RESULT_CASE(VK_SUCCESS);
	VK_RESULT_CASE(VK_NOT_READY);
	VK_RESULT_CASE(VK_TIMEOUT);
	VK_RESULT_CASE(VK_INCOMPLETE);
	VK_RESULT_CASE(VK_SUBOPTIMAL_KHR);
	VK_RESULT_CASE(VK_ERROR_OUT_OF_HOST_MEMORY);
	VK_RESULT_CASE(VK_ERROR_OUT_OF_DEVICE_MEMORY);
	VK_RESULT_CASE(VK_ERROR_INITIALIZATION_FAILED);
	VK_RESULT_CASE(VK_ERROR_DEVICE_LOST);
	VK_RESULT_CASE(VK_ERROR_MEMORY_MAP_FAILED);
	VK_RESULT_CASE(VK_ERROR_LAYER_NOT_PRESENT);
	VK_RESULT_CASE(VK_ERROR_EXTENSION_NOT_PRESENT);
	VK_RESULT_CASE(VK_ERROR_FEATURE_NOT_PRESENT);
	VK_RESULT_CASE(VK_ERROR_INCOMPATIBLE_DRIVER);
	VK_RESULT_CASE(VK_ERROR_FORMAT_NOT_SUPPORTED);
	VK_RESULT_CASE(VK_ERROR_UNKNOWN);
	VK_RESULT_CASE(VK_ERROR_SURFACE_LOST_KHR);
	VK_RESULT_CASE(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
	VK_RESULT_CASE(VK_ERROR_OUT_OF_DATE_KHR);
	default: return "unknown VkResult";
	}
}

#undef VK_RESULT_CASE

/* Both losses are recoverable and rebuild through one path (recover_from_loss
 * below): the format is resolved from the surface and the render pass and
 * pipelines are built on it, so a lost surface takes the device with it. */
bool vk_lost(App *a, VkResult r)
{
	if (r == VK_ERROR_DEVICE_LOST) {
		a->device_lost    = true;
		VK(a)->loss_heard = true;
		return true;
	}
	if (r == VK_ERROR_SURFACE_LOST_KHR) {
		a->surface_lost = true;
		return true;
	}
	return false;
}

/* Memory exhaustion and loss get codes of their own because a caller can act
 * on them; everything else is FNL_ERR_SYSTEM with the detail in the message.
 * VK_SUCCESS records nothing, which is what lets this wrap a call. */
FnlResult fnl_vk_result(const char *expr, const char *file, int line,
						VkResult r)
{
	FnlResult code;

	if (r == VK_SUCCESS)
		return FNL_OK;

	switch (r) {
	case VK_ERROR_OUT_OF_HOST_MEMORY:
	case VK_ERROR_OUT_OF_DEVICE_MEMORY: code = FNL_ERR_OUT_OF_MEMORY; break;
	case VK_ERROR_DEVICE_LOST:
	case VK_ERROR_SURFACE_LOST_KHR: code = FNL_ERR_DEVICE_LOST; break;
	default: code = FNL_ERR_SYSTEM; break;
	}
	return fnl_fail(code, "%s:%d: %s returned %s (%d)", file, line, expr,
					vk_result_str(r), (int)r);
}

/* A version without its patch, which Vulkan ignores in the one an
 * application asks for: a scene that passes its headers' whole version is
 * not refused by a loader or a device a patch behind. */
#define VK_VERSION_NO_PATCH(v) ((uint32_t)(v) & ~0xfffu)

/* A list's filling call: VK_INCOMPLETE is a success code -- the list grew
 * between the count and the fill, and the entries there was room for were
 * written -- which fnl_vk_result() would report as the call failing. */
static VkResult vk_listed(VkResult r)
{
	return r == VK_INCOMPLETE ? VK_SUCCESS : r;
}

/* For Vulkan's enumerate-then-fill queries. A zero request is rounded up, so
 * NULL always means failure and never "you asked for nothing". */
static void *xmalloc(size_t n)
{
	return malloc(n ? n : 1);
}

static FnlResult out_of_memory(const char *what)
{
	return fnl_fail(FNL_ERR_OUT_OF_MEMORY, "out of memory allocating %s", what);
}

/* The instance extensions the loader offers, asked once an instance: each
 * asking opens every driver's library, and NVIDIA's, with its kernel
 * module not loaded -- the GPU on nouveau -- tries to load it and waits
 * about 2 s each time (580.196, schenker), which a dozen askings made a
 * move to nouveau's GPU of 30 s. A list it cannot give is empty, which
 * reads as offering nothing and leaves every optional extension off. */
typedef struct {
	VkExtensionProperties *props;
	uint32_t               n;
} InstanceExts;

static InstanceExts instance_exts(void)
{
	InstanceExts e = { NULL, 0 };
	uint32_t n = 0;
	if (vkEnumerateInstanceExtensionProperties(NULL, &n, NULL) != VK_SUCCESS ||
		n == 0)
		return e;
	e.props = calloc(n, sizeof *e.props);
	if (!e.props)
		return e;
	if (vkEnumerateInstanceExtensionProperties(NULL, &n, e.props) >= 0)
		e.n = n;
	return e;
}

/* ---- the loader, warmed ahead ----------------------------------------------
 *
 * The loader's first call opens every driver's library (instance_exts()
 * above), and the loader itself is a library to find and load: tens of
 * milliseconds that need no window, spent between the window being open and
 * its first frame. fnl_init() starts them on a thread before the backend
 * opens (FnlRendererVtbl::prewarm); the first instance takes the answer
 * instead of asking, so the single asking above still holds. make_instance()
 * joins before it loads the loader itself, which vk_load_global()'s plain
 * static is not safe to do twice at once. */
static struct {
	FnlThread    thread;
	bool         started;
	InstanceExts exts;
} prewarm_slot;
static FnlMutex prewarm_lock = FNL_MUTEX_STATIC;

static void *prewarm_main(void *arg)
{
	(void)arg;
	/* A refusal is the build's to say, in order: vk_load_global() remembers
	 * it and the build's own call answers with it. */
	if (vk_load_global() >= 0)
		prewarm_slot.exts = instance_exts();
	return NULL;
}

static void vk_prewarm(void)
{
	fnl_mutex_lock(&prewarm_lock);
	if (!prewarm_slot.started)
		prewarm_slot.started =
			fnl_thread_start(&prewarm_slot.thread, prewarm_main, NULL);
	fnl_mutex_unlock(&prewarm_lock);
}

/* Joined, and the list it asked for handed over -- or, with `keep` false,
 * freed. After this the slot is empty and the loader is as the first
 * make_instance() would have found it. */
static InstanceExts prewarm_take(bool keep)
{
	InstanceExts e = { NULL, 0 };
	fnl_mutex_lock(&prewarm_lock);
	if (prewarm_slot.started) {
		fnl_thread_join(prewarm_slot.thread);
		prewarm_slot.started = false;
		e                    = prewarm_slot.exts;
		prewarm_slot.exts.props = NULL;
		prewarm_slot.exts.n     = 0;
	}
	fnl_mutex_unlock(&prewarm_lock);
	if (!keep) {
		free(e.props);
		e.props = NULL;
		e.n     = 0;
	}
	return e;
}

static void vk_prewarm_end(void)
{
	(void)prewarm_take(false);
}

/* The drivers an instance made across a move to another kernel driver is
 * made of (App::gpu_cross, DESIGN *Drawn across the move*): Mesa's for
 * Intel's GPUs, the older ones', AMD's and its CPU rasteriser's, each of
 * which opens no GPU of another vendor's. Opened by the library itself and
 * handed to the loader in its exclusive mode
 * (VK_LUNARG_direct_driver_loading), so that no other driver is loaded --
 * NVK and NVIDIA's would open the GPU being moved. By the names the
 * drivers are installed under on the library path, Debian's and Arch's
 * alike, which saves reading their manifests. Opened once, on the render
 * thread, and never closed (core/dynlib.h). */
static const char *const CROSS_LIBS[] = {
	"libvulkan_intel.so",
	"libvulkan_intel_hasvk.so",
	"libvulkan_radeon.so",
	"libvulkan_lvp.so",
};
#define CROSS_MAX (sizeof CROSS_LIBS / sizeof CROSS_LIBS[0])

static PFN_vkGetInstanceProcAddrLUNARG cross_gipa[CROSS_MAX];
static uint32_t cross_n;

static uint32_t cross_drivers(void)
{
	static bool opened;
	if (opened)
		return cross_n;
	opened = true;
	for (size_t i = 0; i < CROSS_MAX; i++) {
		const char *names[] = { CROSS_LIBS[i], NULL };
		char why[256];
		void *lib = fnl_lib_open(names, why, sizeof why);
		const FnlLibFn f =
			lib ? fnl_lib_sym(lib, "vk_icdGetInstanceProcAddr") : NULL;
		if (f)
			cross_gipa[cross_n++] = (PFN_vkGetInstanceProcAddrLUNARG)f;
	}
	return cross_n;
}

/* What those drivers offer between them, asked of each directly: the
 * loader's own asking would load every driver installed. The loader's
 * extension is not among them and is asked for on its own. */
static InstanceExts cross_exts(void)
{
	InstanceExts e = { NULL, 0 };
	for (uint32_t d = 0; d < cross_drivers(); d++) {
		const PFN_vkEnumerateInstanceExtensionProperties get =
			(PFN_vkEnumerateInstanceExtensionProperties)cross_gipa[d](
				VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
		uint32_t n = 0;
		/* A count no driver comes near, and a size that cannot wrap. */
		if (!get || get(NULL, &n, NULL) != VK_SUCCESS || n == 0 || n > 1024)
			continue;
		VkExtensionProperties *more =
			realloc(e.props, (e.n + n) * sizeof *e.props);
		if (!more)
			break;
		e.props = more;
		if (get(NULL, &n, e.props + e.n) >= 0)
			e.n += n;
	}
	return e;
}

static bool instance_has(const InstanceExts *e, const char *name)
{
	for (uint32_t i = 0; i < e->n; i++)
		if (strcmp(e->props[i].extensionName, name) == 0)
			return true;
	return false;
}

static bool exts_have(const char *const *exts, uint32_t n, const char *name)
{
	for (uint32_t i = 0; i < n; i++)
		if (strcmp(exts[i], name) == 0)
			return true;
	return false;
}

/* One per backend this build has; see VkBridge. */
#define BRIDGE_ENTRY(key) &vk_bridge_##key,
static const VkBridge *const BRIDGES[] = { FNL_BACKENDS(BRIDGE_ENTRY) };
#undef BRIDGE_ENTRY

/* The scene's FnlVulkanSetup (FnlInitDesc::vulkan_setup), copied into a
 * zeroed one of this build's size so that a caller built against a shorter
 * struct reads as zeros past its end, as the descriptors are. All zero where
 * the caller passed none. A size too short to carry `size` itself, or longer
 * than this build knows, is a refusal. */
static FnlResult setup_read(const App *a, FnlVulkanSetup *out)
{
	memset(out, 0, sizeof *out);
	const FnlVulkanSetup *s = a->host->renderer_setup;
	if (!s)
		return FNL_OK;
	if (s->size > sizeof *s)
		return fnl_fail(FNL_ERR_VERSION_MISMATCH,
						"FnlVulkanSetup is %zu bytes; this build knows %zu",
						s->size, sizeof *s);
	if (s->size < offsetof(FnlVulkanSetup, api_version) ||
		s->size % FNL_ALIGNOF(FnlVulkanSetup) != 0)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlVulkanSetup::size is %zu; set it to sizeof "
						"(FnlVulkanSetup)",
						s->size);
	memcpy(out, s, s->size);
	if (out->instance_extension_count > FNL_VULKAN_SETUP_EXTENSIONS_MAX ||
		out->device_extension_count > FNL_VULKAN_SETUP_EXTENSIONS_MAX)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlVulkanSetup names more than %d extensions of "
						"one kind",
						FNL_VULKAN_SETUP_EXTENSIONS_MAX);
	if ((out->instance_extension_count && !out->instance_extensions) ||
		(out->device_extension_count && !out->device_extensions))
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"FnlVulkanSetup has an extension count and no list");
	return FNL_OK;
}

/* VkPhysicalDeviceFeatures' members in order, all VkBool32: what a requested
 * core feature the device lacks is named by. */
static const char *const FEATURE_NAMES[] = {
	"robustBufferAccess", "fullDrawIndexUint32", "imageCubeArray",
	"independentBlend", "geometryShader", "tessellationShader",
	"sampleRateShading", "dualSrcBlend", "logicOp", "multiDrawIndirect",
	"drawIndirectFirstInstance", "depthClamp", "depthBiasClamp",
	"fillModeNonSolid", "depthBounds", "wideLines", "largePoints",
	"alphaToOne", "multiViewport", "samplerAnisotropy",
	"textureCompressionETC2", "textureCompressionASTC_LDR",
	"textureCompressionBC", "occlusionQueryPrecise",
	"pipelineStatisticsQuery", "vertexPipelineStoresAndAtomics",
	"fragmentStoresAndAtomics", "shaderTessellationAndGeometryPointSize",
	"shaderImageGatherExtended", "shaderStorageImageExtendedFormats",
	"shaderStorageImageMultisample", "shaderStorageImageReadWithoutFormat",
	"shaderStorageImageWriteWithoutFormat",
	"shaderUniformBufferArrayDynamicIndexing",
	"shaderSampledImageArrayDynamicIndexing",
	"shaderStorageBufferArrayDynamicIndexing",
	"shaderStorageImageArrayDynamicIndexing", "shaderClipDistance",
	"shaderCullDistance", "shaderFloat64", "shaderInt64", "shaderInt16",
	"shaderResourceResidency", "shaderResourceMinLod", "sparseBinding",
	"sparseResidencyBuffer", "sparseResidencyImage2D",
	"sparseResidencyImage3D", "sparseResidency2Samples",
	"sparseResidency4Samples", "sparseResidency8Samples",
	"sparseResidency16Samples", "sparseResidencyAliased",
	"variableMultisampleRate", "inheritedQueries",
};
#define FEATURE_COUNT (sizeof FEATURE_NAMES / sizeof FEATURE_NAMES[0])
FNL_STATIC_ASSERT(sizeof(VkPhysicalDeviceFeatures) ==
					  FEATURE_COUNT * sizeof(VkBool32),
				  "FEATURE_NAMES must list every VkPhysicalDeviceFeatures "
				  "member");

/* One instance at a time, process-wide. MoltenVK asked for its first
 * instance from several threads at once refuses the surface extensions it
 * has -- VK_ERROR_EXTENSION_NOT_PRESENT for VK_KHR_surface and
 * VK_EXT_metal_surface, the list of them built on first use and read
 * half-made by the others. Measured on macOS 26.7.1 (schenker, one
 * process, four threads: one created, three refused; one thread alone,
 * created), which is what two windows' GPU listings did the first time
 * Vulkan was asked for on a Mac. The load of the instance entry points
 * (vk_load_instance()) may not run twice at once either, and this covers
 * it. Instance creation is a handful a process: startup, a listing, a
 * move. */
static FnlMutex instance_lock = FNL_MUTEX_STATIC;

static FnlResult make_instance_locked(App *a, struct VkHost *g)
{
	for (size_t i = 0; i < sizeof BRIDGES / sizeof BRIDGES[0]; i++)
		if (BRIDGES[i]->backend == BACKEND(a)->id)
			g->bridge = BRIDGES[i];
	if (!g->bridge)
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"the Vulkan renderer has no "
						"bridge to %s in this build",
						BACKEND(a)->name);
	/* Whatever the prewarm found, taken before the loader is asked for
	 * again: joined first, so the two never load it at once. A move across
	 * drivers asks the drivers directly and has no use for it. */
	InstanceExts warmed = prewarm_take(!a->gpu_cross);
	/* Every return between here and the extensions' use frees what the
	 * prewarm took: the slot it came from is cleared, so nothing else will. */
	const FnlResult load_rc = vk_load_global();
	if (load_rc < 0) {
		free(warmed.props);
		return load_rc;
	}

	FnlVulkanSetup setup;
	const FnlResult setup_rc = setup_read(a, &setup);
	if (setup_rc < 0) {
		free(warmed.props);
		return setup_rc;
	}
	/* The highest version the loader has, up to 1.4, unless the scene named
	 * one: a loader with no vkEnumerateInstanceVersion is a 1.0 one, and
	 * the entry is fetched by name since it is optional. A named version the
	 * loader lacks is a refusal here and not vkCreateInstance's
	 * VK_ERROR_INCOMPATIBLE_DRIVER, which reads as no driver at all.
	 * Spelled through VK_MAKE_API_VERSION so that the headers a build reads
	 * need not name 1.4 themselves. */
	const uint32_t latest_version = VK_MAKE_API_VERSION(0, 1, 4, 0);
	uint32_t loader_version = VK_API_VERSION_1_0;
	{
		const PFN_vkEnumerateInstanceVersion ask =
			(PFN_vkEnumerateInstanceVersion)vkGetInstanceProcAddr(
				NULL, "vkEnumerateInstanceVersion");
		uint32_t v = 0;
		if (ask && ask(&v) == VK_SUCCESS)
			loader_version = v;
	}
	uint32_t api_version = setup.api_version;
	if (!api_version)
		api_version = loader_version < latest_version ? loader_version
													  : latest_version;
	else if (VK_VERSION_NO_PATCH(api_version) >
			 VK_VERSION_NO_PATCH(loader_version)) {
		free(warmed.props);
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"the scene's Vulkan setup asks for version %u.%u, "
						"the loader has %u.%u",
						VK_API_VERSION_MAJOR(api_version),
						VK_API_VERSION_MINOR(api_version),
						VK_API_VERSION_MAJOR(loader_version),
						VK_API_VERSION_MINOR(loader_version));
	}
	g->api_version = api_version;
	/* The program's name (FnlInitDesc::app_name) and the library as the
	 * engine: a driver matches its application profiles against these
	 * strings, and FnlInitDesc::title is user-facing prose. */
	VkApplicationInfo app_info = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = a->host->app_name,
		.applicationVersion = 0,
		.pEngineName = "Fenestal",
		.engineVersion = FNL_VERSION,
		.apiVersion = api_version,
	};
	/* The surface extensions are the backend's: this file must not know
	 * which window server it presents to. */
	uint32_t n_backend = 0, required = 0;
	const char *const *backend =
		g->bridge->instance_extensions(&n_backend, &required);
	const char *exts[VK_BACKEND_EXTENSIONS_MAX + 5 +
					 FNL_VULKAN_SETUP_EXTENSIONS_MAX];
	uint32_t n = 0;
	exts[n++] = VK_KHR_SURFACE_EXTENSION_NAME;
	/* Across a move, of the drivers that open nothing of the GPU moved
	 * alone (cross_drivers()); a loader too old for that refuses the
	 * extension, and the move is then made with the frames paused. */
	const bool cross = a->gpu_cross;
	VkDirectDriverLoadingInfoLUNARG direct[CROSS_MAX];
	VkDirectDriverLoadingListLUNARG direct_list = {
		.sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG,
		.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG,
		.pDrivers = direct,
	};
	direct_list.pNext = setup.instance_pnext;
	if (cross) {
		if (cross_drivers() == 0)
			return fnl_fail(FNL_ERR_NO_DEVICE,
							"none of Mesa's Intel, AMD "
							"or CPU Vulkan drivers is installed");
		for (uint32_t i = 0; i < cross_n; i++) {
			const VkDirectDriverLoadingInfoLUNARG dl = {
				.sType = VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG,
				.pfnGetInstanceProcAddr = cross_gipa[i],
			};
			direct[i] = dl;
		}
		direct_list.driverCount = cross_n;
		exts[n++] = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
	}
	/* Where the instance is a 1.0 one a device's extended features are asked
	 * through this extension: present wait's, here (create_device()).
	 * Optional; without it present wait is simply not asked for. */
	InstanceExts offered = cross ? cross_exts()
				 : warmed.props   ? warmed
								  : instance_exts();
	const bool props2 = instance_has(
		&offered, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
	if (props2)
		exts[n++] = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
	/* A driver that implements Vulkan on another API -- MoltenVK, on Metal
	 * -- is listed by the loader only to an instance that says it will take
	 * one, and none is to be had on a Mac otherwise. Asked for wherever the
	 * loader offers it, which names no system: no Linux or Windows driver
	 * is one, and the list there is what it was. */
	const bool portability =
		instance_has(&offered, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
	if (portability)
		exts[n++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
	/* The colour spaces beyond sRGB's, which HDR takes: a surface lists them
	 * only where this is enabled. Optional; without it the window presents
	 * SDR. An instance extension, which no device lists. */
	g->colorspace =
		instance_has(&offered, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
	if (g->colorspace)
		exts[n++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;
	FNL_ASSERT(n_backend <= VK_BACKEND_EXTENSIONS_MAX);
	if (n_backend > VK_BACKEND_EXTENSIONS_MAX)
		n_backend = VK_BACKEND_EXTENSIONS_MAX;
	/* A required one is asked for whether or not the loader lists it, so
	 * that its absence is the instance's refusal and says which.
	 * surface_maintenance1 without get_surface_capabilities2 makes
	 * vkCreateInstance fail and drops this renderer, so a maintenance
	 * name is left out unless the loader offers the dependency. The
	 * names are the bridge's; which window server that is stays its
	 * business. */
	g->backend_ext_on = 0;
	const bool caps2_offered = instance_has(
		&offered, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
	for (uint32_t i = 0; i < n_backend; i++) {
		if ((strcmp(backend[i], VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME) ==
				 0 ||
			 strcmp(backend[i], VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME) ==
				 0) &&
			!caps2_offered)
			continue;
		if (i < required || instance_has(&offered, backend[i])) {
			exts[n++] = backend[i];
			if (i >= required)
				g->backend_ext_on |= 1u << (i - required);
		}
	}
	/* The scene's own, after the library's so that a name in both is
	 * enabled once. One the loader does not offer is a refusal: the scene
	 * asked because it cannot draw without it. */
	for (uint32_t i = 0; i < setup.instance_extension_count; i++) {
		const char *want = setup.instance_extensions[i];
		if (!want || exts_have(exts, n, want))
			continue;
		if (!instance_has(&offered, want)) {
			free(offered.props);
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"the scene's Vulkan setup asks for the instance "
							"extension %s, which the loader does not offer",
							want);
		}
		exts[n++] = want;
	}
	free(offered.props);
	/* By name, KHR and EXT apart: the device's swapchain maintenance
	 * extension requires the instance's surface one of the same name, so
	 * create_device() pairs them. */
	const bool caps2_on =
		exts_have(exts, n, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
	g->surface_maint_khr =
		caps2_on &&
		exts_have(exts, n, VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
	g->surface_maint_ext =
		caps2_on &&
		exts_have(exts, n, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
	g->surface_maint = g->surface_maint_khr || g->surface_maint_ext;
	VkInstanceCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pNext = cross ? (const void *)&direct_list : setup.instance_pnext,
		.flags =
			portability ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0,
		.pApplicationInfo = &app_info,
		.enabledExtensionCount = n,
		.ppEnabledExtensionNames = exts,
	};
	/* Khronos' validation layer in this instance alone, where
	 * FNL_VK_VALIDATION=1 asks: what a checker round claims is this
	 * library's Vulkan, and a caller's scene's, which is drawn on this
	 * instance. The loader's VK_LOADER_LAYERS_ENABLE puts the layer in every
	 * instance of the process, and a lock-order inversion of the layer's own
	 * failed every ThreadSanitizer round that drew through it. Named, not
	 * looked for first: a loader without it refuses the instance, which is
	 * made again without it, and said. */
	static const char *const VALIDATION[] = { "VK_LAYER_KHRONOS_validation" };
	const char *val = dev_env("FNL_VK_VALIDATION");
	if (val && val[0] == '1' && !val[1]) {
		ci.enabledLayerCount = 1;
		ci.ppEnabledLayerNames = VALIDATION;
	}
	/* A loader with no driver beneath it answers this, the usual way a
	 * machine says it has no Vulkan: no device, which fnl_init() steps
	 * past, where any other refusal is a system error. No driver is also
	 * one whose own libraries will not load -- Mesa's link
	 * libwayland-client and libxcb -- so the line does not say none is
	 * installed. Said once a process: the GPU listing asks too. `val` is
	 * NULL in a build without the development tools, which has no line. */
	VkResult made = vkCreateInstance(&ci, NULL, &g->instance);
	if (val && made == VK_ERROR_LAYER_NOT_PRESENT && ci.enabledLayerCount) {
		fnl_log(FNL_LOG_WARN,
				"FNL_VK_VALIDATION: the loader has no "
				"VK_LAYER_KHRONOS_validation; the instance is made "
				"without it");
		ci.enabledLayerCount = 0;
		ci.ppEnabledLayerNames = NULL;
		made = vkCreateInstance(&ci, NULL, &g->instance);
	}
	/* Kept for the MCP port's `state`, which says whether a checker round's
	 * layer is in the instance: the process's own mappings are not a
	 * question a client on another machine can ask. */
	g->layer = made == VK_SUCCESS && ci.enabledLayerCount > 0;
	fnl_atomic_store_bool(&a->vk_layer, g->layer);
	if (made == VK_ERROR_INCOMPATIBLE_DRIVER) {
		static FnlAtomicBool said;
		if (fnl_atomic_load_bool(&said))
			return fnl_fail_quiet(FNL_ERR_NO_DEVICE,
								  "no Vulkan driver "
								  "would load: vkCreateInstance returned "
								  "VK_ERROR_INCOMPATIBLE_DRIVER");
		fnl_atomic_store_bool(&said, true);
		return fnl_fail(FNL_ERR_NO_DEVICE, "no Vulkan driver would load: "
						"vkCreateInstance returned "
						"VK_ERROR_INCOMPATIBLE_DRIVER");
	}
	FNL_TRY(fnl_vk_result("vkCreateInstance", __FILE__, __LINE__, made));
	/* On a refusal vkDestroyInstance is this instance's or NULL (vk_load.c
	 * asks for it first), never an earlier instance's. */
	const FnlResult loaded = vk_load_instance(g->instance);
	if (loaded < 0) {
		if (fnl_vkDestroyInstance)
			vkDestroyInstance(g->instance, NULL);
		g->instance = VK_NULL_HANDLE;
		return loaded;
	}
	g->get_features2 =
		props2 ? (PFN_vkGetPhysicalDeviceFeatures2KHR)vkGetInstanceProcAddr(
			  g->instance, "vkGetPhysicalDeviceFeatures2KHR")
		: NULL;
	g->get_memory2 =
		props2 ? (PFN_vkGetPhysicalDeviceMemoryProperties2KHR)
					 vkGetInstanceProcAddr(
			  g->instance, "vkGetPhysicalDeviceMemoryProperties2KHR")
		: NULL;
	/* By name: an optional instance entry is not a row of vk_fns.h, and a
	 * call the sources name is a stub the cross link would have to satisfy. */
	g->surface_caps2 =
		exts_have(exts, n, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)
			? (PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR)
				  vkGetInstanceProcAddr(
			  g->instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR")
		: NULL;
	return FNL_OK;
}

static FnlResult make_instance(App *a, struct VkHost *g)
{
	fnl_mutex_lock(&instance_lock);
	FnlResult rc = make_instance_locked(a, g);
	fnl_mutex_unlock(&instance_lock);
	return rc;
}

/* The window's state, and the host's on the first call: zeroed, which is
 * every handle VK_NULL_HANDLE. app.c calls destroy_instance() only once this
 * has succeeded, so a failure frees the state itself; make_instance() leaves
 * no instance behind a failure of its own, destroying the one it made where
 * the loader then refuses an entry.
 *
 * The instance is the host's, and the second window copies what make_instance()
 * settled rather than making another: two instances on one GPU is how Intel's
 * driver came to lose its devices. Everything here is written before the
 * window does anything with it, and stays the same for every window. */
static FnlResult create_instance(App *a)
{
	FNL_ASSERT(!a->renderer_state);
	a->renderer_state = calloc(1, sizeof *a->renderer_state);
	if (!a->renderer_state)
		return out_of_memory("the Vulkan renderer's state");
	if (!a->host->renderer_host) {
		struct VkHost *h = calloc(1, sizeof *h);
		if (!h) {
			free(a->renderer_state);
			a->renderer_state = NULL;
			return out_of_memory("the Vulkan renderer's host state");
		}
		fnl_mutex_init(&h->lock);
		fnl_mutex_init(&h->queue_lock);
		a->host->renderer_host = h;
	}
	struct VkHost *h = VKH(a);
	FnlResult rc = FNL_OK;
	fnl_mutex_lock(&h->lock);
	if (h->users == 0)
		rc = make_instance(a, h);
	if (rc >= 0) {
		h->users++;
		VK(a)->instance       = h->instance;
		VK(a)->bridge         = h->bridge;
		VK(a)->backend_ext_on = h->backend_ext_on;
		VK(a)->surface_maint  = h->surface_maint;
		VK(a)->surface_maint_khr = h->surface_maint_khr;
		VK(a)->surface_maint_ext = h->surface_maint_ext;
		VK(a)->get_features2  = h->get_features2;
		VK(a)->get_memory2    = h->get_memory2;
		VK(a)->surface_caps2  = h->surface_caps2;
		fnl_atomic_store_bool(&a->vk_layer, h->layer);
	}
	fnl_mutex_unlock(&h->lock);
	if (rc < 0) {
		/* Nothing was attached, so the host goes with the window's state: a
		 * make_instance() that failed left no instance behind. */
		fnl_mutex_destroy(&h->lock);
		fnl_mutex_destroy(&h->queue_lock);
		free(h);
		a->host->renderer_host = NULL;
		free(a->renderer_state);
		a->renderer_state = NULL;
	}
	return rc;
}

/* The seam's bridge entry: this backend's. */
static FnlResult create_surface(App *a)
{
	return VK(a)->bridge->create_surface(a);
}

/* Steps of two, so that a device passed over (device_passed_over()) ranks
 * between an integrated GPU and a virtual one. */
static int device_type_rank(VkPhysicalDeviceType t)
{
	switch (t) {
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return 8;
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 6;
	case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return 4;
	case VK_PHYSICAL_DEVICE_TYPE_CPU:            return 2;
	default:                                     return 0;
	}
}

/* For the startup inventory: a window rendering on a software device should
 * be readable off a log. */
static const char *device_type_name(VkPhysicalDeviceType t)
{
	switch (t) {
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return "discrete";
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
	case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return "virtual";
	case VK_PHYSICAL_DEVICE_TYPE_CPU:            return "software";
	default:                                     return "other";
	}
}

/* One queue family that can both render and present keeps the whole engine
 * single-queue; a family split would need ownership transfers. */
int vk_find_present_queue(VkPhysicalDevice dev, VkSurfaceKHR surface)
{
	uint32_t qn = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(dev, &qn, NULL);
	VkQueueFamilyProperties *qprops = xmalloc(qn * sizeof(*qprops));
	if (!qprops)
		return -1;      /* reads as "this device has no present queue", which
						 * is the right answer to give a device we cannot ask */
	vkGetPhysicalDeviceQueueFamilyProperties(dev, &qn, qprops);
	int found = -1;
	for (uint32_t q = 0; q < qn; q++) {
		VkBool32 present = surface == VK_NULL_HANDLE;
		if (surface != VK_NULL_HANDLE)
			vkGetPhysicalDeviceSurfaceSupportKHR(dev, q, surface, &present);
		if ((qprops[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) {
			found = (int)q;
			break;
		}
	}
	free(qprops);
	return found;
}

/* What fnl_gpu_kind_at() says of a device of this type. */
static FnlGpuKind device_kind(VkPhysicalDeviceType t)
{
	switch (t) {
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return FNL_GPU_KIND_INTEGRATED;
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:   return FNL_GPU_KIND_DISCRETE;
	case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:    return FNL_GPU_KIND_VIRTUAL;
	case VK_PHYSICAL_DEVICE_TYPE_CPU:            return FNL_GPU_KIND_SOFTWARE;
	default:                                     return FNL_GPU_KIND_UNKNOWN;
	}
}

/* NVK, Mesa's NVIDIA driver, on a GPU older than Turing: below an integrated
 * GPU in the automatic choice, and chosen only by name or index. Before
 * Turing there is no GSP firmware for the kernel to reclock with, so the GPU
 * runs at its boot clocks, and on Pascal (a GTX 1050 Ti, kernel 7.2.9)
 * nouveau's runtime suspend garbles a tiled image left in VRAM, which is
 * why a device chosen by name anyway keeps the glyph atlas out of it
 * (DESIGN *The startup inventory*). Told by NVK's own
 * name for its devices, "(NVK GP107)", and by the PCI ID: Turing's start
 * at 0x1e00. */
static bool device_passed_over(const VkPhysicalDeviceProperties *p)
{
	return p->vendorID == 0x10de && p->deviceID < 0x1e00 &&
		   app_name_has(p->deviceName, "(NVK ");
}

/* The pick's own order among the devices, higher first: the kind, and an
 * NVK GPU before Turing one step below an integrated GPU, its boot clocks
 * (device_passed_over()). The list keeps it (GpuEntry::pick_rank), so that
 * a ranked tie is broken as this pick would break it. */
static int device_pick_rank(const VkPhysicalDeviceProperties *p)
{
	int rank = device_type_rank(p->deviceType);
	if (device_passed_over(p) &&
		p->deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
		rank = device_type_rank(VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) - 1;
	return rank;
}

static FnlResult pick_device(App *a)
{
	uint32_t n = 0;
	VK_TRY(vkEnumeratePhysicalDevices(VK(a)->instance, &n, NULL));
	if (n == 0)
		return fnl_fail(FNL_ERR_NO_DEVICE, "no Vulkan physical devices found");
	VkPhysicalDevice *devs = xmalloc(n * sizeof(*devs));
	if (!devs)
		return out_of_memory("the physical device list");
	/* Not VK_TRY: `devs` is owned from here, and the second enumerate can
	 * fail on its own. A device added between the two calls is not that
	 * (vk_listed()); one removed is a shorter list. */
	FnlResult rc =
		VKR(vk_listed(vkEnumeratePhysicalDevices(VK(a)->instance, &n, devs)));
	if (rc < 0) {
		free(devs);
		return rc;
	}

	VkPhysicalDevice best = VK_NULL_HANDLE;
	int best_q = -1, best_rank = -1;
	/* A number in FNL_GPU counts the devices listed -- those that can
	 * present to the surface, or those the bridge says can draw the window
	 * (VkBridge::can_draw) -- so it indexes the list the log prints. A
	 * name is asked of the same list, and the first device carrying it is
	 * the one: two cards of one model are told apart by the index. */
	VkPhysicalDevice chosen = VK_NULL_HANDLE;
	int chosen_q = -1, seen = 0;
	const bool by_name = a->gpu_want[0] != '\0';
	/* The same list, for fnl_gpu_count() and the titlebar: entry i is
	 * App::gpu_index i + 1. */
	GpuEntry *list = VK(a)->pick_list;
	int best_i = -1, chosen_i = -1;
	for (uint32_t i = 0; i < n; i++) {
		/* A surface made on one device's display is that device's alone,
		 * whatever the others say they can present to. */
		const int q = VK(a)->surface_phys != VK_NULL_HANDLE &&
							  devs[i] != VK(a)->surface_phys
						  ? -1
						  : vk_find_present_queue(devs[i], VK(a)->vk_surface);
		/* Listed by the bridge's word where it has one (VkBridge::
		 * can_draw), though this surface may not be the device's; chosen
		 * only where the surface is. */
		const bool listed = VK(a)->bridge->can_draw
								? VK(a)->bridge->can_draw(a, devs[i])
								: q >= 0;
		if (!listed)
			continue;
		VkPhysicalDeviceProperties props;
		vkGetPhysicalDeviceProperties(devs[i], &props);
		/* gpu_index is 0 for automatic and seen starts at 1, so the automatic
		 * case never matches and needs no branch of its own. */
		seen++;
		if (q >= 0 && (by_name ? chosen == VK_NULL_HANDLE &&
						   app_name_has(props.deviceName, a->gpu_want)
					 : seen == a->gpu_index)) {
			chosen = devs[i];
			chosen_q = q;
			chosen_i = seen - 1;
		}
		if (seen <= GPU_LIST_MAX) {
			GpuEntry *e = &list[seen - 1];
			memset(e, 0, sizeof *e);
			snprintf(e->name, sizeof e->name, "%s", props.deviceName);
			text_one_line(e->name, '?');
			e->kind = device_kind(props.deviceType);
			e->renderer = FNL_RENDERER_VULKAN;
			/* A device that cannot take the output draws offscreen and
			 * copies onto it, and the ranking keeps those below the ones
			 * that present (app_rank_sort()). */
			e->direct = !VK(a)->bridge->direct ||
						VK(a)->bridge->direct(a, devs[i]);
			e->pick_rank = device_pick_rank(&props);
		}
		if (!a->gpu_cross)
			app_gpu_inventory(a, seen - 1, props.deviceName,
							  device_type_name(props.deviceType));
		if (q < 0)
			continue;

		const int rank = device_pick_rank(&props);
		if (device_passed_over(&props) &&
			props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
			fnl_log(FNL_LOG_INFO,
					"%s is ranked below an integrated one: "
					"NVK on a GPU before Turing runs at its boot clocks; "
					"FNL_GPU names it to choose it anyway",
					props.deviceName);
		if (rank > best_rank) {
			best = devs[i];
			best_q = q;
			best_rank = rank;
			best_i = seen - 1;
		}
	}
	free(devs);

	if (best == VK_NULL_HANDLE)
		return fnl_fail(FNL_ERR_NO_DEVICE,
						"no Vulkan device can present to this surface");

	/* An index past the end degrades to the automatic choice, with one line
	 * so the caller can tell. */
	if (by_name && chosen == VK_NULL_HANDLE)
		fnl_log(FNL_LOG_WARN,
				"no GPU named \"%s\" among the %d that can present to this "
				"surface",
				a->gpu_want, seen);
	else if (a->gpu_index > 0 && chosen == VK_NULL_HANDLE)
		fnl_log(FNL_LOG_WARN,
				"no GPU %d: %d device%s can present to this surface",
				a->gpu_index, seen, seen == 1 ? "" : "s");
	if (chosen != VK_NULL_HANDLE) {
		best = chosen;
		best_q = chosen_q;
		best_i = chosen_i;
	}
	/* Across a move the instance has a few of the drivers and lists a
	 * few of the GPUs: the list and the inventory stay as they were for
	 * the second or two until the window is on the GPU moved. */
	VK(a)->pick_publish = !a->gpu_cross;

	VK(a)->phys = best;
	VK(a)->queue_family = (uint32_t)best_q;

	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(VK(a)->phys, &props);
	/* A pick past the entries the list holds is carried in its last slot,
	 * or fnl_gpu_current() reports none while that device draws: the count
	 * a caller and the titlebar both read. The cap leaves the device that
	 * slot held unlisted, which is all a fixed list can say. */
	if (best_i >= GPU_LIST_MAX) {
		GpuEntry *e = &VK(a)->pick_list[GPU_LIST_MAX - 1];
		memset(e, 0, sizeof *e);
		snprintf(e->name, sizeof e->name, "%s", props.deviceName);
		text_one_line(e->name, '?');
		e->kind = device_kind(props.deviceType);
		e->renderer = FNL_RENDERER_VULKAN;
		e->direct = !VK(a)->bridge->direct ||
					VK(a)->bridge->direct(a, best);
		e->pick_rank = device_pick_rank(&props);
		best_i = GPU_LIST_MAX - 1;
		/* And the inventory's line for that slot, which the loop had given
		 * the device the slot displaced: the log numbers the list. */
		app_gpu_inventory(a, GPU_LIST_MAX - 1, props.deviceName,
						  device_type_name(props.deviceType));
	}
	VK(a)->pick_n = seen < GPU_LIST_MAX ? seen : GPU_LIST_MAX;
	VK(a)->pick_cur = best_i;
	VK(a)->phys_software = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
	VK(a)->phys_vram_unkept = device_passed_over(&props);
	/* Under the lock: recovery re-picks on the render thread while
	 * fnl_gpu_name() may be reading from another. */
	fnl_mutex_lock(&a->lock);
	snprintf(a->gpu_name, sizeof a->gpu_name, "%s", props.deviceName);
	text_one_line(a->gpu_name, '?');
	fnl_mutex_unlock(&a->lock);

	/* What FSAA multisamples at: the best of 4x and 2x that colour and depth
	 * both offer, since they share a framebuffer. VK_SAMPLE_COUNT_1_BIT means
	 * neither, which fnl_max_samples() reports. */
	VkSampleCountFlags counts = props.limits.framebufferColorSampleCounts &
								props.limits.framebufferDepthSampleCounts;
	if (FNL_FAULT("no-msaa"))
		counts = VK_SAMPLE_COUNT_1_BIT;
	fnl_atomic_store_u32(&a->msaa_samples, (counts & VK_SAMPLE_COUNT_4_BIT)
											   ? VK_SAMPLE_COUNT_4_BIT
										   : (counts & VK_SAMPLE_COUNT_2_BIT)
											   ? VK_SAMPLE_COUNT_2_BIT
										 : VK_SAMPLE_COUNT_1_BIT);
	/* The list and the GPU in use, published as the pick is made rather
	 * than when the device is up: the build takes a second or more -- a
	 * few under a checker -- and a client reading the state between the two
	 * saw the new GPU's name beside the old list's current, a move from it
	 * then refused as "already there". */
	if (VK(a)->pick_publish)
		app_gpu_list_publish(a, VK(a)->pick_list, VK(a)->pick_n, best_i);
	return FNL_OK;
}

/* Whether pick_device() would list `dev`, asked with no surface: the
 * bridge's can_draw where it has one, else whether a graphics queue family
 * presents to the window server (VkBridge::presents), else whether there
 * is a graphics queue at all. */
static bool listed_without_surface(App *a, const struct VkHost *g,
								   VkPhysicalDevice dev)
{
	const VkBridge *b = g->bridge;
	if (b->can_draw)
		return b->can_draw(a, dev);
	if (!b->presents)
		return vk_find_present_queue(dev, VK_NULL_HANDLE) >= 0;
	uint32_t qn = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(dev, &qn, NULL);
	VkQueueFamilyProperties *qprops = xmalloc(qn * sizeof *qprops);
	if (!qprops)
		return false;
	vkGetPhysicalDeviceQueueFamilyProperties(dev, &qn, qprops);
	bool yes = false;
	for (uint32_t q = 0; q < qn && !yes; q++)
		yes = (qprops[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
			  b->presents(a, g->instance, dev, q);
	free(qprops);
	return yes;
}

/* The seam's list_gpus, on a thread of its own while another renderer
 * draws (app_gpu_list_others()): an instance made in a state of this
 * renderer's own, never App::renderer_state, which is the other one's and
 * in use. The instance-level entry points it loads are this renderer's
 * alone, unused while another draws, and loaded again by the next
 * instance; a move to Vulkan joins this thread before it makes one
 * (renderer_swap()). */
static int vk_list_gpus(App *a, GpuEntry *out, int max)
{
	struct VkHost *g = calloc(1, sizeof *g);
	if (!g)
		return 0;
	int n = 0;
	VkPhysicalDevice devs[16];
	uint32_t c = 16;
	if (make_instance(a, g) == FNL_OK) {
		if (vkEnumeratePhysicalDevices(g->instance, &c, devs) < 0)
			c = 0;
		for (uint32_t i = 0; i < c && n < max; i++) {
			if (!listed_without_surface(a, g, devs[i]))
				continue;
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(devs[i], &props);
			memset(&out[n], 0, sizeof out[n]);
			snprintf(out[n].name, sizeof out[n].name, "%s", props.deviceName);
			text_one_line(out[n].name, '?');
			out[n].kind      = device_kind(props.deviceType);
			out[n].pick_rank = device_pick_rank(&props);
			out[n].renderer  = FNL_RENDERER_VULKAN;
			/* A window-server device presents directly, as
			 * pick_device() finds. KMS's answer reads the renderer's
			 * own state (VkBridge::direct), which here is another
			 * renderer's -- and a KMS build has Vulkan alone, so this
			 * list is never made for it: false stands there. */
			out[n].direct = g->bridge->direct == NULL;
			n++;
		}
		vkDestroyInstance(g->instance, NULL);
	}
	free(g);
	return n;
}

/* The swapchainMaintenance1 feature, asked before the extension is
 * enabled. False where the device does not report it: enabling the
 * extension without the feature is not a swapchain that scales. */
static bool swapchain_maintenance(VkPhysicalDevice phys,
								  PFN_vkGetPhysicalDeviceFeatures2KHR get)
{
	VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR have = {
		.sType =
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR,
	};
	VkPhysicalDeviceFeatures2 q = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
		.pNext = &have,
	};
	get(phys, &q);
	return have.swapchainMaintenance1 == VK_TRUE;
}

/* Whether the feature one of the library's structs turns on will be on. Ours
 * goes into `list` to be chained where the scene's chain holds no struct of
 * its sType; where it holds one, ours is left out, since a chain may name a
 * struct once (VUID-VkDeviceCreateInfo-sType-unique) and the scene's chain is
 * not ours to unlink, and the scene's struct then says -- its VkBool32 at
 * `off` -- so that a use of a feature the scene left off is not made. */
static bool chain_take(const void *scene, VkBaseOutStructure *ours, size_t off,
					   VkBaseOutStructure **list, size_t *n)
{
	for (const VkBaseInStructure *c = scene; c; c = c->pNext)
		if (c->sType == ours->sType) {
			VkBool32 on;
			memcpy(&on, (const char *)c + off, sizeof on);
			return on == VK_TRUE;
		}
	list[(*n)++] = ours;
	return true;
}

/* Whether the device offers an extension, asked of the driver: a device
 * extension the device lacks fails vkCreateDevice outright. */
/* Whether the physical device offers `name`. The list is enumerated once and
 * kept on the host's state, which the windows share: a device creation asks
 * about ten names, and each ask was a second full enumeration of the same
 * list -- two driver round trips apiece, about twenty before the first frame.
 * Asked again only where the creation landed on another physical device,
 * which a move or a recovery may do. */
static bool device_has_extension(App *a, const char *name)
{
	struct VkHost *h = VKH(a);
	if (!h->dev_exts || h->dev_ext_phys != VK(a)->phys) {
		free(h->dev_exts);
		h->dev_exts      = NULL;
		h->dev_ext_n     = 0;
		h->dev_ext_phys  = VK(a)->phys;

		uint32_t n = 0;
		if (vkEnumerateDeviceExtensionProperties(VK(a)->phys, NULL, &n, NULL) !=
				VK_SUCCESS ||
			n == 0)
			return false;
		VkExtensionProperties *props = xmalloc(n * sizeof *props);
		if (!props)
			return false;
		if (vk_listed(vkEnumerateDeviceExtensionProperties(
				VK(a)->phys, NULL, &n, props)) != VK_SUCCESS) {
			free(props);
			return false;
		}
		h->dev_exts  = props;
		h->dev_ext_n = n;
	}
	for (uint32_t i = 0; i < h->dev_ext_n; i++)
		if (strcmp(h->dev_exts[i].extensionName, name) == 0)
			return true;
	return false;
}

#ifdef VK_EXT_present_timing
/* Whether the device reads CLOCK_MONOTONIC beside its own clocks, which
 * a present stage's own clock is calibrated onto (vk_timing_calibrate()):
 * a domain the device does not list is not to be asked for. */
static bool calibrates_monotonic(VkInstance inst, VkPhysicalDevice phys)
{
	PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR ask =
		(PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR)
			vkGetInstanceProcAddr(
				inst, "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR");
	VkTimeDomainKHR dom[8];
	uint32_t n = 8;
	if (!ask)
		return false;
	const VkResult r = ask(phys, &n, dom);
	if (r != VK_SUCCESS && r != VK_INCOMPLETE)
		return false;
	for (uint32_t i = 0; i < n && i < 8; i++)
		if (dom[i] == VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR)
			return true;
	return false;
}
#endif

/* The device, and what it was made with. `borrow` is the host's device for
 * every window after the first: the derivation below is the physical
 * device's answer, the same for every window on it, so that the second
 * window reaches exactly what the first did, and only the creation itself is
 * skipped. Its own state (scale_refused) is the window's, and where that
 * differs the window is the more careful of the two -- it does not use what
 * the device has but its own rebuild has not asked for. */
static FnlResult create_device(App *a, VkDevice borrow)
{
	FnlVulkanSetup setup;
	FNL_TRY(setup_read(a, &setup));
	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueFamilyIndex = VK(a)->queue_family,
		.queueCount = 1,
		.pQueuePriorities = &prio,
	};

	/* Dual-source blending is what gives text a weight per colour channel (see
	 * shaders/text.frag). Optional, so asked for rather than assumed: text.c
	 * builds the grayscale variant without it. */
	VkPhysicalDeviceFeatures have;
	vkGetPhysicalDeviceFeatures(VK(a)->phys, &have);
	VK(a)->dual_src_blend = have.dualSrcBlend && !FNL_FAULT("no-dual-src");
	VkPhysicalDeviceFeatures want = { .dualSrcBlend = VK(a)->dual_src_blend };
	/* The scene's core features, added to the library's. Read as the array
	 * of VkBool32 it is (FEATURE_NAMES asserts that); one the device lacks
	 * is a refusal that names it, where vkCreateDevice would say only
	 * VK_ERROR_FEATURE_NOT_PRESENT. */
	if (setup.features) {
		const VkBool32 *ask = (const VkBool32 *)setup.features;
		const VkBool32 *got = (const VkBool32 *)&have;
		VkBool32 *out       = (VkBool32 *)&want;
		for (size_t i = 0; i < FEATURE_COUNT; i++) {
			if (!ask[i])
				continue;
			if (!got[i])
				return fnl_fail(FNL_ERR_UNSUPPORTED,
								"the scene's Vulkan setup asks for the "
								"feature %s, which this device lacks",
								FEATURE_NAMES[i]);
			out[i] = VK_TRUE;
		}
	}
	/* The version: the instance's, held to what the physical device
	 * reports. A scene that named one the device lacks has nothing to draw
	 * with, as for an extension. */
	VkPhysicalDeviceProperties pprops;
	vkGetPhysicalDeviceProperties(VK(a)->phys, &pprops);
	if (setup.api_version && VK_VERSION_NO_PATCH(setup.api_version) >
								 VK_VERSION_NO_PATCH(pprops.apiVersion))
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"the scene's Vulkan setup asks for version %u.%u, "
						"this device has %u.%u",
						VK_API_VERSION_MAJOR(setup.api_version),
						VK_API_VERSION_MINOR(setup.api_version),
						VK_API_VERSION_MAJOR(pprops.apiVersion),
						VK_API_VERSION_MINOR(pprops.apiVersion));
	VK(a)->api_version = VKH(a)->api_version < pprops.apiVersion
							 ? VKH(a)->api_version
							 : pprops.apiVersion;

	/* Present wait, where both extensions and both features are there:
	 * optional, and only the X11 resize handshake uses it. */
	VkPhysicalDevicePresentWaitFeaturesKHR wait_have = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
	};
	VkPhysicalDevicePresentIdFeaturesKHR id_have = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
		.pNext = &wait_have,
	};
	VkPhysicalDeviceFeatures2 have2 = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
		.pNext = &id_have,
	};
	const bool wait_exts =
		VK(a)->get_features2 &&
		device_has_extension(a, VK_KHR_PRESENT_ID_EXTENSION_NAME) &&
		device_has_extension(a, VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
	if (wait_exts)
		VK(a)->get_features2(VK(a)->phys, &have2);
	VK(a)->present_wait =
		wait_exts && id_have.presentId && wait_have.presentWait;
	VkPhysicalDevicePresentWaitFeaturesKHR wait_want = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR,
		.presentWait = VK_TRUE,
	};
	VkPhysicalDevicePresentIdFeaturesKHR id_want = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR,
		.presentId = VK_TRUE,
	};
	/* The library's feature structs, linked after the scene's are read
	 * (chain_take()): no more than five. */
	VkBaseOutStructure *ours[5];
	size_t n_ours = 0;
	if (VK(a)->present_wait &&
		!(chain_take(setup.feature_chain, (VkBaseOutStructure *)&id_want,
					 offsetof(VkPhysicalDevicePresentIdFeaturesKHR, presentId),
					 ours, &n_ours) &&
		  chain_take(setup.feature_chain, (VkBaseOutStructure *)&wait_want,
					 offsetof(VkPhysicalDevicePresentWaitFeaturesKHR,
							  presentWait),
					 ours, &n_ours))) {
		VK(a)->present_wait = false;
		n_ours              = 0;
	}

	const char *exts[20 + FNL_VULKAN_SETUP_EXTENSIONS_MAX];
	uint32_t n_exts = 0;
	exts[n_exts++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	if (VK(a)->present_wait) {
		exts[n_exts++] = VK_KHR_PRESENT_ID_EXTENSION_NAME;
		exts[n_exts++] = VK_KHR_PRESENT_WAIT_EXTENSION_NAME;
	}
	/* The driver's own present stamps, where the bridge asks for them:
	 * the extension and the three it depends on, its feature, and the
	 * present ids of present_id2's, which its results are keyed by.
	 * Optional; without them no frame of the display path is stamped. */
	VK(a)->present_timing = VK(a)->timing_calibrates = false;
	/* Wanted where the bridge has the entry at all; asked of
	 * VK_EXT_present_timing only where it says the instance can, since
	 * VK_GOOGLE_display_timing, the fallback, rests on nothing of it. */
	const bool stamps_wanted = VK(a)->bridge->driver_stamps != NULL;
	const bool stamps_asked =
		stamps_wanted && (VK(a)->bridge->driver_stamps_any
							  ? VK(a)->bridge->driver_stamps_any(a)
							  : VK(a)->bridge->driver_stamps(a));
#ifdef VK_EXT_present_timing
	VkPhysicalDevicePresentTimingFeaturesEXT timing_have = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT,
	};
	VkPhysicalDevicePresentId2FeaturesKHR id2_have = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR,
		.pNext = &timing_have,
	};
	VkPhysicalDeviceFeatures2 have3 = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
		.pNext = &id2_have,
	};
	if (VK(a)->get_features2 && stamps_asked &&
		device_has_extension(a, VK_EXT_PRESENT_TIMING_EXTENSION_NAME) &&
		device_has_extension(a, VK_KHR_PRESENT_ID_2_EXTENSION_NAME) &&
		device_has_extension(a, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) &&
		!FNL_FAULT("no-present-timing")) {
		VK(a)->get_features2(VK(a)->phys, &have3);
		VK(a)->present_timing =
			id2_have.presentId2 && timing_have.presentTiming;
	}
	VkPhysicalDevicePresentTimingFeaturesEXT timing_want = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT,
		.presentTiming = VK_TRUE,
	};
	VkPhysicalDevicePresentId2FeaturesKHR id2_want = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR,
		.presentId2 = VK_TRUE,
	};
	const size_t timing_mark = n_ours;
	if (VK(a)->present_timing &&
		!(chain_take(setup.feature_chain, (VkBaseOutStructure *)&id2_want,
					 offsetof(VkPhysicalDevicePresentId2FeaturesKHR,
							  presentId2),
					 ours, &n_ours) &&
		  chain_take(setup.feature_chain, (VkBaseOutStructure *)&timing_want,
					 offsetof(VkPhysicalDevicePresentTimingFeaturesEXT,
							  presentTiming),
					 ours, &n_ours))) {
		VK(a)->present_timing = false;
		n_ours                = timing_mark;
	}
	if (VK(a)->present_timing) {
		exts[n_exts++] = VK_KHR_PRESENT_ID_2_EXTENSION_NAME;
		exts[n_exts++] = VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
		exts[n_exts++] = VK_EXT_PRESENT_TIMING_EXTENSION_NAME;
	}
#endif
	/* Else VK_GOOGLE_display_timing, its older sibling, which names no
	 * clock: where the bridge says whose its times are (MoltenVK's). Its
	 * present ids are its own, carried in the same struct as its times. */
	VK(a)->google_timing =
		!VK(a)->present_timing && stamps_wanted &&
						   VK(a)->bridge->driver_clock &&
		device_has_extension(a, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME) &&
						   !FNL_FAULT("no-present-timing");
	if (VK(a)->google_timing)
		exts[n_exts++] = VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME;
	/* The parts of a frame that changed, named on its present, where the
	 * device takes them: a compositor repaints and scans out that much,
	 * and X11's software present copies that much (frame_present()). A
	 * hint the driver may ignore; it needs nothing else. */
	VK(a)->incremental =
		device_has_extension(a, VK_KHR_INCREMENTAL_PRESENT_EXTENSION_NAME) &&
		!FNL_FAULT("no-incremental-present");
	if (VK(a)->incremental)
		exts[n_exts++] = VK_KHR_INCREMENTAL_PRESENT_EXTENSION_NAME;
	/* What a PQ swapchain is mastered for, said to whoever shows it
	 * (vk_hdr_metadata()). */
	VK(a)->hdr_metadata =
		device_has_extension(a, VK_EXT_HDR_METADATA_EXTENSION_NAME) &&
		!FNL_FAULT("no-hdr-metadata");
	if (VK(a)->hdr_metadata)
		exts[n_exts++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
	/* A device that implements only part of Vulkan says so with this, and
	 * the specification has it enabled wherever it is offered: MoltenVK's.
	 * The name is spelt out because the header declares it only under
	 * VK_ENABLE_BETA_EXTENSIONS. */
	static const char PORTABILITY_SUBSET[] = "VK_KHR_portability_subset";
	if (device_has_extension(a, PORTABILITY_SUBSET))
		exts[n_exts++] = PORTABILITY_SUBSET;
	/* VK_EXT/KHR_swapchain_maintenance1: the KHR where the device lists it,
	 * else the EXT, with its feature. Two uses. Its present fences let a
	 * retired swapchain be destroyed only once the presentation engine has
	 * finished with its last present (swapchain.c, *the reaper*), and are
	 * why it is enabled on a device that does not scale one. And a
	 * swapchain larger than the window, presented one to one from its
	 * corner (swapchain.c), is legal only with the surface's maintenance
	 * extension beside it, and not again after one was refused
	 * (`scale_refused`). */
	VK(a)->present_scale = VK(a)->present_fence = false;
	VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR maint_want = {
		.sType =
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR,
		.swapchainMaintenance1 = VK_TRUE,
	};
	if (VK(a)->get_features2 && n_exts < 20 &&
		!FNL_FAULT("no-present-fence")) {
		/* Only beside the instance's surface maintenance extension of
		 * the same name, which each requires: a device made with one and
		 * an instance without is not a valid device, whatever the driver
		 * then does with the fence. The bridge that names the instance's
		 * (X11's, where the fence was needed) gets the fence; the others
		 * keep the countdown and the queue idle. */
		const char *maint_name = NULL;
		if (VK(a)->surface_maint_khr &&
			device_has_extension(a,
								 VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
			maint_name = VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
		else if (VK(a)->surface_maint_ext &&
				 device_has_extension(
					 a, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME))
			maint_name = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
		if (maint_name &&
			swapchain_maintenance(VK(a)->phys, VK(a)->get_features2) &&
			chain_take(setup.feature_chain, (VkBaseOutStructure *)&maint_want,
					   offsetof(
						   VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR,
						   swapchainMaintenance1),
					   ours, &n_ours)) {
			exts[n_exts++]       = maint_name;
			VK(a)->present_fence = true;
			VK(a)->present_scale = !VK(a)->scale_refused &&
								   VK(a)->surface_maint;
		}
	}
	/* Where the device offers it, so that vk_gpu_memory()'s query has
	 * something to report: the extension only reads where it is enabled. */
	const bool budget = VK(a)->get_memory2 && n_exts < 20 &&
						device_has_extension(
							a, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
	if (budget)
		exts[n_exts++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
	/* The copy path's frames written by the device into the buffers they
	 * are scanned out from, where the bridge has such buffers to hand over
	 * (VkBridge::scan_target): a dma-buf of each imported as the memory of
	 * a buffer. 1.1 for the external memory those two rest on, and the
	 * dedicated allocation NVIDIA's import wants. A GPU of a card, its own
	 * or another, writes them over the bus and the display reads what it
	 * wrote; a device with no node of its own by VK_EXT_physical_device_drm
	 * (a property that wants nothing enabled) is a software rasteriser,
	 * whose import of a dma-buf would write through the dma-buf's own
	 * mapping, with the CPU's caches between it and the display: it takes
	 * another way in, below (host_scan). */
	VK(a)->card_node = 0;
	VK(a)->dmabuf =
		VK(a)->bridge->scan_target && VK(a)->get_features2 &&
		n_exts + 2 <= 20 && VK(a)->api_version >= VK_API_VERSION_1_1 &&
		device_has_extension(a, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME) &&
		device_has_extension(a,
							 VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME) &&
		device_has_extension(a, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME) &&
		!FNL_FAULT("kms-no-scan-import");
	if (VK(a)->dmabuf) {
		const PFN_vkGetPhysicalDeviceProperties2KHR props2 =
			(PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(
				VK(a)->instance, "vkGetPhysicalDeviceProperties2KHR");
		VkPhysicalDeviceDrmPropertiesEXT drm = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT,
		};
		VkPhysicalDeviceProperties2 p2 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = &drm,
		};
		if (props2)
			props2(VK(a)->phys, &p2);
		if (drm.hasPrimary)
			VK(a)->card_node = ((uint64_t)(uint32_t)drm.primaryMajor << 32) |
								 (uint32_t)drm.primaryMinor;
		VK(a)->dmabuf = VK(a)->card_node != 0;
	}
	if (VK(a)->dmabuf) {
		exts[n_exts++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
		exts[n_exts++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
	}
	/* And each buffer imported as an image, where the device can: a
	 * buffer's copy reaches the driver as an address alone, which ANV
	 * (Mesa 26.3) writes with its own memory's caching, the LLC's, so
	 * Intel's display engine scanned out what the cache had not yet
	 * written back; an image's copy keeps the memory it is bound to, and
	 * the caching the kernel gave the scanout. Its format list is 1.2's
	 * core and an extension before. DESIGN *Writing the scanout through an
	 * image*. */
	const bool list_core = VK(a)->api_version >= VK_API_VERSION_1_2;
	VK(a)->scan_mod =
		VK(a)->dmabuf && n_exts + 2 <= 20 &&
		device_has_extension(a,
							 VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME) &&
		(list_core ||
		 device_has_extension(a, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME));
	if (VK(a)->scan_mod) {
		exts[n_exts++] = VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;
		if (!list_core)
			exts[n_exts++] = VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME;
	}
	/* A software rasteriser writes them too, through a mapping of each
	 * that the bridge makes as the backend makes its own, which the CPU's
	 * copy of the readback writes through: imported as host memory, it
	 * takes the readback's copy and the CPU's in one. A GPU is not asked:
	 * its import pins the pages, which a mapping of a DRM buffer has none
	 * of to pin. */
	VkPhysicalDeviceProperties dp;
	vkGetPhysicalDeviceProperties(VK(a)->phys, &dp);
	VK(a)->host_scan =
		!VK(a)->dmabuf && VK(a)->bridge->scan_target &&
		VK(a)->get_features2 && n_exts + 1 <= 20 &&
		VK(a)->api_version >= VK_API_VERSION_1_1 &&
		dp.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU &&
		device_has_extension(a, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) &&
		!FNL_FAULT("kms-no-scan-import");
	VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {
		.sType =
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT,
	};
	if (VK(a)->host_scan) {
		const PFN_vkGetPhysicalDeviceProperties2KHR props2 =
			(PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(
				VK(a)->instance, "vkGetPhysicalDeviceProperties2KHR");
		VkPhysicalDeviceProperties2 p2 = {
			.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
			.pNext = &hp,
		};
		if (props2)
			props2(VK(a)->phys, &p2);
	}
	VK(a)->host_align = hp.minImportedHostPointerAlignment;
	VK(a)->host_scan  = VK(a)->host_scan && VK(a)->host_align != 0;
	if (VK(a)->host_scan)
		exts[n_exts++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
	/* The scene's extensions, after the library's, so a name in both is
	 * enabled once. */
	for (uint32_t i = 0; i < setup.device_extension_count; i++) {
		const char *name = setup.device_extensions[i];
		if (!name || exts_have(exts, n_exts, name))
			continue;
		if (!device_has_extension(a, name))
			return fnl_fail(FNL_ERR_UNSUPPORTED,
							"the scene's Vulkan setup asks for the device "
							"extension %s, which this device lacks",
							name);
		exts[n_exts++] = name;
	}
	/* The scene's feature chain goes on the end of ours. A
	 * VkPhysicalDeviceFeatures2 in it would make `pEnabledFeatures` illegal
	 * beside it, so it is refused, with the way out. */
	for (const VkBaseInStructure *c = setup.feature_chain; c; c = c->pNext)
		if (c->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
			return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
							"FnlVulkanSetup::feature_chain holds a "
							"VkPhysicalDeviceFeatures2; set its core "
							"features in FnlVulkanSetup::features instead");
	const void *features_next = setup.feature_chain;
	for (size_t i = n_ours; i-- > 0;) {
		ours[i]->pNext = (VkBaseOutStructure *)features_next;
		features_next  = ours[i];
	}
	VkDeviceCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.pNext = features_next,
		.queueCreateInfoCount = 1,
		.pQueueCreateInfos = &qci,
		.enabledExtensionCount = n_exts,
		.ppEnabledExtensionNames = exts,
		.pEnabledFeatures = &want,
	};
	if (borrow != VK_NULL_HANDLE) {
		VK(a)->device = borrow;
		/* The device's features are the host's, not this window's ask: a
		 * window borrowing a device another made without the maintenance
		 * extension must not chain a scaled swapchain on it, and one
		 * borrowing a device that has it may. */
		VK(a)->present_scale = VKH(a)->present_scale && !VK(a)->scale_refused;
		VK(a)->memory_budget = VKH(a)->memory_budget && VK(a)->get_memory2;
		/* And no feature the device was made without, whatever this
		 * window's derivation said: a fault site counted to the first
		 * window, or a bridge that asks for stamps the first did not. */
		VK(a)->dual_src_blend = VK(a)->dual_src_blend && VKH(a)->dual_src_blend;
		VK(a)->present_fence  = VK(a)->present_fence && VKH(a)->present_fence;
		VK(a)->present_wait   = VK(a)->present_wait && VKH(a)->present_wait;
		VK(a)->present_timing = VK(a)->present_timing && VKH(a)->present_timing;
		VK(a)->google_timing  = VK(a)->google_timing && VKH(a)->google_timing;
		VK(a)->dmabuf         = VK(a)->dmabuf && VKH(a)->dmabuf;
		VK(a)->scan_mod       = VK(a)->scan_mod && VKH(a)->scan_mod;
		VK(a)->host_scan      = VK(a)->host_scan && VKH(a)->host_scan;
		VK(a)->incremental    = VK(a)->incremental && VKH(a)->incremental;
		VK(a)->hdr_metadata   = VK(a)->hdr_metadata && VKH(a)->hdr_metadata;
	} else {
		/* The handle a driver leaves on failure is undefined, and
		 * destroy_device_objects() reads VK_NULL_HANDLE as "nothing to
		 * unwind": made aside and taken only on success. */
		VkDevice made = VK_NULL_HANDLE;
		VK_TRY(vkCreateDevice(VK(a)->phys, &ci, NULL, &made));
		VK(a)->device = made;
		VKH(a)->present_scale  = VK(a)->present_scale;
		VKH(a)->memory_budget  = budget;
		VK(a)->memory_budget   = budget;
		VKH(a)->dual_src_blend = VK(a)->dual_src_blend;
		VKH(a)->present_fence  = VK(a)->present_fence;
		VKH(a)->present_wait   = VK(a)->present_wait;
		VKH(a)->present_timing = VK(a)->present_timing;
		VKH(a)->google_timing  = VK(a)->google_timing;
		VKH(a)->dmabuf         = VK(a)->dmabuf;
		VKH(a)->scan_mod       = VK(a)->scan_mod;
		VKH(a)->host_scan      = VK(a)->host_scan;
		VKH(a)->incremental    = VK(a)->incremental;
		VKH(a)->hdr_metadata   = VK(a)->hdr_metadata;
	}
	VK(a)->wait_for_present = NULL;
	if (VK(a)->present_wait)
		VK(a)->wait_for_present = (PFN_vkWaitForPresentKHR)vkGetDeviceProcAddr(
			VK(a)->device, "vkWaitForPresentKHR");
	VK(a)->present_wait = VK(a)->wait_for_present != NULL;
	VK(a)->get_fd_props = NULL;
	if (VK(a)->dmabuf)
		VK(a)->get_fd_props = (PFN_vkGetMemoryFdPropertiesKHR)
			vkGetDeviceProcAddr(VK(a)->device, "vkGetMemoryFdPropertiesKHR");
	VK(a)->dmabuf = VK(a)->get_fd_props != NULL;
	VK(a)->scan_mod = VK(a)->scan_mod && VK(a)->dmabuf;
	VK(a)->get_host_props = NULL;
	if (VK(a)->host_scan)
		VK(a)->get_host_props = (PFN_vkGetMemoryHostPointerPropertiesEXT)
			vkGetDeviceProcAddr(VK(a)->device,
								"vkGetMemoryHostPointerPropertiesEXT");
	VK(a)->host_scan = VK(a)->get_host_props != NULL;
#ifdef VK_EXT_present_timing
	if (VK(a)->present_timing) {
		VK(a)->timing_queue_size =
			(PFN_vkSetSwapchainPresentTimingQueueSizeEXT)vkGetDeviceProcAddr(
				VK(a)->device, "vkSetSwapchainPresentTimingQueueSizeEXT");
		VK(a)->timing_domains =
			(PFN_vkGetSwapchainTimeDomainPropertiesEXT)vkGetDeviceProcAddr(
				VK(a)->device, "vkGetSwapchainTimeDomainPropertiesEXT");
		VK(a)->timing_past =
			(PFN_vkGetPastPresentationTimingEXT)vkGetDeviceProcAddr(
				VK(a)->device, "vkGetPastPresentationTimingEXT");
		VK(a)->surface_caps2 = (PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR)
			vkGetInstanceProcAddr(VK(a)->instance,
								  "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
		VK(a)->calibrated =
			(PFN_vkGetCalibratedTimestampsKHR)vkGetDeviceProcAddr(
				VK(a)->device, "vkGetCalibratedTimestampsKHR");
		VK(a)->present_timing = VK(a)->timing_queue_size &&
								VK(a)->timing_domains && VK(a)->timing_past &&
								VK(a)->surface_caps2 && VK(a)->calibrated;
		VK(a)->timing_calibrates =
			calibrates_monotonic(VK(a)->instance, VK(a)->phys);
	}
#endif
	VK(a)->set_hdr_metadata = NULL;
	if (VK(a)->hdr_metadata)
		VK(a)->set_hdr_metadata = (PFN_vkSetHdrMetadataEXT)
			vkGetDeviceProcAddr(VK(a)->device, "vkSetHdrMetadataEXT");
	VK(a)->google_past = NULL;
	if (VK(a)->google_timing)
		VK(a)->google_past =
			(PFN_vkGetPastPresentationTimingGOOGLE)vkGetDeviceProcAddr(
				VK(a)->device, "vkGetPastPresentationTimingGOOGLE");
	VK(a)->google_timing = VK(a)->google_past != NULL;
	VK(a)->timing_why[0] = '\0';
	if (stamps_asked && !VK(a)->present_timing && !VK(a)->google_timing)
		snprintf(VK(a)->timing_why, sizeof VK(a)->timing_why,
				 "the device "
				 "has neither VK_EXT_present_timing nor "
				 "VK_GOOGLE_display_timing");
	vkGetDeviceQueue(VK(a)->device, VK(a)->queue_family, 0, &VK(a)->queue);
	vkGetPhysicalDeviceMemoryProperties(VK(a)->phys, &VK(a)->mem_props);
	return FNL_OK;
}

/* What the vsync toggle switches to: MAILBOX when available (uncapped,
 * tear-free), else IMMEDIATE (uncapped, tears), else FIFO -- nowhere to go. */
static FnlResult choose_present_modes(App *a)
{
	/* No surface, nothing to ask: nothing is presented, and the backend's
	 * flip is what paces the frames (RendererState::surfaceless). */
	if (VK(a)->surfaceless) {
		VK(a)->mode_tearing = VK_PRESENT_MODE_IMMEDIATE_KHR;
		return FNL_OK;
	}
	/* Checked: this runs on the recovery path as well as at startup, where the
	 * surface may have gone again. */
	uint32_t n = 0;
	VK_TRY(vkGetPhysicalDeviceSurfacePresentModesKHR(
		VK(a)->phys, VK(a)->vk_surface, &n, NULL));
	VkPresentModeKHR *modes = xmalloc(n * sizeof(*modes));
	if (!modes)
		return out_of_memory("the present mode list");
	/* Owned from here, so no VK_TRY. */
	FnlResult rc = VKR(vk_listed(vkGetPhysicalDeviceSurfacePresentModesKHR(
		VK(a)->phys, VK(a)->vk_surface, &n, modes)));
	if (rc < 0) {
		free(modes);
		return rc;
	}

	bool has_mailbox = false, has_immediate = false;
	for (uint32_t i = 0; i < n; i++) {
		if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR)
			has_mailbox = true;
		else if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR)
			has_immediate = true;
	}
	free(modes);

	VK(a)->mode_tearing = has_mailbox   ? VK_PRESENT_MODE_MAILBOX_KHR
					: has_immediate ? VK_PRESENT_MODE_IMMEDIATE_KHR
									: VK_PRESENT_MODE_FIFO_KHR;
	return FNL_OK;
}

static const char *present_mode_name(VkPresentModeKHR m)
{
	switch (m) {
	case VK_PRESENT_MODE_IMMEDIATE_KHR:    return "IMMEDIATE";
	case VK_PRESENT_MODE_MAILBOX_KHR:      return "MAILBOX";
	case VK_PRESENT_MODE_FIFO_KHR:         return "FIFO";
	case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO RELAXED";
	default:                               return "UNKNOWN";
	}
}

/* Every _SRGB surface format this renderer takes, in preference order. One
 * table for the choice and for linear_target: a format chosen from one list
 * and not recognised by another would quietly take the UNORM colour path. */
static const VkFormat SRGB_FORMATS[] = {
	VK_FORMAT_B8G8R8A8_SRGB,
	VK_FORMAT_R8G8B8A8_SRGB,
	VK_FORMAT_A8B8G8R8_SRGB_PACK32,
};

static bool is_srgb_format(VkFormat f)
{
	for (size_t i = 0; i < sizeof SRGB_FORMATS / sizeof SRGB_FORMATS[0]; i++)
		if (f == SRGB_FORMATS[i])
			return true;
	return false;
}

/* The window's format where there is no surface to offer one: the first of
 * SRGB_FORMATS, blue first as the backend's scanout buffers are, or under
 * FNL_FAULT("unorm-surface") its UNORM twin. Every device takes both as a
 * colour attachment and a copy's source (the spec's required formats). */
static void surfaceless_format(App *a)
{
	const VkSurfaceFormatKHR sf = {
		FNL_FAULT("unorm-surface") ? VK_FORMAT_B8G8R8A8_UNORM
								   : VK_FORMAT_B8G8R8A8_SRGB,
		VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
	};
	VK(a)->surf_format = sf;
}

/* Whether the window can be drawn in the HDR pair this renderer takes, 10-bit
 * PQ: where the surface lists it, which one does only with
 * VK_EXT_swapchain_colorspace on the instance, and on KMS's copy path in the
 * renderer's own images, read back at ten bits. */
static bool hdr_available(App *a, const VkSurfaceFormatKHR *formats, uint32_t n,
						  VkSurfaceFormatKHR *out)
{
	if (VK(a)->bridge->display_hdr) {
		/* The frames are read back and scanned out by the backend, whose
		 * connector carries the colour statement -- no surface names one,
		 * so the pair is the renderer's. Only the renderer's own images can
		 * take it: a display surface presents through Vulkan, and a
		 * headless surface lists formats the driver chose (surface_kms.c
		 * takes the copy path and its own images for an HDR ask). */
		if (!VK(a)->surfaceless)
			return false;
		if (!VK(a)->bridge->display_hdr(a, NULL))
			return false;
		const VkSurfaceFormatKHR hdr = {
			VK_FORMAT_A2B10G10R10_UNORM_PACK32,
			VK_COLOR_SPACE_HDR10_ST2084_EXT,
		};
		*out = hdr;
		return true;
	}
	if (!VKH(a)->colorspace || VK(a)->pq_refused || VK(a)->output_sdr)
		return false;
	for (uint32_t i = 0; i < n; i++)
		if (formats[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
			formats[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
			*out = formats[i];
			return true;
		}
	return false;
}

/* Whether an HDR space would be granted on the surface as it was last looked
 * at: the backend's word where the scanout is its own, and otherwise the
 * pair the surface listed. */
static bool hdr_offered(const App *a)
{
	return VK(a)->bridge->display_hdr ? VK(a)->bridge->display_hdr(a, NULL)
									  : VK(a)->pq_listed && !VK(a)->pq_refused;
}

/* And whether the colour asked for is granted as one. */
static bool hdr_granted(const App *a)
{
	return app_color_is_hdr(a->want_color) && hdr_offered(a);
}

/* The colour the swapchain presents in, published once it is resolved: the
 * space, the target's unit -- 1.0, the encode pass placing SDR white in PQ's
 * nits (App::pq_white) -- and the peak. A space FNL_COLOR named and
 * the surface cannot present is a refusal, as a named renderer's is. */
static FnlResult colour_settle(App *a)
{
	const FnlColorSpace got = VK(a)->hdr ? FNL_COLOR_PQ : FNL_COLOR_SRGB;
	/* The surface says nothing of the panel, which the backend has where it
	 * could -- KMS from the EDID, Wayland from the compositor -- or the
	 * bridge (VkBridge::output_moved). */
	if (VK(a)->hdr)
		app_publish_peak_default(a, PEAK_ASSUMED);
	app_publish_color(a, got, 1.0f);
	app_publish_hdr_offered(a, hdr_offered(a));
	if (a->color_named && got != a->want_color)
		return fnl_fail(FNL_ERR_UNSUPPORTED,
						"FNL_COLOR=%s was named, and this surface presents %s",
						app_color_key(a->want_color), app_color_key(got));
	return FNL_OK;
}

static FnlResult query_surface_info(App *a)
{
	if (VK(a)->surfaceless) {
		surfaceless_format(a);
		VK(a)->hdr = false;
		VkSurfaceFormatKHR hdr = VK(a)->surf_format;
		if (app_color_is_hdr(a->want_color) &&
			hdr_available(a, NULL, 0, &hdr)) {
			VK(a)->surf_format = hdr;
			VK(a)->hdr         = true;
		}
		VK(a)->color_format = VK(a)->hdr ? VK_FORMAT_R16G16B16A16_SFLOAT
										 : VK(a)->surf_format.format;
		FNL_TRY(choose_present_modes(a));
		vk_set_present_mode(a, VK_PRESENT_MODE_FIFO_KHR);
		a->linear_target =
			VK(a)->hdr || is_srgb_format(VK(a)->surf_format.format);
		FNL_TRY(colour_settle(a));
		app_palette_init(a);
		return FNL_OK;
	}
	/* The output before its formats, which are taken or left by it. */
	if (VK(a)->bridge->output_moved)
		(void)VK(a)->bridge->output_moved(a);
	/* Capabilities are re-queried per build in create_swapchain, since they
	 * change at runtime; the format and the present modes do not. */
	uint32_t fn = 0;
	VK_TRY(vkGetPhysicalDeviceSurfaceFormatsKHR(VK(a)->phys, VK(a)->vk_surface,
												  &fn, NULL));
	if (fn == 0)
		return fnl_fail(FNL_ERR_NO_DEVICE,
						"the surface exposes no Vulkan formats");
	VkSurfaceFormatKHR *formats = xmalloc(fn * sizeof(*formats));
	if (!formats)
		return out_of_memory("the surface format list");
	/* Owned from here, so no VK_TRY. */
	FnlResult fr = VKR(vk_listed(vkGetPhysicalDeviceSurfaceFormatsKHR(
		VK(a)->phys, VK(a)->vk_surface, &fn, formats)));
	if (fr < 0) {
		free(formats);
		return fr;
	}

	/* The first _SRGB format on offer, else the surface's first that is
	 * shown as sRGB: with VK_EXT_swapchain_colorspace on, the first of all
	 * may be an HDR pair, which the SDR path would draw into as if it were
	 * not one. */
	VK(a)->surf_format = formats[0];
	for (uint32_t i = 0; i < fn; i++)
		if (formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
			VK(a)->surf_format = formats[i];
			break;
		}
	for (size_t w = 0; w < sizeof SRGB_FORMATS / sizeof SRGB_FORMATS[0]; w++) {
		bool done = false;
		for (uint32_t i = 0; i < fn && !done; i++)
			if (formats[i].format == SRGB_FORMATS[w] &&
				formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
				VK(a)->surf_format = formats[i];
				done = true;
			}
		if (done)
			break;
	}
	/* The UNORM colour path, where the surface offers one to take. */
	if (FNL_FAULT("unorm-surface"))
		for (uint32_t i = 0; i < fn; i++)
			if (!is_srgb_format(formats[i].format) &&
				formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
				VK(a)->surf_format = formats[i];
				break;
			}
	/* HDR where it was asked for and the surface has it: the pair chosen is
	 * what the swapchain is made in, and every colour target becomes float
	 * and linear. */
	VK(a)->hdr = false;
	VkSurfaceFormatKHR hdr = VK(a)->surf_format;
	VK(a)->pq_listed       = hdr_available(a, formats, fn, &hdr);
	if (app_color_is_hdr(a->want_color) && VK(a)->pq_listed) {
		VK(a)->surf_format = hdr;
		VK(a)->hdr         = true;
	}
	free(formats);

	VK(a)->color_format = VK(a)->hdr ? VK_FORMAT_R16G16B16A16_SFLOAT
									 : VK(a)->surf_format.format;
	FNL_TRY(choose_present_modes(a));
	/* Vsynced until create_swapchain() adopts what the caller asked for. */
	vk_set_present_mode(a, VK_PRESENT_MODE_FIFO_KHR);
	/* Linear light in and out: an _SRGB target encodes on write, and a float
	 * one holds what the shader wrote. */
	a->linear_target = VK(a)->hdr || is_srgb_format(VK(a)->surf_format.format);
	FNL_TRY(colour_settle(a));
	/* The palette is converted for this surface's blend space, at its unit
	 * for SDR white. */
	app_palette_init(a);
	return FNL_OK;
}

static FnlResult create_command_pool(App *a)
{
	VkCommandPoolCreateInfo pci = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
		.queueFamilyIndex = VK(a)->queue_family,
	};
	/* Made aside and taken on success: a driver may leave anything in the
	 * out parameter of a refused create, and the teardown destroys what it
	 * finds. */
	VkCommandPool pool = VK_NULL_HANDLE;
	VK_TRY(vkCreateCommandPool(VK(a)->device, &pci, NULL, &pool));
	VK(a)->cmd_pool = pool;
	return FNL_OK;
}

static FnlResult create_sync(App *a)
{
	VkSemaphoreCreateInfo sci = { .sType =
									  VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
	VkFenceCreateInfo fci = {
		.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
		.flags = VK_FENCE_CREATE_SIGNALED_BIT,   /* first wait must not block */
	};
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		/* Aside first, as the pool: a refused create's out parameter is
		 * the driver's to leave undefined. */
		VkSemaphore sem   = VK_NULL_HANDLE;
		VkFence     fence = VK_NULL_HANDLE;
		VK_TRY(vkCreateSemaphore(VK(a)->device, &sci, NULL, &sem));
		VK(a)->img_available[i] = sem;
		VK_TRY(vkCreateFence(VK(a)->device, &fci, NULL, &fence));
		VK(a)->in_flight[i] = fence;
		VK(a)->slot_serial[i] = 0;
		if (VK(a)->present_fence) {
			/* Signalled, as the frame's are: a slot's first present
			 * waits one that has never been used, and a present that
			 * failed may never signal its own (present_fence_stale,
			 * frame.c makes that one again). */
			fence = VK_NULL_HANDLE;
			VK_TRY(vkCreateFence(VK(a)->device, &fci, NULL, &fence));
			VK(a)->present_fence_of[i]    = fence;
			VK(a)->present_fence_stale[i] = false;
		}
	}
	VK(a)->sc_present_fence      = VK_NULL_HANDLE;
	VK(a)->sc_present_fence_slot = -1;
	if (VK(a)->present_fence)
		fnl_log(FNL_LOG_INFO,
				"Vulkan: a retired swapchain waits for its last present's "
				"fence");
	return FNL_OK;
}

/* ---- device lifetime --------------------------------------------------- */

/* The timestamps fnl_frame_gpu_ms() is read from, where the queue keeps
 * time (timestampValidBits) -- every Vulkan driver measured does. Without
 * them the figure is said to be unknown, and nothing else changes. */
static void create_timestamps(App *a)
{
	uint32_t qn = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(VK(a)->phys, &qn, NULL);
	VkQueueFamilyProperties *q = xmalloc(qn * sizeof *q);
	if (!q)
		return;
	vkGetPhysicalDeviceQueueFamilyProperties(VK(a)->phys, &qn, q);
	const uint32_t bits = VK(a)->queue_family < qn
							  ? q[VK(a)->queue_family].timestampValidBits
							  : 0;
	free(q);
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(VK(a)->phys, &props);
	if (bits == 0 || !(props.limits.timestampPeriod > 0.0f))
		return;
	const VkQueryPoolCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
		.queryType = VK_QUERY_TYPE_TIMESTAMP,
		.queryCount = 2 * OVERLAY_MAX_IMAGES,
	};
	if (vkCreateQueryPool(VK(a)->device, &ci, NULL, &VK(a)->ts_pool) !=
			VK_SUCCESS) {
		VK(a)->ts_pool = VK_NULL_HANDLE;
		return;
	}
	VK(a)->ts_ns = (double)props.limits.timestampPeriod;
	VK(a)->ts_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
	if (a->parts) {
		const VkQueryPoolCreateInfo pci = {
			.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
			.queryType = VK_QUERY_TYPE_TIMESTAMP,
			.queryCount = 4 * OVERLAY_MAX_IMAGES,
		};
		if (vkCreateQueryPool(VK(a)->device, &pci, NULL, &VK(a)->ts_parts) !=
			VK_SUCCESS)
			VK(a)->ts_parts = VK_NULL_HANDLE;
	}
}

/* The host's device as the window that made it left it: the second window
 * takes these rather than choosing and creating its own. The caller holds
 * VkHost::lock. */
static void host_publish_device(App *a)
{
	struct VkHost *h = VKH(a);

	h->phys             = VK(a)->phys;
	h->queue_family     = VK(a)->queue_family;
	h->phys_software    = VK(a)->phys_software;
	h->phys_vram_unkept = VK(a)->phys_vram_unkept;
	h->device           = VK(a)->device;
	h->queue            = VK(a)->queue;
	fnl_mutex_lock(&a->lock);
	snprintf(h->gpu_name, sizeof h->gpu_name, "%s", a->gpu_name);
	fnl_mutex_unlock(&a->lock);
	memcpy(h->gpu_want, a->gpu_want, sizeof h->gpu_want);
	h->gpu_index    = a->gpu_index;
	h->msaa_samples = fnl_atomic_load_u32(&a->msaa_samples);
	memcpy(h->pick_list, VK(a)->pick_list, sizeof h->pick_list);
	h->pick_n       = VK(a)->pick_n;
	h->pick_cur     = VK(a)->pick_cur;
	h->pick_publish = VK(a)->pick_publish;
	/* The generation the new device is, which every window that joins it
	 * reads; the loss (VkHost::lost_gen) is behind it. */
	h->generation++;
	VK(a)->generation = h->generation;
	VK(a)->loss_heard = false;
}

/* The window that is not the first: the host's device is its device too, and
 * it is not asked about or chosen again. The caller holds VkHost::lock. */
static FnlResult attach_device(App *a, struct VkHost *h)
{
	/* A window on the host's device is on the host's GPU: a name that is
	 * not the one drawing is not used, and one line says so rather than
	 * leave a caller thinking the window opened where it asked. Where it
	 * did: a name can be the ranking's too (rank.c's open_on()). */
	if ((a->rank_asked_name || a->rank_asked_index > 0) && a->gpu_want[0] &&
		!app_name_has(h->gpu_name, a->gpu_want))
		fnl_log(FNL_LOG_WARN,
				"a second window draws on the host's device (%s); %s, the "
				"GPU asked for, is not used",
				h->gpu_name, a->gpu_want);
	/* The wish is the device's from here: this window may be the one that
	 * makes it again after a loss, or the one left when the other closes,
	 * and the program is to come back on the GPU it was on. */
	memcpy(a->gpu_want, h->gpu_want, sizeof a->gpu_want);
	a->gpu_index = h->gpu_index;
	/* The host's queue family was chosen for the first window's surface, and
	 * presentation support is asked of a surface: ask it of this one rather
	 * than assume the answer carries. A window the shared device cannot
	 * present to is refused where it is built. */
	if (!VK(a)->surfaceless && VK(a)->vk_surface != VK_NULL_HANDLE) {
		VkBool32 yes = VK_FALSE;
		const VkResult sr = vkGetPhysicalDeviceSurfaceSupportKHR(
			h->phys, h->queue_family, VK(a)->vk_surface, &yes);
		if (sr != VK_SUCCESS || !yes)
			return fnl_fail(FNL_ERR_NO_DEVICE,
							"the host's queue family cannot present to this "
							"window");
	}
	VK(a)->phys             = h->phys;
	VK(a)->queue_family     = h->queue_family;
	VK(a)->phys_software    = h->phys_software;
	VK(a)->phys_vram_unkept = h->phys_vram_unkept;
	VK(a)->generation       = h->generation;
	VK(a)->loss_heard       = false;
	/* The host's list: the GPU is the host's, and a move is refused while a
	 * second window is open (gpu_switch_owed()), but the window left when
	 * the other closes must be able to make one. */
	memcpy(VK(a)->pick_list, h->pick_list, sizeof h->pick_list);
	VK(a)->pick_n       = h->pick_n;
	VK(a)->pick_cur     = h->pick_cur;
	VK(a)->pick_publish = h->pick_publish;
	fnl_mutex_lock(&a->lock);
	snprintf(a->gpu_name, sizeof a->gpu_name, "%s", h->gpu_name);
	fnl_mutex_unlock(&a->lock);
	fnl_atomic_store_u32(&a->msaa_samples, h->msaa_samples);
	return create_device(a, h->device);
}

static void destroy_device_objects(App *a, bool save_cache);

/* Everything below the VkInstance, in dependency order. Startup and loss
 * recovery both go through here, so they cannot build different sets.
 *
 * The device is made once for every window on the host, and a window that is
 * not the first borrows it. Where a loss took it down, the last window to
 * destroy its objects destroys the device, and no window makes another until
 * none of them is on the old one -- two devices on one GPU is what Intel's
 * driver does not survive. */
static FnlResult create_device_objects(App *a)
{
	struct VkHost *h = VKH(a);
	FnlResult rc;
	fnl_mutex_lock(&h->lock);
	/* Bounded: a window drawing lets go on its own recovery, and one whose
	 * run is over has the pump do it (fnl_pump()), so what never lets go is
	 * a program that has stopped pumping. Giving up here leaves the loss
	 * raised, and the loop comes back next turn.
	 *
	 * A device whose generation is the lost one is no device to join, even
	 * while it is not NULL: the window still on it destroys it on its own
	 * recovery, and joining it in between -- which a surface loss allows,
	 * the device itself being alive -- rebuilds every object on the dead
	 * generation and reports the loss again the moment it is done. */
	int spins = 0;
	while ((h->device == VK_NULL_HANDLE ||
			h->generation == fnl_atomic_load_u32(&h->lost_gen)) &&
		   h->live > 0) {
		if (++spins > 2500) {
			fnl_mutex_unlock(&h->lock);
			return fnl_fail(FNL_ERR_NO_DEVICE,
							"the device is still held by another window");
		}
		fnl_mutex_unlock(&h->lock);
		fnl_sleep_seconds(0.002);
		fnl_mutex_lock(&h->lock);
	}
	if (h->device == VK_NULL_HANDLE) {
		rc = pick_device(a);
		if (rc == FNL_OK)
			rc = create_device(a, VK_NULL_HANDLE);
		if (rc == FNL_OK)
			host_publish_device(a);
	} else {
		rc = attach_device(a, h);
	}
	if (rc == FNL_OK)
		h->live++;
	fnl_mutex_unlock(&h->lock);
	FNL_TRY(rc);
	/* Here and not at the pick, which a window on the host's device makes
	 * none of. */
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(VK(a)->phys, &props);
	const VkPhysicalDeviceLimits *lim = &props.limits;
	uint32_t side = lim->maxImageDimension2D;
	VK(a)->max_image_side = side;
	if (side > lim->maxFramebufferWidth)
		side = lim->maxFramebufferWidth;
	if (side > lim->maxFramebufferHeight)
		side = lim->maxFramebufferHeight;
	VK(a)->max_target_side = side;
	/* Said only where there was a choice -- the inventory is one line on
	 * most machines, and that line is the answer. */
	if (VK(a)->pick_n > 1)
		fnl_log(FNL_LOG_INFO, "GPU in use: %s", props.deviceName);
	/* The first window published at its pick; a later one, whose device is
	 * the host's, publishes the list it was handed here. */
	if (VK(a)->pick_publish)
		app_gpu_list_publish(a, VK(a)->pick_list, VK(a)->pick_n,
							 VK(a)->pick_cur);
	FNL_TRY(query_surface_info(a));

	FNL_TRY(create_command_pool(a));
	create_timestamps(a);
	FNL_TRY(create_render_pass(a));
	FNL_TRY(create_pipeline_cache(a));
	/* The three ask for their pipelines, and the batch builds them once all
	 * are asked for (build_pipelines()). It is built only where every one
	 * of the three succeeded, and its modules go whichever failed. */
	PipelineBatch batch = { .n_jobs = 0 };
	VK(a)->pipes        = &batch;
	FnlResult brc       = create_text_pipeline(a);
	if (brc >= 0)
		brc = create_overlay_pipelines(a);
	/* A prefix with a device and without the scene's objects, which the
	 * teardown below has to be safe on: what a GPU reset again as it is
	 * recovered leaves. */
	if (brc >= 0 && FNL_FAULT("vk-before-scene"))
		brc = fnl_fail(FNL_ERR_SYSTEM, "FNL_FAULT: before the scene's "
									   "objects");
	/* After the render pass: the scene's passes reuse its depth format. The
	 * images come and go with the scene resolution (see scene_set_size). */
	if (brc >= 0)
		brc = create_scene_objects(a);
	VK(a)->pipes        = NULL;
	const FnlResult prc = build_pipelines(a, &batch, brc >= 0);
	FNL_TRY(brc);
	FNL_TRY(prc);

	/* No unwinding on failure, deliberately: the caller pairs this with
	 * destroy_device_objects(), which is safe on any prefix because every
	 * handle is VK_NULL_HANDLE until the call that fills it succeeded. */
	const FnlResult sr = create_swapchain(a, VK_NULL_HANDLE);
	if (sr < 0 && sr != FNL_ERR_DEVICE_LOST && VK(a)->hdr &&
		!VK(a)->surfaceless && !a->color_named) {
		/* A surface can list the pair and its swapchain still be refused:
		 * SDR, from the format up, and once -- the pair is not taken again
		 * until something is another (RendererState::pq_refused). */
		fnl_log(FNL_LOG_WARN, "the surface refused a PQ swapchain (%s); SDR "
							  "instead", fnl_last_error());
		VK(a)->pq_refused = true;
		destroy_device_objects(a, false);
		return create_device_objects(a);
	}
	FNL_TRY(sr);
	FNL_TRY(create_sync(a));
	VK(a)->built = true;
	return FNL_OK;
}

/* create_sync()'s objects, the frame slots': their acquires and presents
 * named the swapchain just destroyed. */
static void destroy_sync(App *a)
{
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
		vkDestroySemaphore(VK(a)->device, VK(a)->img_available[i], NULL);
		vkDestroyFence(VK(a)->device, VK(a)->in_flight[i], NULL);
		vkDestroyFence(VK(a)->device, VK(a)->present_fence_of[i], NULL);
		VK(a)->img_available[i]    = VK_NULL_HANDLE;
		VK(a)->in_flight[i]        = VK_NULL_HANDLE;
		VK(a)->present_fence_of[i] = VK_NULL_HANDLE;
	}
	VK(a)->sc_present_fence      = VK_NULL_HANDLE;
	VK(a)->sc_present_fence_slot = -1;
}

/* The reverse, and safe on a lost device: destroying objects stays legal, and
 * the idle waits report the loss rather than blocking, so their results are
 * ignored. `save_cache` is false when the device is gone -- the read-back
 * fails. */
static void destroy_device_objects(App *a, bool save_cache)
{
	if (VK(a)->device == VK_NULL_HANDLE)
		return;
	struct VkHost *h = VKH(a);
	VK(a)->built     = false;

	/* A device the drain finds lost has no cache worth keeping, whatever
	 * the caller expected of it. */
	if (vk_device_wait_idle(a) == VK_ERROR_DEVICE_LOST)
		save_cache = false;
	vk_handover_end(a, true);
	vkDestroyQueryPool(VK(a)->device, VK(a)->ts_pool, NULL);
	VK(a)->ts_pool = VK_NULL_HANDLE;
	vkDestroyQueryPool(VK(a)->device, VK(a)->ts_parts, NULL);
	VK(a)->ts_parts = VK_NULL_HANDLE;
	memset(VK(a)->ts_unread, 0, sizeof VK(a)->ts_unread);

	shown_stop(a);
	reap_stop(a);
	free_all_retired(a);
	vk_uploads_drain(a); /* their command buffers go back to the pool below */
	/* Ahead of the slots' fences: the live swapchain retires with its last
	 * present's, as one retired mid-run does (swapchain_hand_over()), and
	 * waits it before the handle goes. Destroyed first, that fence would go
	 * while the presentation engine may still be about to signal it, and
	 * the swapchain with nothing waited -- the idle above is the queue's
	 * word, not the engine's (vk_state.h, present_fence). */
	destroy_swapchain(a);
	destroy_sync(a);

	destroy_instance_buffers(a, OVERLAY_MAX_IMAGES, VK(a)->readback,
							 &VK(a)->readback_mem, VK(a)->readback_map);
	VK(a)->readback_bytes = 0;
	VK(a)->readback_n     = 0;
	destroy_instance_buffers(a, 1, VK(a)->snap_buf, &VK(a)->snap_mem,
							 VK(a)->snap_map);
	VK(a)->snap_bytes = 0;
	app_still_detach(a);
	vk_still_free(a);
	/* The scanout buffers imported go with the device that imported them;
	 * the backend's own stay. The next device asks for them afresh. */
	if (VK(a)->bridge->scan_free) {
		for (int i = 0; i < SCAN_SLOTS; i++)
			VK(a)->bridge->scan_free(a, i);
	}
	VK(a)->scan_direct = VK(a)->scan_refused = false;
	vkDestroyCommandPool(VK(a)->device, VK(a)->cmd_pool, NULL);
	memset(VK(a)->scan_cmd, 0, sizeof VK(a)->scan_cmd);
	if (save_cache)
		save_pipeline_cache(a);
	vkDestroyPipelineCache(VK(a)->device, VK(a)->pipeline_cache, NULL);
	/* The caller's images' objects go with the device, and the pool that held
	 * their sets is destroyed below; only the renderer's own memory is let go
	 * here, leaving each FnlImage to upload its copy again on the next
	 * device (vk_images_device_gone()). One destroyed inside the recording
	 * that was still open is let go here too, before the pool takes its set
	 * (vk_images_retire()). */
	vk_images_retire(a);
	vk_images_device_gone(a);
	destroy_overlay_pipelines(a);
	destroy_text_pipeline(a);
	destroy_scene_objects(a);
	vkDestroyRenderPass(VK(a)->device, VK(a)->encode_pass, NULL);
	VK(a)->encode_pass = VK_NULL_HANDLE;
	vkDestroyRenderPass(VK(a)->device, VK(a)->render_pass, NULL);
	vkDestroyRenderPass(VK(a)->device, VK(a)->render_pass_load, NULL);
	/* The device is every window's: the last one out destroys it, and the
	 * ones before leave it to the window still drawing (or rebuilding) on
	 * it. A count of zero is what lets the next window make one. */
	fnl_mutex_lock(&h->lock);
	if (h->live > 0)
		h->live--;
	if (h->live == 0 && h->device == VK(a)->device) {
		vkDestroyDevice(VK(a)->device, NULL);
		h->device = VK_NULL_HANDLE;
		h->queue  = VK_NULL_HANDLE;
	}
	fnl_mutex_unlock(&h->lock);

	VK(a)->device         = VK_NULL_HANDLE;
	VK(a)->queue          = VK_NULL_HANDLE;
	VK(a)->cmd_pool       = VK_NULL_HANDLE;
	VK(a)->cmd_spare_n    = 0; /* freed with the pool */
	VK(a)->pipeline_cache = VK_NULL_HANDLE;
	VK(a)->render_pass    = VK_NULL_HANDLE;
	VK(a)->render_pass_load = VK_NULL_HANDLE;
	VK(a)->swapchain      = VK_NULL_HANDLE;
	VK(a)->image_count    = 0;

	/* Per-frame bookkeeping that named the objects just destroyed. */
	a->frame   = 0;
	a->resized = false;
	/* The scene image went too, and a recovery onto the same window size
	 * rebuilds nothing else, so the loop must be told nothing is asked for. */
	a->draw_scene_w = a->draw_scene_h = SCENE_NATIVE;
}

/* A move between KMS's two paths (VkBridge::path_stale), the device kept:
 * the GPU is the same either way, so only the surface, the swapchain and
 * the frame slots that named it are made again. Rebuilt whole, the device
 * cost a single window 120 to 134 ms without a frame going to vsync on and
 * 51 to 84 going off on black -- every GPU listed again, llvmpipe's too,
 * and the device and its objects made anew (DESIGN *So vsync off takes
 * the copy path*). 1 when done. 0 where the new surface is made but wants
 * another device, queue or format: the whole rebuild follows on it, the
 * flags saying so. -1 where no surface could be made: the flags say a
 * surface lost, which the next pass rebuilds whole. */
static int path_switch_keep(App *a)
{
	/* One still held from a switch before: the output is the backend's
	 * again before this one decides anything. */
	vk_handover_end(a, true);
	/* Every submit is done with that, and said to be: the slots' serials go
	 * with their fences (create_sync()), and a screenshot on its way would
	 * wait for a frame after it to say so (vk_still_poll()), which a window
	 * at rest does not draw. */
	if (vk_device_wait_idle(a) == VK_SUCCESS)
		VK(a)->done_serial = VK(a)->submit_serial;
	shown_stop(a);
	reap_stop(a);
	free_all_retired(a);
	/* From the display path, its frame stays on the output for the copy
	 * path's first to replace (vk_handover_begin()). */
	const bool aside =
		VK(a)->bridge->display_keep && VK(a)->bridge->display_keep(a);
	if (aside)
		vk_handover_begin(a);
	else
		destroy_swapchain(a);
	destroy_sync(a);
	/* The copy path's imports of the backend's pair: the display path
	 * takes the CRTC, and the pair it comes back to may be another. */
	if (VK(a)->bridge->scan_free)
		for (int i = 0; i < SCAN_SLOTS; i++)
			VK(a)->bridge->scan_free(a, i);
	if (!aside)
		vkDestroySurfaceKHR(VK(a)->instance, VK(a)->vk_surface, NULL);
	VK(a)->vk_surface = VK_NULL_HANDLE;
	BACKEND(a)->present_window_renew(a);
	if (FNL_FAULT("create-surface") || create_surface(a) < 0) {
		vk_handover_end(a, true);
		return -1;
	}
	a->surface_lost = false;
	/* A display surface is one device's alone; any other is asked whether
	 * the queue the device has can present to it. */
	bool fits = VK(a)->surface_phys == VK_NULL_HANDLE ||
				VK(a)->surface_phys == VK(a)->phys;
	if (fits && !VK(a)->surfaceless) {
		VkBool32 yes = VK_FALSE;
		fits = vkGetPhysicalDeviceSurfaceSupportKHR(
				   VK(a)->phys, VK(a)->queue_family, VK(a)->vk_surface,
				   &yes) == VK_SUCCESS &&
			   yes;
	}
	/* The render pass, the pipelines and the scene's targets are made in
	 * the surface's format: another one rebuilds them all. */
	const VkSurfaceFormatKHR was_format = VK(a)->surf_format;
	const VkFormat was_color            = VK(a)->color_format;
	const bool was_hdr                  = VK(a)->hdr;
	if (fits && query_surface_info(a) < 0)
		fits = false;
	fits = fits && VK(a)->surf_format.format == was_format.format &&
		   VK(a)->surf_format.colorSpace == was_format.colorSpace &&
		   VK(a)->color_format == was_color && VK(a)->hdr == was_hdr;
	if (!fits || create_swapchain(a, VK_NULL_HANDLE) < 0 ||
		create_sync(a) < 0) {
		vk_handover_end(a, true);
		a->device_lost = true;
		return 0;
	}
	/* A fresh img_cmd_gen is all zeroes and record_gen is never zero, so
	 * every command buffer of the new swapchain records afresh. */
	a->record_gen++;
	/* The size asked again after the swapchain that found the path stale
	 * (recreate_swapchain()) is the swapchain just made, as after a whole
	 * rebuild (destroy_device_objects()). Left asked, the next frame made
	 * the swapchain again before a frame went to it: a refresh more of
	 * every switch, and a second display swapchain's images and checking
	 * commits. */
	a->resized = false;
	return 1;
}

/* Rebuild everything below the instance. The VkInstance and the native window
 * survive either loss; the physical device is re-picked, since a loss can mean
 * the GPU itself went.
 *
 * Every way out must leave a loss flag raised unless the device is up: the
 * loop's only question is lost(), asked again the moment this returns. A
 * device loss keeps device_lost to the last line; a surface loss hands over to
 * it below. DESIGN *Device and surface loss*. */
static void recover_from_loss(App *a)
{
	/* Spent here: a retry after this pass failed is a loss like any other,
	 * said as one and paced as one. */
	const bool remake = a->surface_remake;
	a->surface_remake = false;
	const bool path_switch = VK(a)->path_switch;
	VK(a)->path_switch     = false;
	/* Another GPU's driver may take the PQ swapchain this one's refused. */
	if (a->gpu_switching)
		VK(a)->pq_refused = false;
	/* The device alive though a flag says it is to be made again: a kept
	 * one the new surface did not fit, whose pipelines are worth saving. */
	bool alive = false;
	if (remake && path_switch && !a->device_lost && !a->gpu_switching &&
		VK(a)->device != VK_NULL_HANDLE) {
		const double t0 = now_seconds();
		const int kept  = path_switch_keep(a);
		if (kept > 0) {
			fnl_log(FNL_LOG_INFO, "the surface is made again for the way "
					"vsync asks for, the device kept (%.0f ms)",
					(now_seconds() - t0) * 1e3);
			return;
		}
		if (kept < 0)
			return; /* still gone; the loop retries and rechecks quit */
		fnl_log(FNL_LOG_INFO, "the surface made for the way vsync asks for "
				"wants the device made again");
		alive = true;
	}
	/* The device is every window's, so its rebuilding is too: a loss on one
	 * window is the host's, and each other window on this generation finds
	 * it through lost() and destroys its own objects, so that the last one
	 * out can destroy the device (destroy_device_objects()) before any
	 * window makes the next (create_device_objects()). Signalled once; the
	 * rebuild ends it by giving the device a new generation. Not by a window
	 * whose own build failed on it, a swapchain refused or no memory: it
	 * lets go and joins it again, and the others draw on. */
	struct VkHost *h = VKH(a);
	fnl_mutex_lock(&h->lock);
	const int users = h->users;
	fnl_mutex_unlock(&h->lock);
	/* Another window's surface made again took the device: nothing is lost
	 * here either, and no driver is waited for. */
	bool remade = false;
	if (users > 1) {
		const uint32_t gen = VK(a)->generation;
		if ((VK(a)->built || VK(a)->loss_heard) &&
			fnl_atomic_load_u32(&h->lost_gen) != gen) {
			/* Ahead of the generation, which is what a window looks at. */
			fnl_atomic_store_bool(&h->lost_remade, remake);
			fnl_atomic_store_u32(&h->lost_gen, gen);
			fnl_log(remake ? FNL_LOG_INFO : FNL_LOG_ERROR,
					"the device is every window's -- all %d rebuild", users);
			/* A window closed and not yet given back has no render thread to
			 * find it: the pump lets go of its objects (fnl_pump()). */
			app_wakeup(a);
		} else if (!a->device_lost && !a->surface_lost) {
			remade = fnl_atomic_load_bool(&h->lost_remade);
		}
		a->device_lost = true;
	}
	/* A move to another GPU was said by the loop (gpu_switch_owed()). */
	if (remake)
		fnl_log(FNL_LOG_INFO, "the surface is made again %s",
				path_switch ? "for the way vsync asks for"
				: hdr_granted(a) != VK(a)->hdr ? "for another colour"
				: VK(a)->hdr                   ? "for its PQ swapchain"
											   : "for the output's new mode");
	else if (remade)
		fnl_log(FNL_LOG_INFO, "the device is made again with another "
							  "window's surface");
	else if (VK(a)->surface_tried && !a->device_lost)
		fnl_log(FNL_LOG_INFO, "the surface tried is not to be had; made "
							  "again");
	else if (!a->gpu_switching)
		fnl_log(FNL_LOG_ERROR, "%s lost -- rebuilding",
				a->surface_lost ? "surface" : "device");
	VK(a)->surface_tried = false;

	/* The gap's picture under the swapchain before it goes
	 * (FnlBackendVtbl::present_window_hold). */
	BACKEND(a)->present_window_hold(a);
	/* A move or a surface made again leaves the device alive, so the
	 * pipelines it compiled are kept in its own cache file; a move to
	 * another kernel driver is a renderer swap (renderer_swap()) and never
	 * comes here. No read-back from a lost one. */
	destroy_device_objects(a, (remake || a->gpu_switching) &&
								  (!a->device_lost || alive));

	/* After the swapchain that was using it, never before. */
	if (a->surface_lost) {
		vkDestroySurfaceKHR(VK(a)->instance, VK(a)->vk_surface, NULL);
		VK(a)->vk_surface = VK_NULL_HANDLE;
		/* A move to another GPU presents into a window of its own, which a
		 * driver before has not claimed (FnlBackendVtbl::
		 * present_window_renew); so does a move between KMS's two paths,
		 * whose display path is lent the node the copy path's last flip may
		 * still be owed on -- read by the driver's thread, that event is
		 * handed to its handler as an image of its own. */
		if (a->gpu_switching || path_switch)
			BACKEND(a)->present_window_renew(a);
		if (FNL_FAULT("create-surface") || create_surface(a) < 0)
			return;        /* still gone; the loop retries and rechecks quit */
		/* The surface is back and the device is not, so the second flag takes
		 * over for the rest of the rebuild. */
		a->surface_lost = false;
		a->device_lost  = true;
	}

	/* A driver mid-reset can refuse to open the device for a moment. A
	 * surface made again on request, this window's or another's, or a move
	 * to another GPU, has no reset behind it. */
	if (!remake && !remade && !a->gpu_switching)
		fnl_sleep_seconds(0.2);

	/* Neither pick_device() nor query_surface_info() can report a lost
	 * surface -- they would read it as "no device" and "no formats" -- so ask
	 * something that can first. */
	/* Not on a move, which lost nothing, and whose surface may be another
	 * device's display that the device in VK(a)->phys cannot be asked
	 * about (KMS); nor where there is no surface to have lost. */
	VkSurfaceCapabilitiesKHR caps;
	if (!a->gpu_switching && VK(a)->vk_surface != VK_NULL_HANDLE &&
		vk_lost(a, vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
					   VK(a)->phys, VK(a)->vk_surface, &caps)))
		return;            /* still gone; the loop retries and rechecks quit */

	if (FNL_FAULT("recover-objects") || create_device_objects(a) < 0)
		return;            /* a flag is still raised; the loop comes back */

	/* A fresh img_cmd_gen is all zeroes and record_gen is never zero, so
	 * every command buffer of the new swapchain records afresh. */
	a->record_gen++;
	a->device_lost = false;

	fnl_log(FNL_LOG_INFO, "rebuilt on %s", a->gpu_name);
}

/* ---- the renderer seam ----------------------------------------------------
 *
 * This file's half of renderer.h. The adapters exist where the internal
 * signature and the seam's differ. */

/* The seam's last entry, so the renderer's state dies here. */
static void vk_destroy_instance(App *a)
{
	if (!a->renderer_state)
		return;
	struct VkHost *h = VKH(a);
	bool last = false;
	if (h) {
		/* The display is this window's, the instance every window's: the
		 * display goes back under the lock, and the instance only with the
		 * last window attached to it. */
		fnl_mutex_lock(&h->lock);
		if (VK(a)->instance && VK(a)->vk_display != VK_NULL_HANDLE) {
			/* A display the bridge acquired is handed back, which is also
			 * where the driver lets go of the descriptor it was lent
			 * (VK_EXT_direct_mode_display); the entry is looked up because
			 * only that bridge enables the extension. */
			PFN_vkReleaseDisplayEXT release =
				(PFN_vkReleaseDisplayEXT)vkGetInstanceProcAddr(
					VK(a)->instance, "vkReleaseDisplayEXT");
			if (release)
				release(VK(a)->surface_phys, VK(a)->vk_display);
		}
		/* And one kept for vsync on to take back (surface_kms.c). */
		if (VK(a)->instance && VK(a)->bridge &&
			VK(a)->bridge->display_end)
			VK(a)->bridge->display_end(a);
		if (VK(a)->bridge && VK(a)->bridge->output_end)
			VK(a)->bridge->output_end(a);
		if (h->users > 0)
			h->users--;
		last = h->users == 0;
		if (last && h->instance) {
			vkDestroyInstance(h->instance, NULL);
			h->instance = VK_NULL_HANDLE;
		}
		fnl_mutex_unlock(&h->lock);
		if (last) {
			free(h->dev_exts);
			fnl_mutex_destroy(&h->lock);
			fnl_mutex_destroy(&h->queue_lock);
			free(h);
			a->host->renderer_host = NULL;
		}
	}
	free(a->renderer_state);
	a->renderer_state = NULL;
}

static void vk_destroy_surface(App *a)
{
	if (VK(a)->instance && VK(a)->vk_surface) {
		vkDestroySurfaceKHR(VK(a)->instance, VK(a)->vk_surface, NULL);
		VK(a)->vk_surface = VK_NULL_HANDLE;
	}
}

/* The host's queue, shared by the windows on it. */
VkResult vk_queue_submit(App *a, uint32_t n, const VkSubmitInfo *s, VkFence f)
{
	struct VkHost *h = VKH(a);
	fnl_mutex_lock(&h->queue_lock);
	const VkResult r = vkQueueSubmit(VK(a)->queue, n, s, f);
	fnl_mutex_unlock(&h->queue_lock);
	return r;
}

VkResult vk_queue_present(App *a, const VkPresentInfoKHR *p)
{
	struct VkHost *h = VKH(a);
	fnl_mutex_lock(&h->queue_lock);
	const VkResult r = vkQueuePresentKHR(VK(a)->queue, p);
	fnl_mutex_unlock(&h->queue_lock);
	return r;
}

VkResult vk_queue_wait_idle(App *a)
{
	struct VkHost *h = VKH(a);
	fnl_mutex_lock(&h->queue_lock);
	const VkResult r = vkQueueWaitIdle(VK(a)->queue);
	fnl_mutex_unlock(&h->queue_lock);
	return r;
}

/* This window's own frames waited out, and nothing else: every submit that
 * names its scene images and their descriptors is a frame submit carrying
 * one of these fences, which are each signalled or pending a submit. Unlike
 * vkQueueWaitIdle() it takes no queue lock and does not wait for another
 * window's work or a present, so a resize with an antialiased scene does not
 * stall the rest of the host. A loss may leave a fence no submit will signal
 * (frame_bail()), and a one-shot carries none, so those take the queue's
 * drain instead. */
VkResult vk_frames_idle(App *a)
{
	if (a->device_lost || a->surface_lost || VK(a)->oneshot_pending) {
		const VkResult r = vk_queue_wait_idle(a);
		if (r == VK_SUCCESS)
			VK(a)->oneshot_pending = false;
		return r;
	}
	/* A swapchain's build that waits here may have no fences yet: they are
	 * made after it (create_sync()), and what takes them away, a change of
	 * path that keeps the device as well (path_switch_keep()), drains the
	 * queue first. */
	VkFence f[MAX_FRAMES_IN_FLIGHT];
	uint32_t n = 0;
	for (int i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
		if (VK(a)->in_flight[i] != VK_NULL_HANDLE)
			f[n++] = VK(a)->in_flight[i];
	return n > 0
			   ? vkWaitForFences(VK(a)->device, n, f, VK_TRUE, UINT64_MAX)
			   : VK_SUCCESS;
}

/* vkDeviceWaitIdle() is every queue's: Vulkan asks host access to all of
 * them to be externally synchronised. The host has one queue, submitted on
 * by every window, so it takes the same lock the queue's own calls do. */
VkResult vk_device_wait_idle(App *a)
{
	if (VK(a)->device == VK_NULL_HANDLE)
		return VK_SUCCESS;
	struct VkHost *h = VKH(a);
	fnl_mutex_lock(&h->queue_lock);
	const VkResult r = vkDeviceWaitIdle(VK(a)->device);
	fnl_mutex_unlock(&h->queue_lock);
	return r;
}

static void vk_wait_idle(App *a)
{
	(void)vk_device_wait_idle(a);
}

/* The window's own loss, or the host's: a device lost on another window is
 * this one's too (recover_from_loss() says which generation went). Lock-free,
 * since the loop asks it every turn. */
static bool vk_is_lost(const App *a)
{
	if (a->device_lost || a->surface_lost)
		return true;
	const struct VkHost *h = VKH(a);
	return h && VK(a)->device != VK_NULL_HANDLE &&
		   fnl_atomic_load_u32(&h->lost_gen) == VK(a)->generation;
}

/* A display surface names its mode (VkDisplaySurfaceCreateInfoKHR), so
 * another mode is another surface, through the loss path: the format the
 * render pass and pipelines are built on is the surface's, which is why a
 * lost surface takes the device with it. A headless surface -- the copy
 * path -- takes any extent, and the swapchain follows the size published
 * with the mode as it follows any other. But for an output that answers the
 * HDR ask otherwise than the one before it: the images are of the colour
 * the last could show, and PQ on an output that takes none is a wrong
 * picture. Not for a colour space the program named, which is refused where
 * the output lacks it and would be again. */
static void vk_remake_surface(App *a)
{
	const VkBridge *b    = VK(a)->bridge;
	app_publish_hdr_offered(a, hdr_offered(a));
	const bool hdr_moved =
		b->display_hdr && !a->color_named && hdr_granted(a) != VK(a)->hdr;
	if ((VK(a)->present_copy && !hdr_moved) || a->surface_lost)
		return;
	a->surface_lost = true;
	a->surface_remake = true;
	/* Off an output in HDR the frames may go by the display path again,
	 * which is a move between KMS's two paths and wants what one does. */
	if (hdr_moved && b->path_stale &&
		b->path_stale(a, fnl_atomic_load_bool(&a->vsync)))
		VK(a)->path_switch = true;
}

/* The surface asked again whether it lists the pair: a driver may list it by
 * the monitor the window is on and by whether HDR is on there. */
static void pq_look(App *a)
{
	if (VK(a)->surfaceless || VK(a)->bridge->display_hdr)
		return;
	uint32_t n = 0;
	if (vkGetPhysicalDeviceSurfaceFormatsKHR(VK(a)->phys, VK(a)->vk_surface,
											 &n, NULL) != VK_SUCCESS || !n)
		return;
	VkSurfaceFormatKHR *formats = xmalloc(n * sizeof *formats);
	if (!formats)
		return;
	VkSurfaceFormatKHR hdr;
	if (vk_listed(vkGetPhysicalDeviceSurfaceFormatsKHR(
			VK(a)->phys, VK(a)->vk_surface, &n, formats)) == VK_SUCCESS)
		VK(a)->pq_listed = hdr_available(a, formats, n, &hdr);
	free(formats);
	app_publish_hdr_offered(a, hdr_offered(a));
}

/* The window on another output, or HDR switched on the one it is on, where
 * that is the renderer's to notice (VkBridge::output_moved). False where the
 * colour asked for is answered otherwise there, and the surface is made
 * again. */
bool vk_output_follow(App *a)
{
	if (!VK(a)->bridge->output_moved || !VK(a)->bridge->output_moved(a))
		return true;
	pq_look(a);
	if (a->color_named || hdr_granted(a) == VK(a)->hdr)
		return true;
	a->surface_lost = a->surface_remake = true;
	return false;
}

/* The render pass, the pipelines and the caller's own are built for the
 * window's format, so another colour is a rebuild, by the loss path; where
 * the surface answers with the one it is drawn in there is none. A PQ
 * swapchain the driver refused is asked for again. */
static void vk_recolour(App *a)
{
	VK(a)->pq_refused = false;
	pq_look(a);
	if (hdr_granted(a) == VK(a)->hdr)
		return;
	if (VK(a)->bridge->display_hdr) {
		vk_remake_surface(a);
		return;
	}
	a->surface_lost = a->surface_remake = true;
}

static const char *vk_device_name(const App *app)
{
	/* A per-thread snapshot under App::lock, as fnl_output_name() takes:
	 * pick_device() rewrites the buffer from the render thread on recovery.
	 * The const is cast away for the lock, as api_state.c does. */
	static FNL_THREAD_LOCAL char snap[GPU_NAME_MAX];
	App *a = (App *)app;

	fnl_mutex_lock(&a->lock);
	memcpy(snap, a->gpu_name, sizeof snap);
	fnl_mutex_unlock(&a->lock);
	snap[sizeof snap - 1] = '\0';
	return snap[0] ? snap : "(no device)";
}

static const char *vk_current_present_mode(const App *a)
{
	/* The answer is a literal in .rodata, so only the enum crosses threads --
	 * which is why that field is atomic. */
	return present_mode_name(vk_present_mode(a));
}

/* VK_EXT_memory_budget's heap usage, this process's, over the device-local
 * heaps -- on an integrated GPU the system's memory, which is what it draws
 * from. False where the device has no budget to read. */
static bool vk_gpu_memory(App *a, double *mib)
{
	if (VK(a)->phys == VK_NULL_HANDLE || !VK(a)->memory_budget)
		return false;
	VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT,
	};
	VkPhysicalDeviceMemoryProperties2KHR props = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2_KHR,
		.pNext = &budget,
	};
	VK(a)->get_memory2(VK(a)->phys, &props);
	VkDeviceSize used = 0;
	for (uint32_t i = 0; i < props.memoryProperties.memoryHeapCount; i++)
		if (props.memoryProperties.memoryHeaps[i].flags &
			VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
			used += budget.heapUsage[i];
	*mib = (double)used / (1024.0 * 1024.0);
	return true;
}

/* Vulkan's WSI reports no occlusion -- VK_SUBOPTIMAL_KHR is about the
 * surface's properties, not about what sits on the window -- so the window
 * server is asked, where it says (VkBridge::occluded: a Mac's), and the
 * answer is otherwise no. Wayland's frame invitation covers it anyway; on
 * Win32 a covered window still renders, and only a minimized one is
 * parked, by the backend half. */
static bool vk_occluded(App *a)
{
	const VkBridge *b = a->renderer_state ? VK(a)->bridge : NULL;
	return b && b->occluded && b->occluded(a);
}

const FnlRendererVtbl fnl_renderer_vulkan = {
	.name                  = "Vulkan",
	.api                   = FNL_RENDERER_VULKAN,
	.key                   = "vulkan",
	.draws_overlay         = true,
	/* The passes and the fetch are built unconditionally. What a device may
	 * still refuse is the memory for a target, which is scene_set_size()'s
	 * answer and not this one. */
	.offscreen_scene       = true,
	/* The resolve and its history: drawn by every renderer a build has, and a
	 * build that has not got one leaves the field out -- what
	 * fnl_set_antialias() reads to leave the window at FNL_AA_NONE there. */
	.temporal_upscale = true,
	.create_instance       = create_instance,
	.destroy_instance      = vk_destroy_instance,
	.create_surface        = create_surface,
	.destroy_surface       = vk_destroy_surface,
	.list_gpus             = vk_list_gpus,
	/* Any thread may use a VkDevice; the queue is the caller's to keep to
	 * one at a time, which the frame loop does. */
	.thread_enter          = renderer_noop,
	.thread_leave          = renderer_noop,
	.create_device_objects = create_device_objects,
	.destroy_device_objects = destroy_device_objects,
	.recreate_swapchain    = recreate_swapchain,
	.present_mode_matches  = vk_present_mode_matches,
	.present_waits         = vk_present_waits,
	.shown_wait            = vk_shown_wait,
	.retire_tick           = vk_retire_tick,
	.retiring              = vk_retiring,
	.scale_changed         = text_set_scale,
	.set_scene_size        = scene_set_size,
	.draw_frame            = draw_frame,
	.wait_idle             = vk_wait_idle,
	.lost                  = vk_is_lost,
	.recover               = recover_from_loss,
	.remake_surface        = vk_remake_surface,
	.recolour              = vk_recolour,
	.occluded              = vk_occluded,
	.max_samples           = vk_max_samples,
	.active_samples        = vk_active_samples,
	.gpu_time_poll         = vk_gpu_time_poll,
	.device_name           = vk_device_name,
	.gpu_memory            = vk_gpu_memory,
	.present_mode_name     = vk_current_present_mode,
	.overlay_flush_rects   = vk_overlay_flush_rects,
	.overlay_flush_shapes  = vk_overlay_flush_shapes,
	.image_supported       = vk_image_supported,
	.overlay_image         = vk_overlay_image,
	.image_free            = vk_image_free,
	.overlay_scissor       = vk_overlay_scissor,
	.text_end              = vk_text_end,
	.glyphs_upload         = vk_glyphs_upload,
	.overlay_cover         = vk_overlay_cover,
	.cover_release         = vk_cover_release,
	.still_prepare         = vk_still_prepare,
	.still_poll            = vk_still_poll,
	.still_free            = vk_still_free,
	.pixels_created        = vk_pixels_created,
	.pixels_lost           = vk_pixels_lost,
	.pixels_record         = vk_pixels_record,
	.prewarm               = vk_prewarm,
	.prewarm_end           = vk_prewarm_end,
};

/* ---- the public Vulkan interop --------------------------------------------
 *
 * include/fenestal/fnl_vulkan.h: what device the caller is on, what a
 * pipeline must be compatible with, and where to record.
 *
 * Each refuses an App that another renderer draws: a build may have several,
 * and every one's interop is exported. Each reads the renderer's state,
 * which a loss or a move frees on the render thread, so each is that
 * thread's, says so in the header, and refuses any other thread -- but for
 * the device's own, which a preparation job may ask too (app_device_ours()):
 * a layout's format is rewritten on the render thread by a surface rebuild
 * before it declares the device lost (app_renderer_state_ours()). */

bool fnl_vulkan_gpu(App *a, FnlVulkanGpu *out)
{
	if (!a || !out || !app_device_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		!VK(a)->device)
		return false;
	const FnlVulkanGpu gpu = {
		.instance        = VK(a)->instance,
		.physical_device = VK(a)->phys,
		.device          = VK(a)->device,
		.queue           = VK(a)->queue,
		.queue_family    = VK(a)->queue_family,
		.pipeline_cache  = VK(a)->pipeline_cache,
		.get_instance_proc_addr = fnl_vkGetInstanceProcAddr,
		.api_version     = VK(a)->api_version,
	};
	*out = gpu;
	return true;
}

/* The guard is fnl_vulkan_gpu()'s: the window's own render thread or its
 * preparation job, with its renderer state, so that the device behind the
 * queue is this window's. The queue is then taken under the host's lock, as
 * every submit of the library is, which is what another window's thread on
 * the same queue needs. */
VkResult fnl_vulkan_queue_submit(App *a, uint32_t count,
								 const VkSubmitInfo *submits, VkFence fence)
{
	if (!a || !app_device_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		!VK(a)->device)
		return VK_ERROR_INITIALIZATION_FAILED;
	return vk_queue_submit(a, count, submits, fence);
}

VkResult fnl_vulkan_queue_wait_idle(App *a)
{
	if (!a || !app_device_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		!VK(a)->device)
		return VK_ERROR_INITIALIZATION_FAILED;
	return vk_queue_wait_idle(a);
}

bool fnl_vulkan_scene_layout(App *a, FnlSceneTarget t,
							 FnlVulkanSceneLayout *out)
{
	if (!a || !out || !app_renderer_state_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		t < 0 || t >= FNL_TARGET_COUNT)
		return false;

	VkRenderPass          pass;
	VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;

	switch (t) {
	case FNL_TARGET_DIRECT:    pass = VK(a)->render_pass;   break;
	case FNL_TARGET_OFFSCREEN: pass = VK(a)->scene_pass;    break;
	case FNL_TARGET_OFFSCREEN_MS:
		pass = VK(a)->scene_pass_ms;
		samples = scene_samples(a);
		break;
	case FNL_TARGET_TRANSFER: {
		/* No pass: the copy's format alone, where the window may ask for
		 * it (create_render_pass()). */
		if (VK(a)->render_pass_load == VK_NULL_HANDLE)
			return false;
		const FnlVulkanSceneLayout copy = {
			.render_pass  = VK_NULL_HANDLE,
			.subpass      = 0,
			.samples      = VK_SAMPLE_COUNT_1_BIT,
			.color_format = VK(a)->color_format,
			.depth_format = VK_FORMAT_UNDEFINED,
		};
		*out = copy;
		return true;
	}
	default: return false;
	}
	/* Null means this window cannot use that target: the multisampled pass
	 * is not built on a device offering no sample count, and the frame never
	 * selects it. */
	if (pass == VK_NULL_HANDLE)
		return false;

	const FnlVulkanSceneLayout layout = {
		.render_pass  = pass,
		.subpass      = 0,
		.samples      = samples,
		.color_format = VK(a)->color_format,
		.depth_format = VK(a)->depth_format,
	};
	*out = layout;
	return true;
}

bool fnl_vulkan_scene_cmd(App *a, VkCommandBuffer *out)
{
	/* Null outside on_record and on_record_window: a handle used a frame
	 * later would record into a buffer that may be executing, so a stale one
	 * is refused rather than handed back. The thread first: from another,
	 * the state read may be one a move to another renderer is freeing. */
	if (!a || !out || !app_renderer_state_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		VK(a)->scene_cb == VK_NULL_HANDLE)
		return false;
	*out = VK(a)->scene_cb;
	return true;
}

bool fnl_vulkan_scene_image(App *a, VkImage *out, bool *kept)
{
	/* Refused where fnl_vulkan_scene_cmd() is, and wherever the recording is
	 * not a copy: the image is set only around FNL_TARGET_TRANSFER's
	 * callback. */
	if (!a || !out || !app_renderer_state_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		VK(a)->scene_cb == VK_NULL_HANDLE ||
		VK(a)->scene_image == VK_NULL_HANDLE)
		return false;
	VK(a)->scene_exposed = true;
	*out = VK(a)->scene_image;
	if (kept)
		*kept = VK(a)->scene_kept;
	return true;
}

_Static_assert(INK_BOXES == FNL_VULKAN_SCENE_LOST_MAX,
			   "a lost rectangle is a box of the overlay's ink");

uint32_t fnl_vulkan_scene_lost(App *a, VkRect2D *out, uint32_t max)
{
	/* Refused where fnl_vulkan_scene_image() is. */
	if (!a || (!out && max) || !app_renderer_state_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		VK(a)->scene_cb == VK_NULL_HANDLE ||
		VK(a)->scene_image == VK_NULL_HANDLE || !VK(a)->scene_kept)
		return 0;
	const uint32_t n = VK(a)->scene_lost_n;
	for (uint32_t i = 0; i < n && i < max; i++)
		out[i] = VK(a)->scene_lost[i];
	return n;
}

void fnl_vulkan_scene_damage(App *a, const VkRect2D *rects, uint32_t count)
{
	/* Refused where fnl_vulkan_scene_cmd() is, and under a target whose
	 * scene is filtered onto the window (an offscreen one), where a pixel
	 * of the scene is not one of the window's. */
	if (!a || (!rects && count) || !app_renderer_state_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		VK(a)->scene_cb == VK_NULL_HANDLE ||
		(VK(a)->scene_tgt != FNL_TARGET_DIRECT &&
		 VK(a)->scene_tgt != FNL_TARGET_TRANSFER))
		return;
	VK(a)->scene_dmg_set = true;
	const VkRect2D sr = VK(a)->scene_rect;
	const int64_t sx1 = (int64_t)sr.offset.x + sr.extent.width;
	const int64_t sy1 = (int64_t)sr.offset.y + sr.extent.height;
	for (uint32_t i = 0; i < count; i++) {
		const VkRect2D *r = &rects[i];
		int64_t x0 = r->offset.x, y0 = r->offset.y;
		int64_t x1 = x0 + r->extent.width, y1 = y0 + r->extent.height;
		x0 = x0 > sr.offset.x ? x0 : sr.offset.x;
		y0 = y0 > sr.offset.y ? y0 : sr.offset.y;
		x1 = x1 < sx1 ? x1 : sx1;
		y1 = y1 < sy1 ? y1 : sy1;
		if (x1 <= x0 || y1 <= y0)
			continue;
		vk_rect_add(VK(a)->scene_dmg, &VK(a)->scene_dmg_n, SCAN_DMG_MAX,
					(VkRect2D){ { (int32_t)x0, (int32_t)y0 },
								{ (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } });
	}
}

bool fnl_vulkan_scene_rect(App *a, VkRect2D *out)
{
	/* Refused where fnl_vulkan_scene_cmd() is, for the same reasons: the
	 * rectangle is this recording's, and the state it is read from is the
	 * render thread's. */
	if (!a || !out || !app_renderer_state_ours(a) ||
		renderer_any(a) != &fnl_renderer_vulkan || !a->renderer_state ||
		VK(a)->scene_cb == VK_NULL_HANDLE)
		return false;
	*out = VK(a)->scene_rect;
	return true;
}
