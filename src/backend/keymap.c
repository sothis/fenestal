/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * The layout: keysyms to code points, the level a set of modifiers selects,
 * and the dead keys. backend/keymap.h has what this is a substitute for and
 * where it stops short; the reader for XKB's text keymaps is keymap_xkb.c.
 */

#include "core/app.h"

#include "backend/keymap.h"
#include "backend/keysym_table.h"

#define KEYSYM_UCS_ROWS (sizeof KEYSYM_UCS / sizeof KEYSYM_UCS[0])

/* keysymdef.h's blocks, by number. tools/mkkeysyms.c tests the same ranges
 * and refuses to make a table that the shortcuts below are untrue of. */
#define KEYSYM_FUNC_FIRST 0xfd00u
#define KEYSYM_FUNC_LAST  0xffffu
#define KEYSYM_DEAD_FIRST 0xfe50u
#define KEYSYM_DEAD_LAST  0xfe93u
#define KEYSYM_KP_FIRST   0xff80u
#define KEYSYM_KP_LAST    0xffbdu
#define KEYSYM_KP_HOME    0xff95u /* the first of the keypad's moves */
#define KEYSYM_KP_DELETE  0xff9fu /* and the last */
#define KEYSYM_BACKSPACE  0xff08u
#define KEYSYM_ESCAPE     0xff1bu

/* ---- keysyms ------------------------------------------------------------- */

/* The keypad's keysyms, which Num Lock selects where Shift selects letters. */
static bool keysym_is_keypad(uint32_t sym)
{
	return sym >= KEYSYM_KP_FIRST && sym <= KEYSYM_KP_LAST;
}

/* What xkeyboard-config's compat binds with `repeat= False`: the modifiers,
 * the locks and the ISO level and group keys. */
static bool keysym_held_only(uint32_t sym)
{
	return (sym >= 0xffe1u && sym <= 0xffeeu) ||     /* Shift_L..Hyper_R */
		   (sym >= 0xfe01u && sym <= 0xfe13u) ||     /* ISO_Lock..Level5 */
		   sym == 0xff7eu ||                         /* Mode_switch */
		   sym == 0xff7fu ||                         /* Num_Lock */
		   sym == 0xff14u;                           /* Scroll_Lock */
}

uint32_t keysym_to_ucs(uint32_t sym)
{
	/* Latin-1 is numbered as itself, and so is everything Unicode has added
	 * since: the code point plus KEYSYM_UNICODE. Only the legacy ranges
	 * between the two -- Latin-2 to 9, Greek, Cyrillic, the keypad -- need
	 * the table. */
	if ((sym >= 0x20 && sym <= 0x7e) || (sym >= 0xa0 && sym <= 0xff))
		return sym;
	if ((sym & 0xff000000u) == KEYSYM_UNICODE)
		return sym & 0x00ffffffu;

	/* The function block prints nothing outside the keypad, and it is most
	 * of what an X server hands over: every Shift, arrow and function key. */
	if (sym >= KEYSYM_FUNC_FIRST && sym <= KEYSYM_FUNC_LAST &&
		!keysym_is_keypad(sym))
		return 0;

	size_t lo = 0, hi = KEYSYM_UCS_ROWS;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (KEYSYM_UCS[mid].sym == sym)
			return KEYSYM_UCS[mid].ucs;
		if (KEYSYM_UCS[mid].sym < sym)
			lo = mid + 1;
		else
			hi = mid;
	}
	return 0;
}

/* ---- levels -------------------------------------------------------------- */

/* The small letters xkeyboard-config's layouts have, in runs: the first, the
 * last, how far one is from the next, and the first one's capital, which the
 * others' keep pace with. The first run a letter is in is its own. It is
 * Unicode's simple mapping, and sharp s as libxkbcommon and libX11 have it;
 * left out are the micro sign, a unit whose capital would be Greek's M, and
 * Georgian, whose capitals few fonts draw and whose keys have Latin ones
 * under Shift. A script missing from here types correctly and ignores Caps
 * Lock. */
