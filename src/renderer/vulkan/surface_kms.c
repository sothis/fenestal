/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The KMS-to-Vulkan bridge: a display plane surface on the output the
 * backend holds. The sibling of surface_wayland.c and the rest, with more to
 * do, because there is no window: the display is found by the connector the
 * backend chose, acquired with the DRM node it holds as master, and given a
 * mode and a plane before there is a surface to make.
 *
 * VK_EXT_acquire_drm_display is the way in, and not the driver's own list of
 * displays: a driver opens the node for itself too, and Mesa's WSI gives up
 * its own descriptor when it is not master -- which it is not, since the
 * backend opened first. So the display goes to the descriptor that is, and
 * the driver needs no privilege of its own.
 *
 * Where no device will take the display -- lavapipe, which has no display
 * at all -- the frames go a second way: a headless surface, every image
 * read back, and the pixels flipped onto the output by the backend
 * (RendererState::present_copy, DESIGN *KMS: no window server*).
 */

#include "core/app.h"

#include "renderer/vulkan/vk_internal.h"
#include "backend/kms/kms_state.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef __linux__
#include <sys/sysmacros.h>
#endif
#include <unistd.h>

_Static_assert(SCAN_SLOTS == KMS_SCAN_BUFS,
			   "the renderer imports each of the backend's scanout buffers");

/* Two ways onto the output, and none required, since either will do: the
 * display itself, through the three below -- direct mode is what acquiring
 * rests on, and what releases -- or a headless surface whose frames are
 * copied on (RendererState::present_copy). The bits are
 * RendererState::backend_ext_on's. The last is what VK_EXT_present_timing
 * wants of the instance, for the display path's stamps (driver_stamps()).
 */
#define EXT_DISPLAY_ALL 0x7u
#define EXT_HEADLESS    0x8u
#define EXT_CAPS2       0x10u

static const char *const *instance_extensions(uint32_t *count,
											  uint32_t *required)
{
	static const char *const EXTS[] = {
		VK_KHR_DISPLAY_EXTENSION_NAME,
		VK_EXT_DIRECT_MODE_DISPLAY_EXTENSION_NAME,
		VK_EXT_ACQUIRE_DRM_DISPLAY_EXTENSION_NAME,
		VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME,
		VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
	};
	*count = (uint32_t)(sizeof EXTS / sizeof EXTS[0]);
	*required = 0;
	return EXTS;
}

/* Hardware before a CPU rasteriser: a software device takes any descriptor
 * it is lent, so on a machine with both it would win by coming first. */
static bool device_is_cpu(VkPhysicalDevice d)
{
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(d, &props);
	return props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
}

/* Whether `dev` can draw this window: any device with a graphics queue
 * can. One that takes the output's display draws to it; one that will not
 * draws by the copy path, on a headless surface where it presents to one
 * and otherwise into images of the renderer's own with no surface at all
 * (RendererState::surfaceless) -- NVIDIA's own driver beside an Intel
 * panel, which names no display here and has no headless surface. The
 * list pick_device() shows and the index wanted_device() reads are both of
 * these, in the enumeration's order. */
static bool can_draw(App *a, VkPhysicalDevice dev)
{
	(void)a;
	return vk_find_present_queue(dev, VK_NULL_HANDLE) >= 0;
}

/* The device the caller asked for, where one was: the first carrying the
 * name, as pick_device() reads a name -- two cards of one model are told
 * apart by the index -- or the one in the index's place in the list
 * (can_draw()). VK_NULL_HANDLE for the automatic choice, or for a name or
 * an index that finds nothing. `*by_index` says which was asked. */
static VkPhysicalDevice wanted_device(App *a, const VkPhysicalDevice *devs,
									  uint32_t n, bool *by_index)
{
	*by_index = !a->gpu_want[0] && a->gpu_index > 0;
	for (uint32_t i = 0, k = 0; i < n; i++) {
		if (a->gpu_want[0]) {
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(devs[i], &props);
			if (app_name_has(props.deviceName, a->gpu_want))
				return devs[i];
		} else if (a->gpu_index > 0 && can_draw(a, devs[i]) &&
				   (int)++k == a->gpu_index) {
			return devs[i];
		}
	}
	return VK_NULL_HANDLE;
}

/* The window as the display's owner, or no longer it, and with it whether
 * the driver was lent the backend's descriptor (BackendHostState::
 * display_lent). */
static void display_owned(App *a, bool own)
{
	struct BackendHostState *hs = a->backend_state->host;
	if (own) {
		fnl_atomic_store_bool(&hs->display_lent, !VK(a)->display_leased);
		fnl_atomic_store_ptr(&hs->display_owner, a);
	} else if (fnl_atomic_load_ptr(&hs->display_owner) == a) {
		fnl_atomic_store_ptr(&hs->display_owner, NULL);
		fnl_atomic_store_bool(&hs->display_lent, false);
	}
}

/* `d`, output `out`'s display, acquired by `phys`'s driver on a lease of the
 * output (kms_lease_make()), or where none is made or the driver will not
 * take one, on a duplicate of the backend's descriptor: one open file, so
 * one master, and the driver may close its copy when it releases the
 * display without closing the backend's. The driver owns what it is lent
 * once it takes it; what it refuses is closed here. */
static VkResult display_lend(App *a, PFN_vkAcquireDrmDisplayEXT acquire,
							 VkPhysicalDevice phys, int out, VkDisplayKHR d)
{
	VK(a)->display_leased = false;
	const int lease = kms_lease_make(a, out);
	if (lease >= 0) {
		const VkResult r = acquire(phys, lease, d);
		if (r == VK_SUCCESS) {
			VK(a)->display_leased = true;
			return r;
		}
		close(lease);
		fnl_log(FNL_LOG_INFO, "KMS: the driver will not take %s on a lease "
				"(%s); it is lent the card's descriptor",
				app_backend_host(a)->outputs[out].name, vk_result_str(r));
	}
	const int lent = fcntl(a->backend_state->host->card_fd, F_DUPFD_CLOEXEC, 3);
	if (lent < 0)
		return VK_ERROR_INITIALIZATION_FAILED;
	const VkResult r = acquire(phys, lent, d);
	if (r != VK_SUCCESS)
		close(lent);
	return r;
}

/* ---- the parked display's CRTC ---------------------------------------------
 *
 * Mesa forgets the CRTC it chose for a display when the last swapchain on
 * it goes (wsi_display_swapchain_destroy()), and chooses again when next
 * asked for the display's formats, beginning with a probe of the monitor
 * (wsi_display_setup_crtc()): 15 to 20 ms of the switch back on black,
 * which with it missed a refresh. So the parked display is asked for its
 * formats at once, by a thread of its own -- the copy path is drawing --
 * and the choice is kept until a swapchain on the display goes again. The
 * choice touches nothing of the device, and Mesa takes no lock for it, so
 * the thread is joined before anything else asks of the display: at the
 * switch back, at its release, before a device is asked whether it can take
 * the output (direct()) and at the instance's end. A swapchain made
 * on the parked display to hold the choice instead costs the mode's images
 * -- two at black's 4K are 63 MiB -- since Mesa test-commits each at the
 * mode's size. */
static void *crtc_ask(void *arg)
{
	App *a     = arg;
	uint32_t n = 0;
	(void)vkGetPhysicalDeviceSurfaceFormatsKHR(VK(a)->parked_phys,
											   VK(a)->crtc_surface, &n, NULL);
	return NULL;
}

static void crtc_ask_start(App *a)
{
	const PFN_vkCreateDisplayPlaneSurfaceKHR make =
		(PFN_vkCreateDisplayPlaneSurfaceKHR)vkGetInstanceProcAddr(
			VK(a)->instance, "vkCreateDisplayPlaneSurfaceKHR");
	if (!make || VK(a)->display_ci.displayMode == VK_NULL_HANDLE ||
		make(VK(a)->instance, &VK(a)->display_ci, NULL,
			 &VK(a)->crtc_surface) != VK_SUCCESS)
		return;
	VK(a)->crtc_asking =
		fnl_thread_start(&VK(a)->crtc_thread, crtc_ask, a);
}

static void crtc_ask_join(App *a)
{
	if (VK(a)->crtc_asking)
		fnl_thread_join(VK(a)->crtc_thread);
	VK(a)->crtc_asking = false;
	if (VK(a)->crtc_surface != VK_NULL_HANDLE)
		vkDestroySurfaceKHR(VK(a)->instance, VK(a)->crtc_surface, NULL);
	VK(a)->crtc_surface = VK_NULL_HANDLE;
}

