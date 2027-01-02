# Third-party notices

This file has two parts. **Part 1** is the material in this repository that
this project did not author: what it is, where it ends up, and under which
licence. **Part 2** is what a build brings in from outside the repository --
code compiled in from the build machine, and libraries put beside the
programs or around them -- and what stays out of every copy.

The sections of Part 1 are the authoritative enumeration. Prose that
summarises them, here or in [`LICENSE`](LICENSE), says "and everything else
in Part 1" rather than reciting them, because a recited list goes stale.

The grants in [`LICENSE`](LICENSE) clauses 1 to 3 -- MIT for the code, CC BY
4.0 for the documentation, CC0 for `demos/` and `examples/` -- cover **this
project's own contribution**. They do not, and cannot, grant rights in what
is recorded here; see `LICENSE` clause 4. Anyone redistributing Fenestal, in
source or binary form, carries this file with it.

---

# Part 1 -- In this repository

## 1.1 Ubuntu Sans and Ubuntu Sans Mono -- `fonts/ubuntu/`

| | |
|---|---|
| Files | `UbuntuSans-Regular.ttf`, `UbuntuSans-Medium.ttf` (1.006), `UbuntuSansMono-Regular.ttf`, `UbuntuSansMono-Medium.ttf` (1.100) |
| From | Canonical's own releases |
| Copyright | Copyright 2011, 2022, 2023 Canonical Ltd. (`fonts/ubuntu/COPYRIGHT.txt`) |
| Licence | Ubuntu Font Licence 1.0 (`fonts/ubuntu/LICENCE.txt`) |
| Ends up in | every binary: `tools/mkfont` bakes a glyph atlas from the two Regular faces at build time -- Fenestal Glyphs Sans and Mono -- and the atlas is compiled into the library; the brand kit (`docs/brand/`), whose type `tools/mkbrand.c` sets from all four as outlines |

The atlas is a Modified Version of the font software, and stays under the
Ubuntu Font Licence inside the binary that carries it; the rest of that
binary is not covered by it. Condition 1 of the licence has every copy carry
the notice and the licence, so both are built into the library beside the
atlas: a program reaches them through `fnl_font_notice()` and
`fnl_font_licence()`, the testbed prints them with `--licence`, and
`examples/hello.c` shows a program doing the same. A program that ships
Fenestal should offer them likewise.

The licence is neither OSI-approved nor DFSG-free. Its condition 2 governs
the *name* of a Modified Version, and the atlas is renamed as its condition
2(b) asks of one Substantially Changed -- a fixed-size coverage subset with
no outlines: **Fenestal Glyphs Sans**, from Ubuntu Sans, and **Fenestal
Glyphs Mono**, from Ubuntu Sans Mono. The name is stated in
`fonts/ubuntu/COPYRIGHT.txt`, the notice built into every binary, so it
travels with every copy; nothing calls the atlas by either face's name, and
"baked from" the faces is acknowledgement, which condition 3 allows.
DESIGN.md *Licence* has the reasoning.

## 1.2 Wayland protocol definitions -- `protocols/`

Copied from wayland-protocols, each file unmodified and carrying its own
notice in its `<copyright>` element. `wayland-scanner` generates C from them
in every Linux and FreeBSD tree, and that code -- the interface tables and
the request stubs -- is compiled into the library, with the notice copied
into each generated file.