static const struct {
	uint32_t first, last, step, upper;
} CASES[] = {
	{ 0x0061, 0x007a, 1, 0x0041 }, { 0x00df, 0x00df, 1, 0x1e9e },
	{ 0x00e0, 0x00f6, 1, 0x00c0 }, { 0x00f8, 0x00fe, 1, 0x00d8 },
	{ 0x00ff, 0x00ff, 1, 0x0178 }, { 0x0131, 0x0131, 1, 0x0049 },
	{ 0x0101, 0x0137, 2, 0x0100 }, { 0x013a, 0x0148, 2, 0x0139 },
	{ 0x014b, 0x0177, 2, 0x014a }, { 0x017a, 0x017e, 2, 0x0179 },
	{ 0x017f, 0x017f, 1, 0x0053 }, { 0x0192, 0x0192, 1, 0x0191 },
	{ 0x0199, 0x0199, 1, 0x0198 }, { 0x019b, 0x019b, 1, 0xa7dc },
	{ 0x019e, 0x019e, 1, 0x0220 }, { 0x01a1, 0x01a5, 2, 0x01a0 },
	{ 0x01b0, 0x01b0, 1, 0x01af }, { 0x01b4, 0x01b6, 2, 0x01b3 },
	{ 0x01c5, 0x01c5, 1, 0x01c4 }, { 0x01c6, 0x01c6, 1, 0x01c4 },
	{ 0x01c8, 0x01c8, 1, 0x01c7 }, { 0x01c9, 0x01c9, 1, 0x01c7 },
	{ 0x01cb, 0x01cb, 1, 0x01ca }, { 0x01cc, 0x01cc, 1, 0x01ca },
	{ 0x01ce, 0x01dc, 2, 0x01cd }, { 0x01dd, 0x01dd, 1, 0x018e },
	{ 0x01df, 0x01ef, 2, 0x01de }, { 0x01f2, 0x01f2, 1, 0x01f1 },
	{ 0x01f3, 0x01f3, 1, 0x01f1 }, { 0x01f5, 0x01f5, 1, 0x01f4 },
	{ 0x01f9, 0x021f, 2, 0x01f8 }, { 0x0223, 0x0233, 2, 0x0222 },
	{ 0x0242, 0x0242, 1, 0x0241 }, { 0x0251, 0x0251, 1, 0x2c6d },
	{ 0x0253, 0x0253, 1, 0x0181 }, { 0x0254, 0x0254, 1, 0x0186 },
	{ 0x0256, 0x0257, 1, 0x0189 }, { 0x0259, 0x0259, 1, 0x018f },
	{ 0x025b, 0x025b, 1, 0x0190 }, { 0x0263, 0x0263, 1, 0x0194 },
	{ 0x0266, 0x0266, 1, 0xa7aa }, { 0x0268, 0x0268, 1, 0x0197 },
	{ 0x0269, 0x0269, 1, 0x0196 }, { 0x026a, 0x026a, 1, 0xa7ae },
	{ 0x026f, 0x026f, 1, 0x019c }, { 0x0272, 0x0272, 1, 0x019d },
	{ 0x027d, 0x027d, 1, 0x2c64 }, { 0x0282, 0x0282, 1, 0xa7c5 },
	{ 0x0283, 0x0283, 1, 0x01a9 }, { 0x0288, 0x0288, 1, 0x01ae },
	{ 0x0289, 0x0289, 1, 0x0244 }, { 0x028a, 0x028b, 1, 0x01b1 },
	{ 0x0292, 0x0292, 1, 0x01b7 }, { 0x037b, 0x037d, 1, 0x03fd },
	{ 0x03c2, 0x03c2, 1, 0x03a3 }, { 0x03b1, 0x03cb, 1, 0x0391 },
	{ 0x03d0, 0x03d0, 1, 0x0392 }, { 0x03d1, 0x03d1, 1, 0x0398 },
	{ 0x03d5, 0x03d5, 1, 0x03a6 }, { 0x03d6, 0x03d6, 1, 0x03a0 },
	{ 0x03d7, 0x03d7, 1, 0x03cf }, { 0x03d9, 0x03ef, 2, 0x03d8 },
	{ 0x03f0, 0x03f0, 1, 0x039a }, { 0x03f1, 0x03f1, 1, 0x03a1 },
	{ 0x03f2, 0x03f2, 1, 0x03f9 }, { 0x03f3, 0x03f3, 1, 0x037f },
	{ 0x03f5, 0x03f5, 1, 0x0395 }, { 0x03fb, 0x03fb, 1, 0x03fa },
	{ 0x0430, 0x044f, 1, 0x0410 }, { 0x0450, 0x045f, 1, 0x0400 },
	{ 0x0461, 0x0481, 2, 0x0460 }, { 0x048b, 0x04bf, 2, 0x048a },
	{ 0x04c2, 0x04ce, 2, 0x04c1 }, { 0x04d1, 0x052f, 2, 0x04d0 },
	{ 0x0561, 0x0586, 1, 0x0531 }, { 0x1e01, 0x1e95, 2, 0x1e00 },
	{ 0x1e9b, 0x1e9b, 1, 0x1e60 }, { 0x1ea1, 0x1eff, 2, 0x1ea0 },
	{ 0xa78c, 0xa78c, 1, 0xa78b }, { 0x10597, 0x105bc, 1, 0x10570 },
};
#define CASE_RUNS (sizeof CASES / sizeof CASES[0])