/* The parked display let go, which ends its lease (display_let_go()). */
static void parked_let_go(App *a)
{
	crtc_ask_join(a);
	if (VK(a)->parked_display == VK_NULL_HANDLE)
		return;
	PFN_vkReleaseDisplayEXT release = (PFN_vkReleaseDisplayEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkReleaseDisplayEXT");
	if (release)
		release(VK(a)->parked_phys, VK(a)->parked_display);
	VK(a)->parked_display = VK_NULL_HANDLE;
	VK(a)->parked_phys    = VK_NULL_HANDLE;
}

/* The display behind the backend's connector, on the first device that
 * will take it, acquired on what display_lend() lends.
 *
 * A device chosen by name is the only one asked, where one carries the
 * name: a surface on a device's display is that device's alone, so the
 * display taken by another would leave the name nothing to choose. When
 * the named one will not take it -- NVK on a GPU with no panel -- the frames
 * go by the copy path, whose headless surface every device but NVIDIA's own
 * driver presents to (copy_surface()), and pick_device() finds it there. An
 * index is read as the list counts: the devices that can draw this window, the
 * one holding the display and the rest, which reach the output by the copy path
 * (can_draw()), in the enumeration's order (wanted_device()). An index past the
 * end chooses nothing, and the display goes as it would with none. An index
 * beside a name is the name's, as pick_device() reads them.
 *
 * False with the reason in `why`, and nothing recorded: a refusal is the
 * copy path's cue where there is one, and create_surface() decides whether
 * it is a failure. */
static bool acquire_display(App *a, char *why, size_t size)
{
	struct BackendState *p = a->backend_state;
	const int sel = kms_sel_to_show(p);
	const char *output = kms_name(p, sel);
	if (FNL_FAULT("kms-no-display")) {
		snprintf(why, size, "FNL_FAULT: no device takes %s", output);
		return false;
	}
	/* The display is one window's at a time: a second acquire on the one
	 * descriptor is a plane-cache hazard in Mesa's WSI (DESIGN *KMS*) and has
	 * faulted anv, and a display swapchain beside a second window's on the
	 * one device has too. So a host drawing more than one window, or one
	 * whose display another window already has, draws by the copy path --
	 * and so does a host whose second window is opening: the count is not
	 * raised until that window joins the registry, after its build, while
	 * force_copy is set before it (kms_window_open()). */
	if (fnl_atomic_load_u32(&a->host->window_count) > 1 ||
		fnl_atomic_load_bool(&p->host->force_copy)) {
		snprintf(why, size, "more than one window draws by the copy path");
		return false;
	}
	App *own = fnl_atomic_load_ptr(&p->host->display_owner);
	if (own && own != a) {
		snprintf(why, size, "another window has the display");
		return false;
	}
	/* The display parked on the copy path for vsync (display_let_go()),
	 * taken back as it is: found again, it would be a probe of the
	 * monitor's EDID for each of the driver's questions -- vkGetDrmDisplayEXT
	 * and the planes, 15 to 20 ms each on black's DisplayPort -- and
	 * acquired anew. Only where the output still shows the
	 * selection it showed (kms_lease_shows()); otherwise it is let go and
	 * the output's display found below. */
	if (VK(a)->parked_display != VK_NULL_HANDLE) {
		if (sel == VK(a)->parked_sel && kms_lease_shows(a, sel)) {
			crtc_ask_join(a);
			VK(a)->surface_phys   = VK(a)->parked_phys;
			VK(a)->vk_display     = VK(a)->parked_display;
			VK(a)->display_leased = true;
			VK(a)->parked_display = VK_NULL_HANDLE;
			VK(a)->parked_phys    = VK_NULL_HANDLE;
			p->disp_out           = KMS_SEL_OUT(sel);
			display_owned(a, true);
			return true;
		}
		parked_let_go(a);
	}
	if ((VK(a)->backend_ext_on & EXT_DISPLAY_ALL) != EXT_DISPLAY_ALL) {
		snprintf(why, size, "the Vulkan loader has no "
				 "VK_EXT_acquire_drm_display");
		return false;
	}
	PFN_vkGetDrmDisplayEXT get_display = (PFN_vkGetDrmDisplayEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkGetDrmDisplayEXT");
	PFN_vkAcquireDrmDisplayEXT acquire = (PFN_vkAcquireDrmDisplayEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkAcquireDrmDisplayEXT");
	uint32_t n = 0;
	VkPhysicalDevice *devs = NULL;
	if (get_display && acquire &&
		vkEnumeratePhysicalDevices(VK(a)->instance, &n, NULL) == VK_SUCCESS &&
		n)
		devs = calloc(n, sizeof *devs);
	if (!devs ||
		vkEnumeratePhysicalDevices(VK(a)->instance, &n, devs) < VK_SUCCESS) {
		free(devs);
		snprintf(why, size, "no Vulkan device to ask");
		return false;
	}
	/* The last refusal, and whose: a device that will not name the
	 * display is told apart from one that names it and will not let go of
	 * it, which is the difference between no support and a busy output. */
	VkResult last = VK_SUCCESS;
	const char *refused = "vkGetDrmDisplayEXT";
	char by[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE] = "no device";
	bool by_index;
	const VkPhysicalDevice only = wanted_device(a, devs, n, &by_index);
	const VkPhysicalDevice named = by_index ? VK_NULL_HANDLE : only;
	const VkPhysicalDevice indexed = by_index ? only : VK_NULL_HANDLE;
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t i = 0; i < n; i++) {
			if (device_is_cpu(devs[i]) != (pass == 1))
				continue;
			if (only != VK_NULL_HANDLE && devs[i] != only)
				continue;
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(devs[i], &props);
			snprintf(by, sizeof by, "%s", props.deviceName);
			VkDisplayKHR d = VK_NULL_HANDLE;
			last = get_display(devs[i], p->host->card_fd, kms_connector(p, sel),
							   &d);
			if (last != VK_SUCCESS || d == VK_NULL_HANDLE) {
				refused = "vkGetDrmDisplayEXT";
				continue;
			}
			last = display_lend(a, acquire, devs[i], KMS_SEL_OUT(sel), d);
			if (last != VK_SUCCESS) {
				refused = "vkAcquireDrmDisplayEXT";
				continue;
			}
			VK(a)->surface_phys = devs[i];
			VK(a)->vk_display = d;
			p->disp_out = KMS_SEL_OUT(sel);
			display_owned(a, true);
			free(devs);
			return true;
		}
	free(devs);
	if (named)
		snprintf(why, size, "%s, the GPU named \"%s\", will not take %s: %s "
				 "returned %s (%d)", by, a->gpu_want, output, refused,
				 vk_result_str(last), (int)last);
	else if (indexed != VK_NULL_HANDLE)
		snprintf(why, size, "%s, GPU %d by index, will not take %s: %s "
				 "returned %s (%d)", by, a->gpu_index, output, refused,
				 vk_result_str(last), (int)last);
	else
		snprintf(why, size, "no Vulkan device would take %s: %s on %s "
				 "returned %s (%d)", output, refused, by,
				 vk_result_str(last), (int)last);
	return false;
}

/* Move the display the device holds to output `out`'s, on the same device:
 * the old one released -- which is also where the driver lets go of the
 * descriptor it was lent -- and the new one found by its connector and
 * acquired on a fresh lease (display_lend()). On a refusal the old one is
 * taken back, so the device still has a display to make a surface on, and
 * false. */
static bool take_display(App *a, struct BackendState *p, int out)
{
	PFN_vkGetDrmDisplayEXT get_display = (PFN_vkGetDrmDisplayEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkGetDrmDisplayEXT");
	PFN_vkAcquireDrmDisplayEXT acquire = (PFN_vkAcquireDrmDisplayEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkAcquireDrmDisplayEXT");
	PFN_vkReleaseDisplayEXT release = (PFN_vkReleaseDisplayEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkReleaseDisplayEXT");
	if (!get_display || !acquire || !release)
		return false;
	const int was = p->disp_out;
	for (int pass = 0; pass < 2; pass++) {
		const int to = pass == 0 ? out : was;
		if (to < 0)
			break;
		if (VK(a)->vk_display != VK_NULL_HANDLE) {
			release(VK(a)->surface_phys, VK(a)->vk_display);
			VK(a)->vk_display = VK_NULL_HANDLE;
			p->disp_out = -1;
			display_owned(a, false);
		}
		VkDisplayKHR d = VK_NULL_HANDLE;
		VkResult r = get_display(VK(a)->surface_phys, p->host->card_fd,
								 p->host->outputs[to].connector_id, &d);
		if (r == VK_SUCCESS && d != VK_NULL_HANDLE) {
			r = display_lend(a, acquire, VK(a)->surface_phys, to, d);
			if (r == VK_SUCCESS) {
				VK(a)->vk_display = d;
				p->disp_out = to;
				display_owned(a, true);
				return to == out;
			}
		}
		if (pass == 0)
			fnl_log(FNL_LOG_WARN, "KMS: %s will not be taken by %s: %s "
					"(%d)", p->host->outputs[out].name, a->gpu_name,
					vk_result_str(r), (int)r);
	}
	return false;
}

/* The copy path's surface: a headless one, which every device presents to but
 * NVIDIA's own driver's (copy_surface()), and nothing shows. The frames are
 * read back and handed to the backend (RendererState::present_copy), so the
 * swapchain, its rebuilds and its losses are the same code as on every other
 * backend. */
static FnlResult create_headless(App *a)
{
	PFN_vkCreateHeadlessSurfaceEXT make = (PFN_vkCreateHeadlessSurfaceEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkCreateHeadlessSurfaceEXT");
	if (!make)
		return fnl_fail(FNL_ERR_NO_DEVICE, "the Vulkan loader has no "
						"VK_EXT_headless_surface");
	const VkHeadlessSurfaceCreateInfoEXT ci = {
		.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT,
	};
	VkSurfaceKHR s = VK_NULL_HANDLE;
	VK_TRY(make(VK(a)->instance, &ci, NULL, &s));
	VK(a)->vk_surface = s;
	return FNL_OK;
}

/* An HDR ask on an output that can take it, which only the copy path
 * states (create_surface()). */
static bool hdr_wants_copy(const App *a)
{
	return app_color_is_hdr(a->want_color) && VK(a)->bridge->display_hdr &&
		   VK(a)->bridge->display_hdr(a, NULL);
}

/* The copy path's way: a headless surface where the device that will draw
 * presents to one -- the device asked for, or with none asked any device,
 * which pick_device() then chooses among -- and otherwise no surface at all
 * (RendererState::surfaceless), whose images are the renderer's own. The
 * headless surface first because it is the swapchain every other backend
 * has, the one the rest of this renderer was measured on; but not for a
 * software device whose headless swapchain is more images than the two of
 * the renderer's own, each of which it copies into on the CPU. */
static FnlResult copy_surface(App *a)
{
	/* No display surface has been made for this selection now: a refusal
	 * the display path recorded is not the headless replace's to read. */
	VK(a)->swapchain_refusal_lost = false;
	VK(a)->surfaceless = false;
	/* An HDR ask takes the renderer's own images: a headless surface's
	 * format list is the driver's, and none of them is a 10-bit PQ pair to
	 * encode into. The readback is four bytes a pixel either way. */
	if (hdr_wants_copy(a)) {
		fnl_log(FNL_LOG_INFO, "KMS: the scanout is 10-bit PQ; drawing into "
				"images of the device's own");
		VK(a)->surfaceless = true;
		return FNL_OK;
	}
	if ((VK(a)->backend_ext_on & EXT_HEADLESS) &&
		!FNL_FAULT("kms-no-headless")) {
		FNL_TRY(create_headless(a));
		uint32_t n = 0;
		VkPhysicalDevice devs[16];
		if (vkEnumeratePhysicalDevices(VK(a)->instance, &n, NULL) !=
				VK_SUCCESS)
			n = 0;
		if (n > 16)
			n = 16;
		if (n && vkEnumeratePhysicalDevices(VK(a)->instance, &n, devs) <
					 VK_SUCCESS)
			n = 0;
		bool by_index;
		const VkPhysicalDevice want = wanted_device(a, devs, n, &by_index);
		/* The pick ranks a software device last, so it is the one that
		 * draws only where it was named or nothing else presents here. A
		 * GPU with no headless surface draws once the surface is gone, the
		 * pick then ranking it over the software device: the log says
		 * which. */
		bool any = false, soft = true, hard_without = false;
		uint32_t images = 0;
		for (uint32_t i = 0; i < n; i++) {
			if (want != VK_NULL_HANDLE && devs[i] != want)
				continue;
			VkPhysicalDeviceProperties props;
			vkGetPhysicalDeviceProperties(devs[i], &props);
			const bool cpu = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
			if (vk_find_present_queue(devs[i], VK(a)->vk_surface) < 0) {
				hard_without = hard_without || !cpu;
				continue;
			}
			any = true;
			VkSurfaceCapabilitiesKHR caps;
			if (!cpu)
				soft = false;
			else if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
						 devs[i], VK(a)->vk_surface, &caps) == VK_SUCCESS &&
					 caps.minImageCount > images)
				images = caps.minImageCount;
		}
		/* A software device copies into every image on the CPU, and a
		 * scene copied in catches each one up on what changed: lavapipe's
		 * headless swapchain is at least four images, the renderer's own
		 * two (DESIGN *The copy path stays on the headless surface*). */
		const bool own = any && soft && images > 2;
		if (any && !own)
			return FNL_OK;
		vkDestroySurfaceKHR(VK(a)->instance, VK(a)->vk_surface, NULL);
		VK(a)->vk_surface = VK_NULL_HANDLE;
		if (own && !hard_without) {
			fnl_log(FNL_LOG_INFO, "KMS: the software rasteriser's headless "
					"swapchain is %u images, each copied into on the CPU; "
					"it draws into two of its own", images);
			VK(a)->surfaceless = true;
			return FNL_OK;
		}
	}
	fnl_log(FNL_LOG_INFO, "KMS: no headless surface for the GPU that will "
			"draw; it draws into images of its own");
	VK(a)->surfaceless = true;
	return FNL_OK;
}

/* VK_KHR_display's entries, asked of the instance where they are used and
 * not linked through vk_fns.h: the loader hands them only to an instance
 * that enabled the extension, which this bridge asks for and can go without.
 * A display is held only where it is enabled, so none missing is expected;
 * one missing is still a refusal rather than a call through NULL. */
typedef struct {
	PFN_vkGetDisplayModePropertiesKHR                modes;
	PFN_vkGetPhysicalDeviceDisplayPlanePropertiesKHR planes;
	PFN_vkGetDisplayPlaneSupportedDisplaysKHR        plane_displays;
	PFN_vkGetDisplayPlaneCapabilitiesKHR             plane_caps;
	PFN_vkCreateDisplayPlaneSurfaceKHR               make;
} DisplayFns;

static FnlResult display_fns(App *a, DisplayFns *d)
{
#define ASK(f) ((PFN_##f)vkGetInstanceProcAddr(VK(a)->instance, #f))
	d->modes          = ASK(vkGetDisplayModePropertiesKHR);
	d->planes         = ASK(vkGetPhysicalDeviceDisplayPlanePropertiesKHR);
	d->plane_displays = ASK(vkGetDisplayPlaneSupportedDisplaysKHR);
	d->plane_caps     = ASK(vkGetDisplayPlaneCapabilitiesKHR);
	d->make           = ASK(vkCreateDisplayPlaneSurfaceKHR);
#undef ASK
	if (!d->modes || !d->planes || !d->plane_displays || !d->plane_caps ||
		!d->make)
		return fnl_fail(FNL_ERR_NO_DEVICE, "the Vulkan loader has no "
						"VK_KHR_display");
	return FNL_OK;
}

/* A selection tried that did not work: said once by the pump
 * (sel_refused_seen()), which knows whether the monitor had left, and here with
 * the reason at the level of a fact. The last one that showed is no trial, and
 * its failure is an error as any other. */
static FnlResult trial_fail(App *a, int which, FnlResult code, const char *why)
{
	const struct BackendState *p = a->backend_state;
	if (which == (int)fnl_atomic_load_u32(&p->sel_good))
		return fnl_fail(code, "%s", why);
	const FnlResult rc = fnl_fail_quiet(code, "%s", why);
	fnl_log(FNL_LOG_INFO, "%s", why);
	return rc;
}

/* The mode a selection names, as Vulkan lists it on the display held: the
 * same size, and of those the refresh nearest. The same size and the same
 * refresh -- 1080p30 and 1080i60, which Vulkan names alike -- are told apart
 * by their place in the kernel's order (kms_vk_mode_rank()). The backend
 * publishes that size, and a surface of another would be a window that is
 * not the size it says. */
static FnlResult pick_mode(App *a, const DisplayFns *d, int which,
						   VkDisplayModeKHR *out)
{
	const struct BackendState *p = a->backend_state;
	int want_w, want_h;
	unsigned int want_mhz;
	kms_mode_size(p, which, &want_w, &want_h, &want_mhz);
	uint32_t n = 0;
	VK_TRY(d->modes(VK(a)->surface_phys, VK(a)->vk_display, &n, NULL));
	VkDisplayModePropertiesKHR *modes = n ? calloc(n, sizeof *modes) : NULL;
	char why[128];
	if (!modes) {
		snprintf(why, sizeof why, "%s lists no modes to Vulkan",
				 kms_name(p, which));
		return trial_fail(a, which, FNL_ERR_NO_DISPLAY, why);
	}
	FnlResult rc = VKR(d->modes(VK(a)->surface_phys, VK(a)->vk_display, &n,
								modes));
	int best = -1;
	unsigned int best_off = 0;
	unsigned int vk_mhz = 0;
	const int rank      = kms_vk_mode_rank(a, which, &vk_mhz);
	int exact = -1, alike = 0;
	for (uint32_t i = 0; rc == FNL_OK && i < n; i++) {
		const VkDisplayModeParametersKHR *m = &modes[i].parameters;
		if ((int)m->visibleRegion.width != want_w ||
			(int)m->visibleRegion.height != want_h)
			continue;
		if (rank >= 0 && m->refreshRate == vk_mhz && alike++ == rank)
			exact = (int)i;
		const unsigned int off = m->refreshRate > want_mhz
									 ? m->refreshRate - want_mhz
									 : want_mhz - m->refreshRate;
		if (best < 0 || off < best_off) {
			best = (int)i;
			best_off = off;
		}
	}
	if (exact >= 0)
		best = exact;
	if (rc == FNL_OK && best < 0) {
		snprintf(why, sizeof why, "Vulkan lists no %dx%d mode for %s", want_w,
				 want_h, kms_name(p, which));
		rc = trial_fail(a, which, FNL_ERR_NO_DISPLAY, why);
	}
	if (rc == FNL_OK)
		*out = modes[best].displayMode;
	free(modes);
	return rc;
}

/* A plane that can show this display and is not showing another. */
static FnlResult pick_plane(App *a, const DisplayFns *d, int which,
							uint32_t *plane, uint32_t *stack)
{
	uint32_t n = 0;
	VK_TRY(d->planes(VK(a)->surface_phys, &n, NULL));
	VkDisplayPlanePropertiesKHR *props = n ? calloc(n, sizeof *props) : NULL;
	if (!props)
		return fnl_fail(FNL_ERR_NO_DISPLAY, "the device lists no planes");
	FnlResult rc = VKR(d->planes(VK(a)->surface_phys, &n, props));
	bool found = false;
	for (uint32_t i = 0; rc == FNL_OK && !found && i < n; i++) {
		if (props[i].currentDisplay != VK_NULL_HANDLE &&
			props[i].currentDisplay != VK(a)->vk_display)
			continue;
		uint32_t dn = 0;
		if (d->plane_displays(VK(a)->surface_phys, i, &dn, NULL) !=
				VK_SUCCESS || !dn)
			continue;
		VkDisplayKHR *ds = calloc(dn, sizeof *ds);
		if (!ds)
			break;
		if (d->plane_displays(VK(a)->surface_phys, i, &dn, ds) ==
				VK_SUCCESS)
			for (uint32_t j = 0; j < dn; j++)
				if (ds[j] == VK(a)->vk_display) {
					*plane = i;
					*stack = props[i].currentStackIndex;
					found = true;
					break;
				}
		free(ds);
	}
	free(props);
	if (rc == FNL_OK && !found) {
		char why[128];
		snprintf(why, sizeof why, "no display plane can show %s",
				 app_backend_host(a)->outputs[a->backend_state->disp_out].name);
		rc = trial_fail(a, which, FNL_ERR_NO_DISPLAY, why);
	}
	return rc;
}

/* A trial selection the display could not be made for past its mode -- no
 * plane for the display (`whole`, the output's), or the plane's answer or
 * the surface refused: marked as pick_mode()'s refusal is, so that the
 * rebuild this failure asks for makes the next selection and not this one
 * again. Nothing else would: surf_sel names a selection only once its
 * surface is made, so a second failure is no `again` (create_surface()). The
 * last that showed is no trial, and its failure is an error as any other. */
static FnlResult trial_refused(App *a, int show, bool whole, FnlResult rc)
{
	const struct BackendState *p = a->backend_state;
	if (rc < 0 && show != (int)fnl_atomic_load_u32(&p->sel_good)) {
		kms_sel_refused(a, show, whole);
		VK(a)->surface_tried = true;
	}
	return rc;
}

/* The display surface made last is none now: its selection, and the frames
 * presented since it was made, would read as a selection that showed at
 * the next display surface (create_surface()) -- one from before a copy
 * path, on an output the window may have left meanwhile. Said to have shown
 * first, where frames were presented to it: a mode the copy path is refused
 * next goes back to this one and not to the one before. */
static void surf_forget(App *a)
{
	struct BackendState *p = a->backend_state;
	if (p->surf_sel >= 0 && a->presents != p->surf_presents)
		kms_sel_shown(a, p->surf_sel);
	p->surf_sel     = -1;
	p->surf_unshown = 0;
}

/* A move to another GPU (fnl_request_gpu()) decides the way onto the output
 * afresh: the display the old device holds is let go -- which is also where
 * its driver lets go of the descriptor it was lent -- so that the new one
 * can take it, and where it will not, the frames go by the copy path. The
 * backend has been told already (FnlBackendVtbl::present_window_renew), so
 * a copy path after a display sets its mode again. */
static void let_display_go(App *a)
{
	struct BackendState *p = a->backend_state;
	parked_let_go(a);
	if (VK(a)->vk_display != VK_NULL_HANDLE) {
		/* The display path's refusal note goes with the display. */
		VK(a)->swapchain_refusal_lost = false;
		PFN_vkReleaseDisplayEXT release = (PFN_vkReleaseDisplayEXT)
			vkGetInstanceProcAddr(VK(a)->instance, "vkReleaseDisplayEXT");
		if (release)
			release(VK(a)->surface_phys, VK(a)->vk_display);
		VK(a)->vk_display = VK_NULL_HANDLE;
		p->disp_out = -1;
		display_owned(a, false);
	}
	surf_forget(a);
	VK(a)->surface_phys   = VK_NULL_HANDLE;
	VK(a)->present_copy   = false;
	VK(a)->copy_for_vsync = false;
	VK(a)->copy_for_fit   = false;
	VK(a)->surfaceless    = false;
}

/* The display set aside rather than let go (VkBridge::display_keep): its
 * swapchain stays on the output, and the backend's next set takes the
 * output from it without an event, which the driver's thread reading the
 * lent descriptor would take for one of its own -- RADV faulted on that
 * (present_window_renew()'s drain). The window still owns the display
 * meanwhile, so the pointer's commits stay synchronous. */
static bool display_keep(App *a)
{
	if (VK(a)->vk_display == VK_NULL_HANDLE || VK(a)->present_copy)
		return false;
	VK(a)->kept_display = VK(a)->vk_display;
	VK(a)->kept_phys    = VK(a)->surface_phys;
	VK(a)->kept_leased  = VK(a)->display_leased;
	VK(a)->kept_sel     = a->backend_state->surf_sel;
	surf_forget(a);
	VK(a)->vk_display   = VK_NULL_HANDLE;
	VK(a)->surface_phys = VK_NULL_HANDLE;
	VK(a)->swapchain_refusal_lost = false;
	kms_scan_quiet(a, true);
	return true;
}

static bool display_kept(App *a)
{
	return kms_scan_quiet_owed(a);
}

static void display_take(App *a)
{
	struct BackendState *p = a->backend_state;
	kms_scan_quiet(a, false);
	/* On the output the display is on, which a move asked for since is not:
	 * the copy path's next frame finds it left and gives its console back. */
	if (p->disp_out >= 0)
		p->surf_sel = VK(a)->kept_sel;
	kms_scanout_take(a);
	p->surf_sel = -1;
}

/* The display set aside, its swapchain and surface gone: released
 * (let_display_go()'s release), or parked where the copy path was taken for
 * vsync and the display is on a lease, kept acquired for vsync on to take
 * back (acquire_display()). A lease is what makes that safe: the driver's
 * thread reads its descriptor for as long as it holds the display, and a
 * duplicate of the backend's would hand it the copy path's flips, while a
 * lessee's events are its own (kms_lease_make()). Not for a copy path taken
 * for the mode, which sets a timing the driver would not set again. */
static void display_let_go(App *a)
{
	struct BackendState *p = a->backend_state;
	kms_scan_quiet(a, false);
	if (VK(a)->kept_display != VK_NULL_HANDLE && VK(a)->kept_leased &&
		VK(a)->copy_for_vsync && VK(a)->present_copy &&
		VK(a)->vk_display == VK_NULL_HANDLE) {
		parked_let_go(a);
		VK(a)->parked_display = VK(a)->kept_display;
		VK(a)->parked_phys    = VK(a)->kept_phys;
		VK(a)->parked_sel     = VK(a)->kept_sel;
		crtc_ask_start(a);
	} else if (VK(a)->kept_display != VK_NULL_HANDLE) {
		PFN_vkReleaseDisplayEXT release = (PFN_vkReleaseDisplayEXT)
			vkGetInstanceProcAddr(VK(a)->instance, "vkReleaseDisplayEXT");
		if (release)
			release(VK(a)->kept_phys, VK(a)->kept_display);
	}
	VK(a)->kept_display = VK_NULL_HANDLE;
	VK(a)->kept_phys    = VK_NULL_HANDLE;
	/* Unless the window took a display again since, which it would own. */
	if (VK(a)->vk_display == VK_NULL_HANDLE) {
		p->disp_out = -1;
		display_owned(a, false);
	}
}

/* Whether the selection to show wants the copy path whatever vsync asks
 * (kms_sel_fit_copy()). */
static bool fit_wants_copy(const App *a)
{
	const struct BackendState *p = a->backend_state;
	return p && kms_sel_fit_copy(p, kms_sel_to_show(p));
}

/* A second window on the card holds every window to the copy path
 * (BackendHostState::force_copy): vsync switched on then finds no display
 * to take back, and asking costs a surface made again and the device
 * rebuilt under both windows -- 67 to 83 ms in the window switched and
 * 267 in the other on black, to land where it was. */
static bool copy_held(const App *a)
{
	const struct BackendState *p = a->backend_state;
	return p && fnl_atomic_load_bool(&p->host->force_copy);
}

/* Built into a local and assigned only on success: recover_from_loss()
 * comes back through here, and the display it acquired the first time is
 * still acquired. */
static FnlResult create_surface(App *a)
{
	if (a->gpu_switching)
		let_display_go(a);
	/* A second window on the card means no window may scan out directly: the
	 * display a first window took is let go here, and both draw by the copy
	 * path (kms_window_open() sets force_copy). */
	if (!a->gpu_switching &&
		fnl_atomic_load_bool(&a->backend_state->host->force_copy) &&
		(VK(a)->vk_display != VK_NULL_HANDLE ||
		 VK(a)->parked_display != VK_NULL_HANDLE))
		let_display_go(a);
	/* Across a move to another kernel driver the renderer drawn meanwhile
	 * takes the copy path whatever it could take: the backend's own pair
	 * then stays on the output from the last frame before the move to the
	 * first on the GPU moved, which lands by the copy path too, so no
	 * display changes hands for the landing, no output is taken back with
	 * a black frame and no mode is set in between -- the frames freeze
	 * for the landing's build and nothing goes dark. A second or two of
	 * the copy's cost, on the GPU with the panel. DESIGN *The veil*. */
	if (a->gpu_cross && !VK(a)->present_copy) {
		fnl_log(FNL_LOG_INFO, "KMS: drawn across the move by the copy path "
				"onto %s, so the output is not handed over for the landing",
				kms_name(a->backend_state, kms_sel_to_show(a->backend_state)));
		VK(a)->present_copy = true;
	}
	/* Read once: the caller may change it while this runs. */
	const bool vsync = fnl_atomic_load_bool(&a->vsync);
	const bool fit   = fit_wants_copy(a);
	/* The output the copy path's frames went to, where this surface is the
	 * way back from it: another's display is then taken with that one still
	 * lit, and nothing of the copy path runs again to turn it off. */
	int copy_out = -1;
	/* Vsync asked for again, or a mode shown that no longer wants the copy
	 * path, and the copy path was taken for nothing else: the display is
	 * asked for below as at the first surface. Not while a second window
	 * holds every window to the copy path (copy_held()). */
	if ((VK(a)->copy_for_vsync || VK(a)->copy_for_fit) && vsync && !fit &&
		!copy_held(a)) {
		fnl_log(FNL_LOG_INFO, "KMS: %s, so the frames go by the display "
				"path again onto %s",
				VK(a)->copy_for_vsync ? "vsync is on"
									  : "the mode is shown as it is",
				kms_name(a->backend_state,
						 kms_sel_to_show(a->backend_state)));
		VK(a)->copy_for_vsync = false;
		VK(a)->copy_for_fit   = false;
		VK(a)->present_copy   = false;
		if (a->backend_state->scan_sel >= 0)
			copy_out = KMS_SEL_OUT(a->backend_state->scan_sel);
	}
	/* HDR's colour statement is the connector's, which only the backend's
	 * own scanout can make: a display surface hands the frames to the
	 * driver and none of it reaches the kernel. So an HDR ask takes the
	 * copy path, as drawing across a move does, and the bridge says
	 * whether the output can take it at all. After the way back from a
	 * copy path taken for vsync or the mode, which HDR's then keeps; and a
	 * display held is let go, as for those, or the driver would keep the
	 * output it left and read the descriptor the copy path flips on. */
	if (!VK(a)->present_copy && hdr_wants_copy(a)) {
		if (VK(a)->vk_display != VK_NULL_HANDLE)
			let_display_go(a);
		fnl_log(FNL_LOG_INFO, "KMS: HDR's metadata is the connector's, so "
				"the frames go by the copy path onto %s",
				kms_name(a->backend_state,
						 kms_sel_to_show(a->backend_state)));
		VK(a)->present_copy = true;
	}
	/* A mode shown squeezed or at a computer's timing: only the backend's
	 * own scanout asks the kernel for either -- a display surface sets the
	 * connector's own timing, its plane unscaled -- so the frames go by the
	 * copy path, as for HDR's statement, and come back when the mode is
	 * shown as it is with vsync on (path_stale()). */
	if (!VK(a)->present_copy && fit) {
		if (VK(a)->vk_display != VK_NULL_HANDLE)
			let_display_go(a);
		fnl_log(FNL_LOG_INFO, "KMS: the mode is squeezed or set at a "
				"computer's timing, which only the copy path asks for, so "
				"the frames go by it onto %s",
				kms_name(a->backend_state,
						 kms_sel_to_show(a->backend_state)));
		VK(a)->present_copy = true;
		VK(a)->copy_for_fit = true;
	}
	/* Vsync off: the display's driver offers FIFO alone (Mesa's
	 * wsi_display_surface_get_present_modes()), which holds every frame to
	 * the refresh whatever was asked, so the frames go by the copy path,
	 * whose flips are the backend's: drawn at the rate the caller's cap
	 * allows, as on a window server, the newest of them flipped at each
	 * vblank (DESIGN *Vsync off holds the newest frame*). A display held -- a
	 * move from the display path -- is let go with the descriptor it was
	 * lent, and none is asked for where none is: whether a device would
	 * take it, the frames are copied either way. And vsync back on while a
	 * switch to the copy path is built: the display that switch set aside
	 * (display_keep()) still holds the output, so no other is to be had,
	 * and the build is one for vsync, which the next path_stale() turns back
	 * by the display parked at the switch's end. */
	const bool kept = VK(a)->kept_display != VK_NULL_HANDLE;
	if (!VK(a)->present_copy && (!vsync || kept)) {
		if (VK(a)->vk_display != VK_NULL_HANDLE)
			let_display_go(a);
		if (vsync)
			fnl_log(FNL_LOG_INFO, "KMS: vsync is on again before the copy "
					"path is built, which goes onto %s and turns back",
					kms_name(a->backend_state,
							 kms_sel_to_show(a->backend_state)));
		else
			fnl_log(FNL_LOG_INFO, "KMS: vsync is off, so the frames go by "
					"the copy path onto %s, the newest flipped at each "
					"vblank",
					kms_name(a->backend_state,
							 kms_sel_to_show(a->backend_state)));
		VK(a)->present_copy   = true;
		VK(a)->copy_for_vsync = true;
	}
	/* Decided at the first surface, at a move and where vsync changes which
	 * way is wanted (path_stale()): a rebuild after a loss keeps whichever
	 * way the frames reached the output. */
	if (!VK(a)->present_copy && VK(a)->vk_display == VK_NULL_HANDLE) {
		char why[256];
		if (!acquire_display(a, why, sizeof why)) {
			fnl_log(FNL_LOG_INFO, "KMS: %s; drawing offscreen and copying "
					"each frame onto %s", why,
					kms_name(a->backend_state,
							 kms_sel_to_show(a->backend_state)));
			VK(a)->present_copy = true;
		}
	}
	if (VK(a)->present_copy) {
		/* A display parked waits for vsync alone (display_let_go()). */
		if (!VK(a)->copy_for_vsync)
			parked_let_go(a);
		return copy_surface(a);
	}
	DisplayFns d;
	FNL_TRY(display_fns(a, &d));

	/* Which selection. The surface made last named one, and presents since
	 * mean it showed. None, twice running, means it would not -- the
	 * swapchain on it lost its surface before a frame was out, which is how
	 * a display that refuses the mode at the first flip answers -- and the
	 * last that did is made instead, as it is where Vulkan has no such mode
	 * at all, and where the device will not take that output's display.
	 * Twice, because once is what schenker's HDMI output does at the first
	 * present after it is lit, at a mode it then shows. */
	struct BackendState *p = a->backend_state;
	if (p->surf_sel >= 0 && a->presents != p->surf_presents)
		kms_sel_shown(a, p->surf_sel);
	int show = kms_sel_to_show(p);
	const bool again = show == p->surf_sel &&
					   a->presents == p->surf_presents;
	p->surf_unshown = again ? p->surf_unshown + 1 : 0;
	const bool unshown = p->surf_unshown >= 2;
	if (show != (int)fnl_atomic_load_u32(&p->sel_good) &&
		(unshown || FNL_FAULT("kms-mode-refused"))) {
		kms_sel_refused(a, show, false);
		show = kms_sel_to_show(p);
	}

	/* Another output: its display in place of the one held, and the one
	 * left goes dark. Where the device will not take it, the output is the
	 * one that would not show. */
	const int left = copy_out >= 0 ? copy_out : p->disp_out;
	if (KMS_SEL_OUT(show) != p->disp_out &&
		!take_display(a, p, KMS_SEL_OUT(show))) {
		kms_sel_refused(a, show, true);
		show = kms_sel_to_show(p);
	}

	VkDisplayModeKHR mode = VK_NULL_HANDLE;
	uint32_t plane = 0, stack = 0;
	FnlResult picked = KMS_SEL_OUT(show) == p->disp_out
		? pick_mode(a, &d, show, &mode)
		: fnl_fail(FNL_ERR_NO_DISPLAY, "the device holds no display for %s",
				   kms_name(p, show));
	if (picked < 0 && show != (int)fnl_atomic_load_u32(&p->sel_good)) {
		kms_sel_refused(a, show, false);
		show = kms_sel_to_show(p);
		if (KMS_SEL_OUT(show) == p->disp_out ||
			take_display(a, p, KMS_SEL_OUT(show)))
			picked = pick_mode(a, &d, show, &mode);
	}
	FNL_TRY(picked);
	VK(a)->swapchain_refusal_lost =
		show != (int)fnl_atomic_load_u32(&p->sel_good);
	if (left >= 0 && left != p->disp_out)
		kms_output_off(a, left, show, false);
	FNL_TRY(trial_refused(a, show, true,
						  pick_plane(a, &d, show, &plane, &stack)));

	VkDisplayPlaneCapabilitiesKHR caps;
	FNL_TRY(trial_refused(a, show, false,
						  VKR(d.plane_caps(VK(a)->surface_phys, mode, plane,
										   &caps))));
	/* Opaque where the plane offers it, which the primary plane always
	 * does; the scene's alpha is not meant to show anything through. */
	VkDisplayPlaneAlphaFlagBitsKHR alpha =
		VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
	if (!(caps.supportedAlpha & alpha)) {
		const VkDisplayPlaneAlphaFlagBitsKHR others[] = {
			VK_DISPLAY_PLANE_ALPHA_GLOBAL_BIT_KHR,
			VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_BIT_KHR,
			VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_PREMULTIPLIED_BIT_KHR,
		};
		for (size_t i = 0; i < sizeof others / sizeof others[0]; i++)
			if (caps.supportedAlpha & others[i]) {
				alpha = others[i];
				break;
			}
	}

	int show_w, show_h;
	unsigned int show_mhz;
	kms_mode_size(p, show, &show_w, &show_h, &show_mhz);
	VkDisplaySurfaceCreateInfoKHR ci = {
		.sType           = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
		.displayMode     = mode,
		.planeIndex      = plane,
		.planeStackIndex = stack,
		.transform       = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
		.globalAlpha     = 1.0f,
		.alphaMode       = alpha,
		.imageExtent     = { (uint32_t)show_w, (uint32_t)show_h },
	};
	VkSurfaceKHR s = VK_NULL_HANDLE;
	FNL_TRY(trial_refused(a, show, false,
						  VKR(d.make(VK(a)->instance, &ci, NULL, &s))));
	VK(a)->vk_surface = s;
	VK(a)->display_ci = ci;
	kms_output_plain(a, KMS_SEL_OUT(show));
	p->surf_sel = show;
	p->surf_presents = a->presents;
	return FNL_OK;
}

/* Whether `dev`'s frames reach this window's output without a copy: it must
 * be able to take the output's display, which is the question
 * create_surface() asks and acts on. Asked of the window's output now -- the
 * one it shows on -- and with no side effect: the display is not acquired,
 * only named (vkGetDrmDisplayEXT), so a device that would take it is not
 * deprived of it by this. */
static bool direct(App *a, VkPhysicalDevice dev)
{
	struct BackendState *p = a->backend_state;
	PFN_vkGetDrmDisplayEXT get_display = (PFN_vkGetDrmDisplayEXT)
		vkGetInstanceProcAddr(VK(a)->instance, "vkGetDrmDisplayEXT");
	if (!get_display || !p || p->host->card_fd < 0)
		return false;
	const int sel = p->surf_sel >= 0 ? p->surf_sel : kms_sel_to_show(p);
	/* The device that holds this output's display already takes it: asked,
	 * the driver would probe the connector -- its EDID over DDC, 15 to 20 ms
	 * on black's DisplayPort -- for an answer it has. */
	if (dev != VK_NULL_HANDLE && dev == VK(a)->surface_phys &&
		VK(a)->vk_display != VK_NULL_HANDLE && p->disp_out == KMS_SEL_OUT(sel))
		return true;
	/* The connector is the parked display's too, whose thread may be inside
	 * the driver with it still where a switch of the path ended in the
	 * device being made again (crtc_ask()). */
	crtc_ask_join(a);
	VkDisplayKHR d = VK_NULL_HANDLE;
	return get_display(dev, p->host->card_fd, kms_connector(p, sel), &d) ==
			   VK_SUCCESS &&
		   d != VK_NULL_HANDLE;
}

/* The display path's images are what the kernel scans out, so before their
 * swapchain goes the backend puts a frame of its own on the output
 * (kms_scanout_take()); the copy path's are the backend's already. */
static void scanout_take(App *a)
{
	if (VK(a)->vk_display != VK_NULL_HANDLE && !VK(a)->present_copy)
		kms_scanout_take(a);
}

/* The display path's flips are the driver's, which the backend never
 * sees, so the driver is asked when each frame was shown; the copy path's
 * are the backend's, which stamps them itself (kms.c). */
static bool driver_stamps(App *a)
{
	return (VK(a)->backend_ext_on & EXT_CAPS2) && !VK(a)->present_copy;
}

/* The display path's, whichever way the frames go as the device is made:
 * vsync switched on later keeps it (path_switch_keep()). */
static bool driver_stamps_any(App *a)
{
	return (VK(a)->backend_ext_on & EXT_CAPS2) != 0;
}

/* The scanout's own answer: the connector's EDID and its HDR properties,
 * read by the backend. */
static bool display_hdr(const App *a, unsigned *max_lum)
{
	return kms_display_hdr(a, max_lum);
}

/* Why the copy path's frames go by the readback after all, said once for
 * the device (RendererState::scan_refused follows). */
static void scan_say(const char *why)
{
	fnl_log(FNL_LOG_INFO, "KMS: %s; each frame is read back and copied into "
			"the scanout buffer", why);
}

/* Whether the device is the card's own GPU: its primary node, as
 * VK_EXT_physical_device_drm named the device's, is the descriptor's.
 * Another card's -- NVIDIA drawing for Intel's panel -- imports the buffers
 * as well, and writes them across the bus: the answer only words the line
 * the first import says. */
static bool scan_same_card(App *a)
{
	struct stat st;
	if (fstat(a->backend_state->host->card_fd, &st) != 0)
		return false;
	const uint64_t card = ((uint64_t)major(st.st_rdev) << 32) |
						  (uint32_t)minor(st.st_rdev);
	return card == VK(a)->card_node;
}

/* One imported scanout buffer let go, with the mapping it was imported from
 * (VkBridge::scan_free). */
static void scan_free(App *a, int slot)
{
	if (VK(a)->scan_buf[slot] != VK_NULL_HANDLE)
		vkDestroyBuffer(VK(a)->device, VK(a)->scan_buf[slot], NULL);
	if (VK(a)->scan_img[slot] != VK_NULL_HANDLE)
		vkDestroyImage(VK(a)->device, VK(a)->scan_img[slot], NULL);
	if (VK(a)->scan_mem[slot] != VK_NULL_HANDLE)
		vkFreeMemory(VK(a)->device, VK(a)->scan_mem[slot], NULL);
	if (VK(a)->scan_map[slot])
		munmap(VK(a)->scan_map[slot], VK(a)->scan_map_size[slot]);
	VK(a)->scan_buf[slot]      = VK_NULL_HANDLE;
	VK(a)->scan_img[slot]      = VK_NULL_HANDLE;
	VK(a)->scan_laid[slot]     = false;
	VK(a)->scan_mem[slot]      = VK_NULL_HANDLE;
	VK(a)->scan_map[slot]      = NULL;
	VK(a)->scan_map_size[slot] = 0;
	VK(a)->scan_gen[slot]      = 0;
}

/* The first of the memory types `bits` names. */
static uint32_t scan_memory_type(uint32_t bits)
{
	uint32_t index = 0;
	while (bits && !(bits >> index & 1u))
		index++;
	return index;
}

/* Slot `slot`'s buffer as a dma-buf, imported to back the buffer `buf` or
 * the image `image`, whose needs are `mr`; VK_NULL_HANDLE where it cannot
 * be, said where `say`. Dedicated: NVIDIA's driver (580) refuses another
 * card's buffer otherwise, VK_ERROR_OUT_OF_DEVICE_MEMORY, and Vulkan 1.1,
 * which the import rests on, has every driver take one. */
static VkDeviceMemory scan_dmabuf_memory(App *a, int slot,
										 const KmsScanTarget *t, VkBuffer buf,
										 VkImage image,
										 const VkMemoryRequirements *mr,
										 bool say)
{
	const int fd = kms_scan_dmabuf(a, slot);
	if (fd < 0) {
		if (say)
			scan_say("the scanout buffer cannot be had as a dma-buf");
		return VK_NULL_HANDLE;
	}
	const VkExternalMemoryHandleTypeFlagBits type =
		VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
	VkMemoryFdPropertiesKHR fp = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR,
	};
	if (VK(a)->get_fd_props(VK(a)->device, type, fd, &fp) == VK_SUCCESS) {
		const uint32_t bits = mr->memoryTypeBits & fp.memoryTypeBits;
		const VkMemoryDedicatedAllocateInfo ded = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
			.image = image,
			.buffer = buf,
		};
		const VkImportMemoryFdInfoKHR imp = {
			.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
			.pNext = &ded,
			.handleType = type,
			.fd = fd,
		};
		const VkMemoryAllocateInfo mai = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
			.pNext = &imp,
			/* An image's dedicated memory is its own size, which the
			 * specification asks; a buffer's is the backend's whole. */
			.allocationSize = image != VK_NULL_HANDLE ? mr->size
													  : (VkDeviceSize)t->size,
			.memoryTypeIndex = scan_memory_type(bits),
		};
		/* `fd` is the device's from an allocation that succeeds. */
		VkDeviceMemory mem = VK_NULL_HANDLE;
		if (bits && mr->size <= (VkDeviceSize)t->size &&
			vkAllocateMemory(VK(a)->device, &mai, NULL, &mem) == VK_SUCCESS)
			return mem;
	}
	close(fd);
	if (say)
		scan_say("the device will not import the scanout buffer");
	return VK_NULL_HANDLE;
}

/* Slot `slot`'s buffer as a mapping of the bridge's own, imported as host
 * memory to back a buffer whose needs are `mr`, in whole pages of the
 * device's (RendererState::host_align): the mapping is kept in the slot,
 * since the import is only its pages, and keeps the buffer after the backend
 * lets it go. VK_NULL_HANDLE, said, where it cannot be. Not dedicated: the
 * specification has no such allocation of a host pointer. */
static VkDeviceMemory scan_host_memory(App *a, int slot,
									   const KmsScanTarget *t,
									   const VkMemoryRequirements *mr)
{
	const VkDeviceSize align = VK(a)->host_align;
	const VkDeviceSize size  = (VkDeviceSize)t->size / align * align;
	void *map                = kms_scan_map(a, slot);
	if (!map) {
		scan_say("the scanout buffer cannot be mapped");
		return VK_NULL_HANDLE;
	}
	const VkExternalMemoryHandleTypeFlagBits type =
		VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
	VkMemoryHostPointerPropertiesEXT hp = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT,
	};
	if ((uintptr_t)map % align == 0 && size >= mr->size &&
		VK(a)->get_host_props(VK(a)->device, type, map, &hp) == VK_SUCCESS) {
		const uint32_t bits = mr->memoryTypeBits & hp.memoryTypeBits;
		const VkImportMemoryHostPointerInfoEXT imp = {
			.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
			.handleType = type,
			.pHostPointer = map,
		};
		const VkMemoryAllocateInfo mai = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
			.pNext = &imp,
			.allocationSize = size,
			.memoryTypeIndex = scan_memory_type(bits),
		};
		VkDeviceMemory mem = VK_NULL_HANDLE;
		if (bits &&
			vkAllocateMemory(VK(a)->device, &mai, NULL, &mem) == VK_SUCCESS) {
			VK(a)->scan_map[slot]      = map;
			VK(a)->scan_map_size[slot] = t->size;
			return mem;
		}
	}
	munmap(map, t->size);
	scan_say("the device will not import the scanout buffer");
	return VK_NULL_HANDLE;
}

