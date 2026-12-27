# tyrquake shaders

The build sees only the headers under `generated/`; the GLSL under `src/` and
the tools that make the one of the other are for whoever changes a shader.
Checking out the repository and running `make` takes a C toolchain and nothing
else, so the bytecode is committed with its source.

Two renderers have shaders here:

- `hw_*`: the hardware rasteriser (`common/hw_render.c`), on all of its
  devices;
- `cs_*`: the compute renderer (`common/hw_compute.c`), on Vulkan and
  Direct3D 12.

## Vulkan, Direct3D 11 and 12

They are compiled by **rslc**, the shader compiler in RetroArch's
`libretro-common/gfx/shaders`, straight from the GLSL to SPIR-V
(`generated/spv`), Direct3D 11 bytecode (`generated/dxbc`) and DXIL
(`generated/dxil`).  No glslang, no SPIRV-Cross and no HLSL are involved, and
nothing is compiled when the core runs.  Regenerate with:

```
RSLC_DIR=/path/to/RetroArch/libretro-common sh tools/shaders_regen.sh
```

and commit the headers together with the source.  What comes out is the same
to the byte where the source and rslc are.

## OpenGL and Direct3D 9

The OpenGL device carries its GLSL and ARB assembly as text
(`common/hw_gl.c`).

Direct3D 9's bytecode (`generated/d3d9`) is made of the same GLSL by
`tools/gen_d3d9.py`: glslang to SPIR-V, spirv-cross to HLSL in a temporary
directory, and fxc of the Windows SDK to shader model 3 and to shader model
2.  Both are in one header, and the device takes one set by what it can do.
Regenerate with `FXC` naming fxc, or a script that starts it under Wine:

```
FXC=/path/to/fxc sh tools/shaders_regen.sh
```

`python3 tools/gen_d3d9.py --check` needs no tools and fails where a header
is not of the source in the tree.