/* A letter's capital, or `c` itself where it has none here. */
static uint32_t ucs_upper(uint32_t c)
{
	for (size_t i = 0; i < CASE_RUNS; i++)
		if (c >= CASES[i].first && c <= CASES[i].last &&
			(c - CASES[i].first) % CASES[i].step == 0)
			return CASES[i].upper + (c - CASES[i].first);
	return c;
}

/* A small letter under a capital, one letter's two cases or not. */
static bool ucs_cased(uint32_t lo, uint32_t up)
{
	if (ucs_upper(lo) == lo)
		return false;
	for (size_t i = 0; i < CASE_RUNS; i++)
		if (up >= CASES[i].upper &&
			up - CASES[i].upper <= CASES[i].last - CASES[i].first &&
			(up - CASES[i].upper) % CASES[i].step == 0)
			return true;
	return false;
}

/* The capital of `c`, what the level's keysym `sym` prints. A Unicode keysym
 * below U+0100 is no letter: those have keysyms of their own, and a layout
 * that writes one so means a code in an 8-bit font -- Tamil's, in TAB. */
static uint32_t level_upper(uint32_t sym, uint32_t c)
{
	return sym >= KEYSYM_UNICODE && sym < KEYSYM_UNICODE + 0x100
		 ? c : ucs_upper(c);
}

/* The key's keysym and what it prints, chosen together so that neither
 * caller can pick a different level from the other. `sym` is what a dead key
 * is recognised by, since a dead key prints nothing. */
static uint32_t keymap_lookup(const Keymap *km, unsigned code,
							  const KeyMods *mods, uint32_t *sym)
{
	*sym = 0;
	if (code >= KEYMAP_CODES)
		return 0;

	/* A key that defines fewer groups than the layout has serves every group
	 * from the ones it does define -- Space is Space in both halves of a
	 * two-layout keyboard. */
	unsigned g = mods->group < KEYMAP_GROUPS ? mods->group : 0;
	const uint32_t *lv = km->sym[code][g];
	if (!lv[0] && !lv[1] && !lv[2] && !lv[3]) {
		g  = 0;
		lv = km->sym[code][0];
	}

	/* AltGr moves to the second pair where there is one, and is ignored
	 * where there is not, so it never turns a letter into nothing. */
	const unsigned base = (mods->level3 && (lv[2] || lv[3])) ? 2 : 0;
	/* Either of the pair may be the only one there: a level left empty
	 * under one that is not is a key that prints only with Shift. */
	const uint32_t lo = lv[base];
	uint32_t up       = lv[base + 1];
	if (!lo && !up)
		return 0;
	/* A group or level key over one that prints is not Shift's: the space
	 * bar has ISO_Next_Group there for Super, Alt or Ctrl
	 * (grp:win_space_toggle), and a space typed with Shift held is one. */
	if (keysym_held_only(up) && keysym_to_ucs(lo))
		up = 0;

	/* The keypad, known by its own symbol on the second level or by one of
	 * its moves on the first: the second is a digit on ten of those and a
	 * plain character on the decimal key, `period` in French. Num Lock picks
	 * it, and Shift picks it back; Shift alone does only where the key has
	 * AltGr's levels too. XKB's KEYPAD type gives it no row, so that Shift
	 * with the keypad's Home selects a line and does not type a 7 over it. */
	const bool move = !base && lo >= KEYSYM_KP_HOME && lo <= KEYSYM_KP_DELETE;
	if (up && (move || keysym_is_keypad(up))) {
		const bool second = mods->num ? !mods->shift
									  : mods->shift && (lv[2] || lv[3]);
		*sym = second ? up : lo;
		const uint32_t c = keysym_to_ucs(*sym);
		return mods->lock ? level_upper(*sym, c) : c;
	}

	/* A key listing one symbol is that symbol in both cases, which for a
	 * letter means its upper case is implied. */
	const uint32_t lo_c = lo ? keysym_to_ucs(lo) : 0;
	const uint32_t up_c = up ? keysym_to_ucs(up) : level_upper(lo, lo_c);

	bool second = mods->shift, capital = false;
	if (mods->lock) {
		unsigned caps = km->caps[code][g][base / 2];
		/* With no type named, AltGr's pair turns only where the plain one
		 * does: one type has both. */
		if (caps == KEY_CAPS_AUTO)
			caps = ucs_cased(lo_c, up_c) &&
				   (!base || ucs_cased(keysym_to_ucs(lv[0]),
									   keysym_to_ucs(lv[1])))
				 ? KEY_CAPS_TURN : KEY_CAPS_CAPITAL;
		caps  >>= mods->shift ? KEY_CAPS_SHIFT : 0;
		second  = (caps & KEY_CAPS_SECOND) != 0;
		capital = (caps & KEY_CAPS_UPPER) != 0;
	}
	*sym = second && up ? up : lo;
	const uint32_t c = second ? up_c : lo_c;
	return capital ? level_upper(*sym, c) : c;
}