/* Slot `slot`'s buffer as an image of its own layout and pitch, bound to
 * a dma-buf of it (RendererState::scan_mod), which the copy into it then
 * goes through: a buffer's copy reaches the driver as an address alone, and
 * ANV (Mesa 26.3) writes that with its own memory's caching, the LLC's, past
 * the kernel's uncached scanout -- on i915 the display engine, which reads
 * the memory and not the LLC, then showed pieces of frames gone by where the
 * cache had not yet written them back. An image's copy names the memory it
 * is bound to. False, said by the caller, where the device will not have
 * the buffer so; the import as a buffer is then the device's. */
static bool scan_import_image(App *a, int slot, const KmsScanTarget *t)
{
	if (FNL_FAULT("kms-scan-image-refused"))
		return false;
	const VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
	const VkExternalMemoryHandleTypeFlagBits type =
		VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
	const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	/* By name: optional instance entries, which VK_KHR_get_physical_device_
	 * properties2 has where the dma-buf import is (device.c). */
	const PFN_vkGetPhysicalDeviceFormatProperties2KHR fmt2 =
		(PFN_vkGetPhysicalDeviceFormatProperties2KHR)vkGetInstanceProcAddr(
			VK(a)->instance, "vkGetPhysicalDeviceFormatProperties2KHR");
	const PFN_vkGetPhysicalDeviceImageFormatProperties2KHR img2 =
		(PFN_vkGetPhysicalDeviceImageFormatProperties2KHR)vkGetInstanceProcAddr(
			VK(a)->instance, "vkGetPhysicalDeviceImageFormatProperties2KHR");
	if (!fmt2 || !img2)
		return false;
	/* The buffer's layout among the format's, one plane and copied into.
	 * Room for every list seen: RADV's runs to dozens, its compressed
	 * layouts first, and one cut short could lose the linear one. */
	VkDrmFormatModifierPropertiesEXT mods[64];
	VkDrmFormatModifierPropertiesListEXT list = {
		.sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT,
	};
	VkFormatProperties2 fp = {
		.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
		.pNext = &list,
	};
	fmt2(VK(a)->phys, format, &fp);
	if (list.drmFormatModifierCount > 64)
		list.drmFormatModifierCount = 64;
	list.pDrmFormatModifierProperties = mods;
	fmt2(VK(a)->phys, format, &fp);
	bool offered = false;
	for (uint32_t i = 0; i < list.drmFormatModifierCount; i++)
		offered = offered ||
				  (mods[i].drmFormatModifier == t->modifier &&
				   mods[i].drmFormatModifierPlaneCount == 1 &&
				   (mods[i].drmFormatModifierTilingFeatures &
					VK_FORMAT_FEATURE_TRANSFER_DST_BIT));
	if (!offered)
		return false;
	/* And an image of it imported from a dma-buf, at this size. */
	const VkPhysicalDeviceImageDrmFormatModifierInfoEXT mod_info = {
		.sType =
		VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
		.drmFormatModifier = t->modifier,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	const VkPhysicalDeviceExternalImageFormatInfo ext_info = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
		.pNext = &mod_info,
		.handleType = type,
	};
	const VkPhysicalDeviceImageFormatInfo2 info = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
		.pNext = &ext_info,
		.format = format,
		.type = VK_IMAGE_TYPE_2D,
		.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
		.usage = usage,
	};
	VkExternalImageFormatProperties ext_props = {
		.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES,
	};
	VkImageFormatProperties2 props = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2,
		.pNext = &ext_props,
	};
	if (img2(VK(a)->phys, &info, &props) != VK_SUCCESS ||
		!(ext_props.externalMemoryProperties.externalMemoryFeatures &
		  VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) ||
		props.imageFormatProperties.maxExtent.width < (uint32_t)t->w ||
		props.imageFormatProperties.maxExtent.height < (uint32_t)t->h)
		return false;
	/* The frame's rows at the buffer's pitch; a driver whose images of
	 * that layout want another refuses it. */
	const VkSubresourceLayout plane = { .rowPitch = t->pitch };
	const VkImageDrmFormatModifierExplicitCreateInfoEXT explicit_layout = {
		.sType =
		VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
		.drmFormatModifier = t->modifier,
		.drmFormatModifierPlaneCount = 1,
		.pPlaneLayouts = &plane,
	};
	const VkExternalMemoryImageCreateInfo ext_ci = {
		.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
		.pNext = &explicit_layout,
		.handleTypes = type,
	};
	const VkImageCreateInfo ci = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.pNext = &ext_ci,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = format,
		.extent = { (uint32_t)t->w, (uint32_t)t->h, 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
		.usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	VkImage image = VK_NULL_HANDLE;
	if (vkCreateImage(VK(a)->device, &ci, NULL, &image) != VK_SUCCESS)
		return false;
	VkMemoryRequirements mr;
	vkGetImageMemoryRequirements(VK(a)->device, image, &mr);
	const VkDeviceMemory mem =
		scan_dmabuf_memory(a, slot, t, VK_NULL_HANDLE, image, &mr, false);
	if (mem == VK_NULL_HANDLE) {
		vkDestroyImage(VK(a)->device, image, NULL);
		return false;
	}
	VK(a)->scan_img[slot]  = image;
	VK(a)->scan_mem[slot]  = mem;
	VK(a)->scan_laid[slot] = false;
	if (vkBindImageMemory(VK(a)->device, image, mem, 0) != VK_SUCCESS) {
		scan_free(a, slot);
		return false;
	}
	return true;
}

