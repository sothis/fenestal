/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The library's own keys as actions (FnlAction): what each is bound to, set
 * from a descriptor or at run time, and the one test app_key() asks of a
 * press. A binding is a word, the key in the low half and the FNL_MOD_*
 * mask in the high, so a reader on another thread never sees one half of a
 * change; the input thread reads, any thread writes. DESIGN *Keys and
 * focus*.
 */

#include "core/app.h"

#define BIND_KEY_MASK  0xffffu
#define BIND_MOD_SHIFT 16u
#define BIND_MODS_ALL                                                          \
	(FNL_MOD_SHIFT | FNL_MOD_CTRL | FNL_MOD_ALT | FNL_MOD_SUPER)

/* Every binding a window has before anyone binds one: the keys the library
 * has always acted on, none with a modifier, so they act whatever is held. */
static const FnlKey BIND_DEFAULTS[FNL_ACTION_COUNT] = {
	[FNL_ACTION_CLOSE]           = FNL_KEY_ESCAPE,
	[FNL_ACTION_FULLSCREEN]      = FNL_KEY_F11,
	[FNL_ACTION_METRICS]         = FNL_KEY_F5,
	[FNL_ACTION_SCENE_CLOCK]     = FNL_KEY_F2,
	[FNL_ACTION_RELEASE_POINTER] = FNL_KEY_F9,
	[FNL_ACTION_FOCUS]           = FNL_KEY_TAB,
};

static uint32_t bind_word(FnlKey key, uint32_t mods)
{
	return (uint32_t)key | (mods << BIND_MOD_SHIFT);
}

/* What the library can store: an action it has, a key it names or none,
 * and modifier bits it defines. A value outside them is a cast or a newer
 * header's, and storing it would bind a press that never comes. */
static bool bind_valid(FnlAction action, FnlKey key, uint32_t mods)
{
	return (unsigned)action < FNL_ACTION_COUNT &&
		   (key == FNL_KEY_UNKNOWN || echo_key_known(key)) &&
		   (mods & ~(uint32_t)BIND_MODS_ALL) == 0;
}

void binding_defaults(App *a)
{
	for (unsigned i = 0; i < FNL_ACTION_COUNT; i++)
		fnl_atomic_store_u32(&a->bindings[i], bind_word(BIND_DEFAULTS[i], 0));
}

FnlResult binding_check(const FnlBinding *b, size_t n, const char *desc)
{
	if (n && !b)
		return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
						"%s::bindings is NULL with a count of %zu", desc, n);
	for (size_t i = 0; i < n; i++)
		if (!bind_valid(b[i].action, b[i].key, b[i].mods))
			return fnl_fail(FNL_ERR_INVALID_ARGUMENT,
							"%s::bindings[%zu] names an action, a key or a "
							"modifier this library does not have",
							desc, i);
	return FNL_OK;
}

/* After binding_check() and binding_defaults(): a later entry for the same
 * action wins, as a later fnl_set_binding() would. */
void binding_apply(App *a, const FnlBinding *b, size_t n)
{
	for (size_t i = 0; i < n; i++)
		fnl_atomic_store_u32(&a->bindings[b[i].action],
							 bind_word(b[i].key, b[i].mods));
}

/* The modifiers a binding can name, as held now: left or right alike. */
static uint32_t mods_held(const App *a)
{
	uint32_t m = 0;
	if (fnl_key_down(a, FNL_KEY_LSHIFT) || fnl_key_down(a, FNL_KEY_RSHIFT))
		m |= FNL_MOD_SHIFT;
	if (fnl_key_down(a, FNL_KEY_LCTRL) || fnl_key_down(a, FNL_KEY_RCTRL))
		m |= FNL_MOD_CTRL;
	if (fnl_key_down(a, FNL_KEY_LALT) || fnl_key_down(a, FNL_KEY_RALT))
		m |= FNL_MOD_ALT;
	if (fnl_key_down(a, FNL_KEY_LSUPER) || fnl_key_down(a, FNL_KEY_RSUPER))
		m |= FNL_MOD_SUPER;
	return m;
}

/* Whether a press of `k` runs `action`, and for the focus which way. A
 * binding with no modifier acts whatever is held, as every binding did
 * before there were modifiers; one with modifiers acts when exactly those
 * are held. The focus takes Shift as its direction unless Shift is one of
 * its own modifiers, so Tab and Shift+Tab stay one binding. */
bool binding_acts(const App *a, FnlAction action, FnlKey k, bool *back)
{
	const uint32_t w    = fnl_atomic_load_u32(&a->bindings[action]);
	const FnlKey key    = (FnlKey)(w & BIND_KEY_MASK);
	const uint32_t mods = w >> BIND_MOD_SHIFT;
	if (key == FNL_KEY_UNKNOWN || key != k)
		return false;
	uint32_t held = mods_held(a);
	const bool shift_steers =
		action == FNL_ACTION_FOCUS && !(mods & FNL_MOD_SHIFT);
	if (back)
		*back = shift_steers && (held & FNL_MOD_SHIFT);
	if (!mods)
		return true;
	if (shift_steers)
		held &= ~(uint32_t)FNL_MOD_SHIFT;
	return held == mods;
}

bool fnl_set_binding(FnlApp *app, FnlAction action, FnlKey key, uint32_t mods)
{
	App *a = (App *)app;
	if (!a || !bind_valid(action, key, mods))
		return false;
	const uint32_t word = bind_word(key, mods);
	if (fnl_atomic_load_u32(&a->bindings[action]) != word) {
		fnl_atomic_store_u32(&a->bindings[action], word);
		if (action == FNL_ACTION_METRICS && fnl_metrics_panel(app))
			fnl_invalidate(app);
	}
	return true;
}

FnlKey fnl_binding(const FnlApp *app, FnlAction action, uint32_t *mods)
{
	const App *a = (const App *)app;
	if (mods)
		*mods = 0;
	if (!a || (unsigned)action >= FNL_ACTION_COUNT)
		return FNL_KEY_UNKNOWN;
	const uint32_t w = fnl_atomic_load_u32(&a->bindings[action]);
	if (mods)
		*mods = w >> BIND_MOD_SHIFT;
	return (FnlKey)(w & BIND_KEY_MASK);
}