/* ---- dead keys ----------------------------------------------------------- */

#define COMPOSE_ROWS (sizeof COMPOSE_TABLE / sizeof COMPOSE_TABLE[0])
#define SPACING_ROWS (sizeof DEAD_SPACING / sizeof DEAD_SPACING[0])

/* The dead_* block of keysymdef.h. Wider than the accents the table knows:
 * a dead key with no row still has to be swallowed as one, or it would fall
 * through as a key that types nothing and leave the next letter bare with no
 * sign that an accent had been asked for. */
static bool keysym_is_dead(uint32_t sym)
{
	return sym >= KEYSYM_DEAD_FIRST && sym <= KEYSYM_DEAD_LAST;
}

/* What an accent types with no letter to go on, `then` a space or the same
 * accent again. */
typedef enum { DEAD_TWICE = 1, DEAD_THEN_SPACE = 2 } DeadThen;

static uint32_t dead_spacing(uint32_t dead, DeadThen then)
{
	for (size_t i = 0; i < SPACING_ROWS; i++)
		if (DEAD_SPACING[i][0] == dead)
			return DEAD_SPACING[i][then];
	return 0;
}

static uint32_t compose(uint32_t dead, uint32_t base)
{
	size_t lo = 0, hi = COMPOSE_ROWS;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		const ComposeRow *r = &COMPOSE_TABLE[mid];
		if (r->dead == dead && r->base == base)
			return r->made;
		if (r->dead < dead || (r->dead == dead && r->base < base))
			lo = mid + 1;
		else
			hi = mid;
	}
	return 0;
}

uint32_t keymap_type(const Keymap *km, KeyCompose *kc, unsigned code,
					 const KeyMods *mods, bool repeat)
{
	uint32_t sym;
	if (mods->command)
		return 0;
	const uint32_t c = keymap_lookup(km, code, mods, &sym);

	if (keysym_is_dead(sym)) {
		if (repeat)
			return 0;
		/* The same accent twice is the accent itself. A different one
		 * replaces what was held: two accents on one letter is a sequence
		 * this does not know. */
		if (kc->dead == sym) {
			kc->dead = 0;
			return dead_spacing(sym, DEAD_TWICE);
		}
		kc->dead = sym;
		return 0;
	}

	/* BackSpace and Escape are how an accent typed by mistake is taken back,
	 * and neither prints, so they have to be named. */
	if (sym == KEYSYM_BACKSPACE || sym == KEYSYM_ESCAPE)
		kc->dead = 0;
	/* Anything else that prints nothing -- Shift on its way to a capital, an
	 * arrow, a function key -- leaves the accent held. */
	if (!c || !kc->dead)
		return c;

	const uint32_t dead = kc->dead;
	kc->dead = 0;
	if (c == ' ')
		return dead_spacing(dead, DEAD_THEN_SPACE);
	const uint32_t made = compose(dead, c);
	return made ? made : c;
}