/* Slot `slot`'s buffer as a buffer of the device's, bound to a dma-buf of
 * it, or for a software rasteriser to a mapping of it (`host`,
 * RendererState::host_scan). The buffer is the frame's rows, the memory the
 * whole of the backend's buffer, which has room past them for a device that
 * asks more than a buffer's bytes (scan_make()). False, said, where it
 * cannot be. */
static bool scan_import_buffer(App *a, int slot, const KmsScanTarget *t,
							   bool host)
{
	const VkExternalMemoryBufferCreateInfo eb = {
		.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
		.handleTypes =
			host ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT
				 : VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
	};
	const VkBufferCreateInfo bci = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.pNext = &eb,
		.size = (VkDeviceSize)t->frame,
		.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	VkBuffer buf = VK_NULL_HANDLE;
	if (vkCreateBuffer(VK(a)->device, &bci, NULL, &buf) != VK_SUCCESS) {
		scan_say("the device will not import the scanout buffer");
		return false;
	}
	VkMemoryRequirements mr;
	vkGetBufferMemoryRequirements(VK(a)->device, buf, &mr);
	const VkDeviceMemory mem =
		host ? scan_host_memory(a, slot, t, &mr)
			 : scan_dmabuf_memory(a, slot, t, buf, VK_NULL_HANDLE, &mr, true);
	if (mem == VK_NULL_HANDLE) {
		vkDestroyBuffer(VK(a)->device, buf, NULL);
		return false;
	}
	VK(a)->scan_buf[slot] = buf;
	VK(a)->scan_mem[slot] = mem;
	if (vkBindBufferMemory(VK(a)->device, buf, mem, 0) != VK_SUCCESS) {
		scan_free(a, slot);
		scan_say("the device will not bind the scanout buffer");
		return false;
	}
	return true;
}

