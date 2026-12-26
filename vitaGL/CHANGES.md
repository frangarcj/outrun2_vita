# Changes to vitaGL

This is [vitaGL](https://github.com/Rinnegatamante/vitaGL) by Rinnegatamante, at commit
`c707ff00d9a372f0ba7056b4a4b723f5a00ba880` (2026-10-03), modified by frangarcj between 2026-07-08 and
2026-12-26. The licence is the original one: LGPL 3.0 or later (`COPYING.LESSER`, `COPYING`). The `samples`
folder is left out. To see every change, compare `source/` with that commit.

`OutRun2-Vita.vpk` links this code. `port/build.sh` has the options it is built with.

## Made for OutRun 2006 (October to December 2026)

- Compressed mip levels smaller than a 4x4 block are uploaded as whole blocks.
- `glTexImage2D` accepts the program's own uncompressed mip levels, instead of only generated ones.
- `glFinish` waits again when more is drawn into a scene that was already finished.
- Vertex layouts are cached by program, vertex array and draw type, and GXM state that has not changed is not set again.
- The temporary copy of a compressed level is aligned to 16 bytes. Without this, some BC3 textures were empty on the console.
- If the GPU refuses to copy a compressed level, the CPU does it. `vgl_refused_transfers` counts those cases.
- `vgl_realloc` keeps 16 bytes of alignment for textures that did not fit in the graphics memory pools. Without this, the GPU
  refused some of them and long races stopped.
- The folders of the shader cache are created when they are needed, not all 512 at the first start.
- While `vglSetShaderAssociationPath` is set, shaders are compiled instead of read from the caches (by shoui520).

## Made earlier, for other ports

- `VGL_EXT_multidraw`: `vglMultiDrawElementsUniform4fv` and its variants.
- `vglInPlaceTexSubImage`, and a smaller copy in `glTexSubImage2D`.
- `glColorPointer` accepts `GL_FIXED`.
- `vglGetCircularPoolPeak`.
- Scratch memory for dynamic and stream buffers is optional.
- Attaching the same renderbuffer again does nothing.
- Counters for debugging, and `glColorTable`'s global is now called `vgl_color_table`.
