---
name: shader-sync
description: Verify a push-constant, vertex-instance, or UBO struct still agrees across the GLSL shader, the C struct in src/core/app.h, and the _Static_assert that pins its layout. Use after editing any of those three, or when a size/offset assert fires.
---

Three things describe every GPU-visible struct in this project, and all three
have to move together:

1. the GLSL declaration in `shaders/*` — or `testbed/shaders/*` for the
   testbed's own scene and `demos/*/shaders/*` for a demo's (push constant
   block, `layout(location=)` instance inputs, or UBO block),
2. the C struct in `src/core/app.h`, `src/core/pixels.h`,
   `src/renderer/vulkan/vk_internal.h` or another renderer's `overlay.c` or
   `overlay.m` — or in `testbed/` or the demo for a scene's,
3. the `_Static_assert` under it pinning `sizeof` and the `offsetof`s.

The assert exists because a silent mismatch does not crash — it draws garbage,
or draws correctly on the machine it was written on. Never "fix" a firing assert
by editing its expected number to match the new `sizeof`; that removes the only
check there is. Change the number only once you have confirmed the shader agrees.

## What to check

Work from `src/core/app.h` for the instance structs and the push blocks of TAAU
and the supersample resolve, which every renderer binds, `src/core/pixels.h` for
the pixel scene's, and `src/renderer/vulkan/vk_internal.h` for the other
push-constant structs — grep `_Static_assert` in the three for the full list —
and `testbed/scene_vulkan.c` for the scene's, which live with the program that
owns them. `src/renderer/d3d12/overlay.c` and `src/renderer/metal/overlay.m`
declare the three overlay blocks again, as `D3d*Push` and `Mt*Push`, with
asserts of their own. The pinned structs and their shaders are:

| C struct | Shader | Pinned |
|---|---|---|
| `ScenePush` (in each `testbed/scene_*`: Vulkan, D3D12, Metal) | `testbed/shaders/scene.vert`, `scene.frag`, `star.vert` | `sizeof == 80`, `jitter` at 8, `canvas` at 16, `origin` at 24, `tint` at 32, `time` at 48, `time_bias` at 52, `srgb` at 56, `content` at 60, `colour` at 64 |
| `CubePush` (in each `demos/<name>/<name>.h` with a cube) | that demo's `shaders/cube.vert`, and `cube.frag` where it reads the block | `sizeof == 84`, `light` at 64, `srgb` at 80; 96 in MSL, whose struct is padded to 16, and in `texture2` and `motion2`, whose C struct pads it for Direct3D 12's root constants |
| `OverlayPush` (`D3dOverlayPush`, `MtOverlayPush`) | `shaders/rect.vert`, `shape.vert` | `sizeof == 8` |
| `TextPush` (`D3dTextPush`, `MtTextPush`) | `shaders/text.vert`, `text.frag` | `sizeof == 16`, `srgb` at 8, `texel_u` at 12 |
| `ImagePush` (`D3dImagePush`, `MtImagePush`) | `shaders/image.vert` | `sizeof == 32`, `screen` at 16, `scale` at 24; Direct3D 12's is `PUSH_WORDS` words |
| `TaauPush` | `shaders/taau.frag` | `sizeof == 32`, `texel` at 16 |
| `SsaaPush` | `shaders/ssaa.frag` | `sizeof == 16` |
| `PixPush` | `shaders/pixels.frag` | `sizeof == 48`, `sdr_scale` at 32 |
| `RectInstance` | `shaders/rect.vert` | `sizeof == 32`, `color` at 16 |
| `ShapeInstance` | `shaders/shape.vert` | `sizeof == 80`, `p2` at 16, `color` at 32, `color2` at 48, `shape_kind` at 64 |
| `GlyphInstance` | `shaders/text.vert` | `sizeof == 48`, `uv` at 16, `color` at 32 |
| `FnlDrawState` | — | `sizeof == 416`; not a GPU struct, but pinned for the same reason |

`FnlDrawState` is the one that is not about the GPU at all. It is compared field
by field in `fnl_draw_state_eq()` rather than with `memcmp`, because its padding
is never written — so the assert is a tripwire: adding a field changes the size,
fails the build, and forces the comparison to be updated with it. A field added
to `FnlDrawState` and forgotten in `fnl_draw_state_eq()` is a frame that never
re-records when that field changes. It carries the prefix because `<windows.h>`
declares a `DrawState` of its own.

For each struct the user touched:

- **Field order and type match** the shader block, member for member.
- **std140 / std430 alignment holds** if it is a UBO: `vec3` aligns to 16, an
  array's stride is rounded up, and a `float` after a `vec3` slots into the pad
  rather than starting a new one. A C struct that "looks the same" is the usual
  way this breaks.
- **Vertex instance attributes**: every `layout(location = N)` in the `.vert` has
  a matching `VkVertexInputAttributeDescription` with the right `format` and
  `offset`, and the binding's `stride` equals the C `sizeof`.
- **Push constant ranges**: the `VkPushConstantRange` size and `stageFlags`
  cover the block as the shader declares it, in every pipeline that uses it.
- **The assert's numbers** reflect the new layout, and the message still names
  the right shader.
- **The translations still hold** (DESIGN *One shader source*): a library
  push block is still named `Push`, and every stage of one program that
  declares it declares it whole.

Also check whether the struct is declared or written in more than one place. A
push block used by two stages is declared whole in each of them, and a struct
the testbed owns is asserted in the testbed rather than in `src/core/app.h` —
`ScenePush` in `testbed/scene_vulkan.c`, `scene_d3d12.c` and
`scene_metal.m` against `testbed/shaders/scene.frag` is the standing case.
Every declaration of one block has to move together.

Report what agrees and what does not. Do not build to check unless asked;
`_Static_assert` is a compile-time check the user will hit on their next build.