/* Slot `slot`'s buffer of the backend's pair `t` imported in that slot's
 * place: as an image where the device can (scan_import_image()), else as a
 * buffer. The import of the pair before is let go first, once the device
 * has finished every frame: one whose present failed was never waited for,
 * and may still be copying into it. */
static bool scan_import(App *a, int slot, const KmsScanTarget *t)
{
	if (FNL_FAULT("kms-scan-refused")) {
		scan_say("the scanout buffer's import was refused");
		return false;
	}
	if (t->pitch % 4u != 0) {
		scan_say("the scanout's pitch is no whole number of pixels");
		return false;
	}
	/* The slot's own import, and every other of a pair before this one:
	 * one the new pair has no third buffer for is never imported again,
	 * and would hold the backend's buffer it was made from until the
	 * device goes. */
	bool first = true, stale = false;
	for (int i = 0; i < SCAN_SLOTS; i++) {
		const bool held = VK(a)->scan_mem[i] != VK_NULL_HANDLE;
		first = first && !held;
		stale = stale || (held && (i == slot || VK(a)->scan_gen[i] != t->gen));
	}
	if (stale) {
		if (vk_frames_idle(a) != VK_SUCCESS)
			return false;
		for (int i = 0; i < SCAN_SLOTS; i++)
			if (VK(a)->scan_mem[i] != VK_NULL_HANDLE &&
				(i == slot || VK(a)->scan_gen[i] != t->gen))
				scan_free(a, i);
	}
	const bool host = VK(a)->host_scan;
	bool image      = false;
	if (!host && VK(a)->scan_mod) {
		image = scan_import_image(a, slot, t);
		/* Given up for the device at the first refusal, as the import
		 * itself is: every pair is made alike, a linear XRGB8888 buffer. */
		if (!image) {
			VK(a)->scan_mod = false;
			fnl_log(FNL_LOG_INFO, "KMS: the device will not take the "
					"scanout buffer as an image; it writes it as a buffer");
		}
	}
	if (!image && !scan_import_buffer(a, slot, t, host))
		return false;
	VK(a)->scan_gen[slot] = t->gen;
	/* Written by the device only from now: its first copy is whole. */
	VK(a)->scan_clean[slot] = false;
	if (first)
		fnl_log(FNL_LOG_INFO, "KMS: the %s copies each frame into the "
				"scanout buffer itself%s",
				host ? "rasteriser" : "GPU",
				host ? ", through a mapping of it"
				: scan_same_card(a) ? "" : ", from another card");
	return true;
}