| File | Copyright | Licence |
|---|---|---|
| `color-management-v1.xml` | 2019 Sebastian Wick; 2019 Erwin Burema; 2020 AMD; 2020-2024 Collabora, Ltd.; 2024 Xaver Hugl; 2022-2025 Red Hat, Inc. | MIT |
| `cursor-shape-v1.xml` | 2018 The Chromium Authors; 2023 Simon Ser | MIT |
| `fractional-scale-v1.xml` | 2022 Kenny Levinsen | MIT |
| `pointer-constraints-unstable-v1.xml` | 2014 Jonas Ådahl; 2015 Red Hat Inc. | MIT |
| `pointer-warp-v1.xml` | 2024 Neal Gompa; 2024 Xaver Hugl; 2024 Matthias Klumpp; 2024 Vlad Zahorodnii | MIT |
| `presentation-time.xml` | 2013-2014 Collabora, Ltd. | MIT |
| `relative-pointer-unstable-v1.xml` | 2014 Jonas Ådahl; 2015 Red Hat Inc. | MIT |
| `tablet-v2.xml` | 2014 Stephen "Lyude" Chandler Paul; 2015-2024 Red Hat, Inc. | MIT |
| `text-input-unstable-v3.xml` | 2012, 2013 Intel Corporation; 2015, 2016 Jan Arne Petersen; 2017, 2018 Red Hat, Inc.; 2018 Purism SPC | HPND-sell-variant |
| `viewporter.xml` | 2013-2016 Collabora, Ltd. | MIT |
| `xdg-activation-v1.xml` | 2020 Aleix Pol Gonzalez; 2020 Carlos Garnacho | MIT |
| `xdg-decoration-unstable-v1.xml` | 2018 Simon Ser | MIT |
| `xdg-shell.xml` | 2008-2013 Kristian Høgsberg; 2013 Rafael Antognolli; 2013 Jasper St. Pierre; 2010-2013 Intel Corporation; 2015-2017 Samsung Electronics Co., Ltd; 2015-2017 Red Hat Inc. | MIT |
| `xdg-toplevel-icon-v1.xml` | 2023-2024 Matthias Klumpp; 2024 David Edmundson | MIT |

The full text of each notice is the file's own; this table is a summary of
it.

## 1.3 The keysym table -- `src/backend/keysym_table.h`

`tools/mkkeysyms.c` generates the table from X.Org's `keysymdef.h`: each
keysym's name, its value and the code point it stands for. The generator and
the table's shape are this project's; the correspondence is X.Org's, and
travels under `keysymdef.h`'s notice, reproduced in full in
`src/backend/keysym_notice.txt` beside it -- The Open Group's (Copyright
1987, 1994, 1998) and Digital Equipment Corporation's (Copyright 1987), both
permissive. The table's values are compiled into every Linux and FreeBSD
binary, and its names into the XKB reader that Wayland and KMS share
(`keymap_xkb.c`). The table's header carries an `SPDX-FileComment` saying so,
for a scanner that reads the tag and not this file.

## 1.4 The fuzz corpus -- `tools/fuzz/corpus/`

Inputs the fuzz harnesses replay on every native build; nothing compiles
them into a binary.

- `rules/evdev-small.rules` is an excerpt of xkeyboard-config's
  `rules/evdev`, cut to one row of each shape the file has, under
  xkeyboard-config's own permissive notices (its `COPYING`).
- `rules/console.conf` is a console keyboard configuration in the format of
  Debian's `keyboard(5)`, header comment included: a handful of variable
  assignments, recorded here for completeness.

The other corpus files were written for the harnesses.

## 1.5 The Contributor Covenant -- `CODE_OF_CONDUCT.md`

| | |
|---|---|
| File | `CODE_OF_CONDUCT.md` |
| Adapted from | Contributor Covenant, version 2.1, with this project's address for reports |
| Source | <https://www.contributor-covenant.org/version/2/1/code_of_conduct.html> |

> This Code of Conduct is adapted from the Contributor Covenant, version 2.1.
> The Community Impact Guidelines in it were inspired by Mozilla's code of
> conduct enforcement ladder.

That attribution is the one the Covenant supplies with its text, and the file
carries it in its own *Attribution* section. The text is not this project's,
so `LICENSE` clause 2 does not extend to it.

**The licence of the text is not clearly stated by its publisher.** The
`EthicalSource/contributor_covenant` repository carries the Hippocratic
License 3.0, which covers the website's source; the version 2.1 page states no
licence for the code-of-conduct text itself, and neither does the text.
Descriptions of it as CC BY 4.0 are widely repeated and could not be confirmed
against anything the publisher says today, so this entry does not repeat
them. What is certain is that the Covenant asks to be attributed when
adapted, and it is. The question is recorded as open, not settled.

## 1.6 Freeverb's tuning -- `src/audio/mixer.c`

The voices' room reverb is this project's own code, set to the figures of
Freeverb, Jezar at Dreampoint's reverb, which its author placed in the public
domain: the lengths of its eight comb and four all-pass filters at 44.1
kHz, the right side's spread, and its scales of input, room, damping and
return (`COMB_LENGTH`, `PASS_LENGTH`, `REVERB_*`). They are compiled into
every binary. Public-domain material asks for no notice; it is recorded
here because the figures are not this project's, and the file carries an
`SPDX-FileComment` saying so.