void keymap_composing(const KeyCompose *kc, char out[8])
{
	uint32_t c = kc->dead ? dead_spacing(kc->dead, DEAD_TWICE) : 0;
	if (c >= 0x300 && c <= 0x36f) /* a mark, with nothing to stand on */
		c = 0;
	out[c ? utf8_encode(c, out) : 0] = '\0';
}

/* ---- groups -------------------------------------------------------------- */

/* keysymdef.h's group keys, each a lock in XKB's compat map, and its _Lock
 * one more. */
#define KEYSYM_NEXT_GROUP  0xfe08u
#define KEYSYM_PREV_GROUP  0xfe0au
#define KEYSYM_FIRST_GROUP 0xfe0cu
#define KEYSYM_LAST_GROUP  0xfe0eu

bool keymap_key_repeats(const Keymap *km, unsigned code)
{
	if (code >= KEYMAP_CODES)
		return false;
	for (unsigned g = 0; g < KEYMAP_GROUPS; g++)
		if (keysym_held_only(km->sym[code][g][0]))
			return false;
	return true;
}

unsigned keymap_groups(const Keymap *km)
{
	unsigned groups = 1;
	for (unsigned code = 0; code < KEYMAP_CODES; code++)
		for (unsigned g = groups; g < KEYMAP_GROUPS; g++)
			for (unsigned level = 0; level < KEYMAP_LEVELS; level++)
				if (km->sym[code][g][level])
					groups = g + 1;
	return groups;
}

uint32_t keymap_pressed_sym(const Keymap *km, unsigned code,
							const KeyMods *mods)
{
	if (code >= KEYMAP_CODES)
		return 0;
	/* The group's own symbols, or the first group's where the key has none
	 * in it -- as typing serves them, and how a group key written once, in
	 * the first group, takes every group back out. */
	unsigned g = mods->group < KEYMAP_GROUPS ? mods->group : 0;
	const uint32_t *lv = km->sym[code][g];
	if (!lv[0] && !lv[1] && !lv[2] && !lv[3]) {
		g = 0;
		lv = km->sym[code][0];
	}
	/* AltGr's pair as typing takes it: Left Alt under grp:alt_altgr_toggle
	 * has its group key there, for AltGr held first. And a key of one level
	 * is that whatever is held. */
	const unsigned base = (mods->level3 && (lv[2] || lv[3])) ? 2 : 0;
	/* What Caps Lock does where the key's type names it: under
	 * shift:both_capslock_cancel two Shifts set it, and one, whose second
	 * level it is, gives it back. */
	const unsigned caps = mods->lock ? km->caps[code][g][base / 2]
									 : KEY_CAPS_AUTO;
	bool second;
	switch ((KeySelect)km->select[code][g]) {
	case KEY_SELECT_ALT:   second = mods->alt;   break;
	case KEY_SELECT_CTRL:  second = mods->ctrl;  break;
	case KEY_SELECT_SUPER: second = mods->super; break;
	default:
		second = caps == KEY_CAPS_AUTO ? mods->shift
			   : ((caps >> (mods->shift ? KEY_CAPS_SHIFT : 0)) &
				  KEY_CAPS_SECOND) != 0;
		break;
	}
	return second && lv[base + 1] ? lv[base + 1] : lv[base];
}

bool keymap_group_key(const Keymap *km, unsigned code, const KeyMods *mods,
					  unsigned groups, unsigned *group)
{
	if (groups == 0)
		return false;
	const uint32_t sym = keymap_pressed_sym(km, code, mods);
	const unsigned now = mods->group % groups;
	switch (sym & ~1u) {            /* a _Lock is the one after */
	case KEYSYM_NEXT_GROUP:  *group = (now + 1) % groups;          break;
	case KEYSYM_PREV_GROUP:  *group = (now + groups - 1) % groups; break;
	case KEYSYM_FIRST_GROUP: *group = 0;                           break;
	case KEYSYM_LAST_GROUP:  *group = groups - 1;                  break;
	default:                 return false;
	}
	return true;
}