static int scan_target(App *a, VkBuffer *buf, VkImage *image, uint32_t *row,
					   VkExtent2D *extent, int *slot)
{
	KmsScanTarget t;
	const int got = kms_scan_direct(a, &t);
	if (got == -1)
		return 0;
	if (got < 0) {
		scan_say("the scanout is not XRGB8888");
		return -2;
	}
	if (VK(a)->scan_gen[got] != t.gen && !scan_import(a, got, &t))
		return -1;
	*buf    = VK(a)->scan_buf[got];
	*image  = VK(a)->scan_img[got];
	*row    = t.pitch / 4u;
	*extent = (VkExtent2D){ (uint32_t)t.w, (uint32_t)t.h };
	*slot   = got;
	return 1;
}

static void scan_show(App *a, int slot)
{
	kms_scan_direct_show(a, slot);
}

/* The display path where vsync is off or the mode wants the copy path, or
 * the copy path taken for those where neither holds now: either way the
 * surface is made again, and create_surface() takes the other. A copy path
 * taken for any other reason -- no device takes the display, a second
 * window, HDR, a move -- is no vsync's to change, nor one for vsync or the
 * mode that an HDR ask would take again. */
static bool path_stale(const App *a, bool vsync)
{
	const bool fit = fit_wants_copy(a);
	if (VK(a)->copy_for_vsync || VK(a)->copy_for_fit)
		return vsync && !fit && !copy_held(a) && !hdr_wants_copy(a);
	return (!vsync || fit) && VK(a)->vk_display != VK_NULL_HANDLE &&
		   !VK(a)->present_copy;
}

const VkBridge vk_bridge_kms = {
	.backend            = BACKEND_KMS,
	.instance_extensions = instance_extensions,
	.create_surface      = create_surface,
	.can_draw            = can_draw,
	.direct              = direct,
	.scanout_take        = scanout_take,
	.driver_stamps       = driver_stamps,
	.driver_stamps_any   = driver_stamps_any,
	.display_keep        = display_keep,
	.display_kept        = display_kept,
	.display_take        = display_take,
	.display_let_go      = display_let_go,
	.display_end         = parked_let_go,
	.display_hdr         = display_hdr,
	.path_stale          = path_stale,
	.scan_target         = scan_target,
	.scan_show           = scan_show,
	.scan_free           = scan_free,
};