---

# Part 2 -- Outside this repository

## 2.1 Compiled in from the build machine

- **Wayland's core protocol.** Every Linux and FreeBSD tree generates the core
  protocol's interface objects from the build machine's installed
  `wayland.xml` and compiles them into the library, whose own they are in
  place of `libwayland-client`'s. That file is Copyright
  2008-2011 Kristian Høgsberg, 2010-2011 Intel Corporation and 2012-2013
  Collabora, Ltd., under the MIT licence, and its notice is copied into the
  generated file.
- **Tool output.** `glslangValidator`, `spirv-cross` and Microsoft's `dxc`
  translate this project's own shaders; FreeType, in `tools/mkfont`,
  rasterises the fonts of 1.1. What they produce is this project's shaders
  and the fonts' glyphs, under clause 1 and 1.1 respectively; none of those
  tools is linked into anything the build makes.
- **winpthreads, in the `win64-gcc-ucrt` tree** (MIT). gcc's thread-locals
  are emulated through libgcc's `emutls.o`, whose locks are winpthreads', so
  the programs and `libfenestal.dll` that tree builds link it statically
  (`-static`) and it is inside every binary of that tree; the other trees
  have thread-locals of the system's own. Copyright (c) 2011 mingw-w64
  project.

  ```
  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in
  all copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
  FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
  DEALINGS IN THE SOFTWARE.
  ```

## 2.2 Beside the programs, and around them

- **MoltenVK** (Apache-2.0). `tools/moltenvk.c` fetches one pinned release,
  and `build.sh` puts `libMoltenVK.dylib` into every macOS tree beside the
  programs, with its licence as `MoltenVK-LICENSE.txt`. The library opens it
  at run time; nothing links it.
- **The Vulkan loader and Khronos' validation layer for macOS** (Apache-2.0).
  `tools/vulkan_macos.c` builds them from pinned sources; the harness puts
  them beside a program for a checker round on the Mac, with their licence
  as `Vulkan-LICENSE.txt`, and never into a tree.
- **AppImage's type2-runtime** (MIT), which has statically linked into it
  musl libc (MIT), libfuse (LGPL-2.1), squashfuse (BSD-2-Clause), zstd
  (BSD-3-Clause) and zlib (zlib licence). `tools/linuxpack.c` fetches one
  pinned release, and each AppImage a Linux release tree makes is that
  runtime, unmodified, with the program's squashfs image after it. The
  runtime carries its own notice naming those parts and where its source
  is, `https://github.com/AppImage/type2-runtime`.
- **pelf's AppBundle runtime** (BSD-3-Clause, Copyright (c) 2024 xplshn),
  a static Go program carrying squashfuse 0.6.1 (BSD-2-Clause), Go's own
  libraries (BSD-3-Clause) and the Go modules named in 2.4.
  `tools/linuxpack.c` takes it from one pinned release of pelf,
  `https://github.com/xplshn/pelf`, and each AppBundle a Linux release
  tree makes is that runtime with one ELF section added -- the bundle's
  identity -- three bytes of its header set as pelf sets them, and the
  program's squashfs image after it. A FreeBSD release tree's AppBundles
  are the same around a runtime `tools/linuxpack.c` builds from that
  release's source, modified by the five changes `PELF_FIXES` there
  lists, and carrying no squashfuse: it runs the machine's.
- **The Flatpak bundles** carry the program and nothing of a runtime's:
  they name `org.freedesktop.Platform`, which installing one fetches from
  Flathub, under its own licences.

Each AppImage, AppBundle and Flatpak bundle also holds `LICENSE` and this
file under `share/doc/fenestal`.

## 2.3 Never in a copy

- **Apple's macOS SDK**, which the macOS trees are compiled against, is
  copied from a Mac by `tools/macos_sdk.c` into
  `~/.local/state/fenestal/` and is never packed or redistributed.

Neither source archive (`build/fenestal.zip`, `fenestal-commented.zip`)
contains anything from Part 2: both are made from this repository's files
alone.

## 2.4 The packages' runtimes: their licences

The AppImages and AppBundles of 2.2 carry these runtimes, and their
licences ask that a binary copy reproduce them; this file travels inside
every package for that reason. The parts each runtime itself carries --
musl libc, libfuse, squashfuse, zstd and zlib in AppImage's, squashfuse
and Go's libraries in pelf's -- are named in 2.2 and in the runtimes' own
licence files, at the addresses those give; the Go modules pelf's
runtimes link are reproduced at the end.

