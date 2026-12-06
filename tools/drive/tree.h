/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright (c) 2026 Janos Sonntag
 *
 * Where a tree is. build.sh puts each under build/<group>/<tree>/<variant>,
 * the group being the tree's name up to its first dash -- linux-x86_64-v2
 * and linux-arm64 are linux's, win64-clang-ucrt is win64's, macos-universal
 * is macos's -- so a name is all a path wants, and a tool says the tree by
 * its name alone, as build.sh takes it. The depth is said here once: a
 * program built into a tree finds the checkout four levels above its own
 * directory, and every tool that climbs there climbs by TREE_UP.
 */
#ifndef FNL_DRIVE_TREE_H
#define FNL_DRIVE_TREE_H

#include <string.h>

/* From a program's own directory, build/<group>/<tree>/<variant>, to the
 * top of the checkout. */
#define TREE_UP "/../../../.."

/* The arguments a "%.*s/%s" in a format takes for build/<group>/<tree>. */
#define TREE_PATH(t) (int)strcspn((t), "-"), (t), (t)

#endif /* FNL_DRIVE_TREE_H */