### AppImage's type2-runtime, release 20251108 (`LICENSE`)

```
MIT License

Copyright (c) 2004-23 probonopd

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

The AppImage runtime executable contains statically linked code from
the following third party libraries, which are licensed under
the following terms:

* musl libc, licensed under the terms of
  https://git.musl-libc.org/cgit/musl/tree/COPYRIGHT
* libfuse, licensed under the terms of
  https://github.com/libfuse/libfuse/blob/master/LGPL2.txt
* squashfuse, licensed under the terms of
  https://github.com/vasi/squashfuse/blob/master/LICENSE
* libzstd, licensed under the terms of
  https://github.com/facebook/zstd/blob/dev/LICENSE
* zlib, licensed under the terms of
  https://zlib.net/zlib_license.html
```

### pelf, release 196 (`LICENSE`)

```
BSD 3-Clause License

Copyright (c) 2024, xplshn

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### squashfuse 0.6.1, carried by pelf's runtime (`LICENSE`)

```
The squashfuse distribution as a whole is copyright Dave
Vasilevsky and is subject to the copyright notice reproduced at
the bottom of this file.

The file squashfs_fs.h is copyright Phillip Lougher and, with his permission,
subject to the same license.


Copyright (c) 2012 Dave Vasilevsky <dave@vasilevsky.ca>
                   Phillip Lougher <phillip@squashfs.org.uk>
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR(S) ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR(S) BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### The Go modules linked into pelf's runtimes

Both pelf runtimes, the Linux ones release 196 carries and the FreeBSD one
`tools/linuxpack.c` builds from the same source and `go.sum`, link these
beside Go's own libraries (whose licence is golang.org/x/sys's, word for
word, below): the Linux ones without `klauspost/compress` and with
`github.com/liamg/memit` v0.0.3, which its repository puts under the
Unlicense. `pgregory.net/rand` is under the Mozilla Public License 2.0
(`https://mozilla.org/MPL/2.0/`); its source, unmodified, is the module
`pgregory.net/rand` at v1.0.2, as Go's module proxy serves it, and the
parts of it taken from Go are under the licence after its name below. Of
`klauspost/compress`, the runtime links `zstd` and what it uses, which its
first part covers; the parts under the Apache licence and Snappy's are not
linked.

### golang.org/x/sys v0.38.0 (`LICENSE`)

```
Copyright 2009 The Go Authors.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.
   * Neither the name of Google LLC nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### github.com/klauspost/compress v1.18.1, its first part (`LICENSE`)

```
Copyright (c) 2012 The Go Authors. All rights reserved.
Copyright (c) 2019 Klaus Post. All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.
   * Neither the name of Google Inc. nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### github.com/emmansun/base64 v0.7.0 (`LICENSE`)

```
BSD 3-Clause License

Copyright (c) 2023, Sun Yimin

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### github.com/joho/godotenv v1.5.1 (`LICENCE`)

```
Copyright (c) 2013 John Barton

MIT License

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

```

### github.com/pkg/xattr v0.4.12 (`LICENSE`)

```
Copyright (c) 2012 Dave Cheney. All rights reserved.
Copyright (c) 2014 Kuba Podgórski. All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### github.com/shamaton/msgpack/v2 v2.4.0 (`LICENSE`)

```
MIT License

Copyright (c) 2025 Masayuki Shamoto

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### github.com/shirou/gopsutil/v4 v4.25.4 (`LICENSE`)

```
gopsutil is distributed under BSD license reproduced below.

Copyright (c) 2014, WAKAYAMA Shirou
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

 * Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.
 * Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
 * Neither the name of the gopsutil authors nor the names of its contributors
   may be used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.


-------
internal/common/binary.go in the gopsutil is copied and modified from golang/encoding/binary.go.



Copyright (c) 2009 The Go Authors. All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.
   * Neither the name of Google Inc. nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### pgregory.net/rand v1.0.2, its parts from Go (`LICENSE-go`)

```
Copyright (c) 2009 The Go Authors. All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.
   * Neither the name of Google Inc. nor the names of its
contributors may be used to endorse or promote products derived from
this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```
