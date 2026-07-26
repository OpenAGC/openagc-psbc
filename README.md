# openagc-psbc

openagc-psbc is a SPIR-V to PlayStation 5 AGC Shader Binary compiler, built on
Mesa's NIR and ACO compilers.

It takes SPIR-V shaders and compiles them into the PS5 `AgcShaderRecord`
binary format that `sceAgcCreateShader` consumes.

The PS5 GPU is gfx1013 (Oberon, custom GFX10). The compiler targets this GPU
exclusively — no PS4 legacy targets.

## Features

- SPIR-V input → NIR → ACO → GCN ISA → PS5 AGC Shader Binary output
- Vertex, Pixel (Fragment), and Compute shaders supported
- Opt-in gfx1013 no-GS NGG lowering with GS-front/GS-back AGC records
- Target: PS5 (gfx1013/Oberon, `GFX10` + `CHIP_GFX1013`)
- Wave32 for PS/CS, Wave64 for VS/GS
- Built on Mesa 26.2.0 (NIR + ACO compiler infrastructure)
- Uses `radv_shader_nir_to_asm()` for the full ACO compile pipeline
- Uses openagc headers for the AGC shader record format

## Output Format

The compiler produces a binary file with the following layout:

```
[0x00] AgcShaderRecord header (0x60 bytes)
       - magic, version, file offsets to sub-sections
       - shader_type, num_sh_registers, num_input/output_semantics
[0x60] SH register block (num_sh_regs × 8 bytes)
       - {offset, value} pairs for SPI_SHADER_PGM_LO/HI, RSRC1/2/3
       - PGM_LO/HI values are patched by sceAgcCreateShader at load time
[...]  CX register block (num_cx_regs × 8 bytes)
       - {offset, value} pairs using named GFX10/OpenAGC register offsets
[...]  AgcShaderSpecials (NGG records)
       - GE_CNTL, VGT_SHADER_STAGES_EN, VGT_GS_OUT_PRIM_TYPE,
         GE_USER_VGPR_EN
[...]  Input semantics array
[...]  Output semantics array
[...]  Code body (raw GCN ISA machine code, 4-byte aligned)
```

## Usage

```sh
# Compile a legacy vertex shader
openagc-psbc -s vertex -f input.spv -o output.sb

# Compile a gfx1013 no-GS NGG vertex shader.
# -o receives the GS-back state/resource record; --ngg-front receives
# the executable front record fused into SPI_SHADER_PGM_LO_ES.
openagc-psbc -s vertex -f input.spv \
    -o output_ngg_back.sb --ngg-front output_ngg_front.sb \
    --wave32 \
    --vertex-attribute 0:0:0:20:r32g32_float \
    --vertex-attribute 1:0:8:20:r32g32b32_float

# Compile a fragment shader
openagc-psbc -s fragment -f input.spv -o output.sb

# Compile a compute shader
openagc-psbc -s compute -f input.spv -o output.sb

# Disable optimisations
openagc-psbc -s vertex -f input.spv -o output.sb -Od

# Verbose output (dumps NIR at each stage)
openagc-psbc -s vertex -f input.spv -o output.sb -vv
```

`--wave32` selects 32-lane waves for geometry/NGG compilation and records
`VGT_SHADER_STAGES_EN.GS_W32_EN`. Fragment and compute shaders use Wave32 by
default on gfx1013 and emit their corresponding hardware state. Geometry/NGG
remains Wave64 unless `--wave32` is requested.

The Wave32 NGG and fragment records are hardware-validated by OpenAGC's
`agc_graphics.elf` on a real PS5 gfx1013. Two consecutive FW 5.50 runs
confirmed the record bits, final PM4 state, post-draw marker, and FP16 target
readback.

## Building

You need:
- A C11 compiler with GNU extensions (clang/gcc)
- A C++17 compiler (clang++/g++)
- GNU Make
- Python 3 with py3-mako and py3-yaml packages
- [openagc](../openagc) headers (for the AGC shader record format types)
- Mesa 26.2.0 sources (vendored in `src/`, symlinked from opengnm-psbc)

### Build steps

```sh
# 1. Generate Mesa headers and source files (requires Python 3 + py3-mako + py3-yaml)
python3 src/compiler/nir/nir_builder_opcodes_h.py
python3 src/compiler/nir/nir_opcodes_h.py
python3 src/compiler/spirv/spirv_info.py
python3 src/amd/common/gfx10_format_table.py \
    src/util/format/u_format.yaml \
    src/amd/registers/gfx10-rsrc.json \
    src/amd/registers/gfx11-rsrc.json > src/amd/common/gfx10_format_table.c
python3 src/util/format_srgb.py > src/util/format_srgb.c

# 2. Configure (edit config.mak if needed — defaults target macOS/arm64)
cp config.mak.example config.mak  # if no config.mak exists

# 3. Build
make
```

## Testing

The regression test requires `glslangValidator` and verifies that a standalone
gfx1013 NGG vertex compile lowers an interleaved position/color binding to
GFX10 buffer loads, exposes the descriptor-table user SGPR, assigns parameter
export 0, preserves all three channels of a `vec3` varying, and emits Wave32
state for both NGG and fragment stages:

```sh
make test
```

This covers the RADV link-metadata path required for interpolated VS-to-PS
values; omitting it previously produced a constant-white triangle on hardware.

### Build notes

- The build uses stub headers for Vulkan runtime generated headers
  (`vk_dispatch_table.h`, `vk_instance.h`, `vk_log.h`, `vk_enum_defines.h`)
  that are not present in the Mesa source tree. These are minimal empty
  stubs to satisfy include dependencies.
- `psbc_stubs.c` provides minimal implementations for functions from
  Mesa source files that were excluded from the build due to complex
  Vulkan runtime dependencies (e.g., `vk_format_to_pipe_format`,
  `vk_spirv_version`).
- The `implemented_capabilities` symbol in `spirv_to_nir.c` was changed
  from `static` to `extern` so the standalone compiler can enable all
  supported SPIR-V capabilities.
- Platform defines required: `-D_DARWIN_C_SOURCE`, `-DHAVE_STRUCT_TIMESPEC=1`,
  `-DHAVE_PTHREAD=1`, `-DPACKAGE_VERSION="26.2.0"`

## Dependencies

- **Mesa 26.2.0** — NIR, SPIRV-to-NIR, ACO, radv shader info (vendored in `src/`)
- **openagc** — AGC shader record format types (`AgcShaderRecord`, `agc_re.h`, etc.)

## Relationship to opengnm-psbc

This project shares the Mesa 26.2.0 vendored sources with opengnm-psbc
(via symlink). The compilation pipeline (SPIRV→NIR→ACO→GCN ISA) is identical.
The difference is the output packaging:

- **opengnm-psbc** outputs PS4 GNM shader binary format (`GnmShaderFileHeader`,
  `GnmVsShader`, `GnmPsShader`, CRC32 validation)
- **openagc-psbc** outputs PS5 AGC shader binary format (`AgcShaderRecord`,
  SH/CX register blocks, no CRC32)

## License

Most of this project's code is from Mesa, licensed under the MIT license.
The rest is also licensed under the MIT license, see [COPYING](COPYING).

## Current Status

The compiler builds and runs successfully on macOS (arm64). Tested with:

- **Vertex shaders**: compile to valid AGC shader binary ✓
  - Legacy single-record output remains available
  - gfx1013 no-GS NGG lowering emits fusion-compatible GS-front/GS-back records
  - Triangle NGG path is hardware-validated on PS5 with 1,036,800 magenta pixels
- **Fragment shaders**: compile to valid AGC shader binary ✓
  - Simple (color passthrough): 284 bytes
- **Compute shaders**: compile to valid AGC shader binary ✓
  - SSBO only: 224 bytes
  - UBO + SSBO: 284 bytes
  - Textures/samplers: crashes in SPIR-V parser (known limitation)

### Key runtime fixes applied

1. **SPIR-V capabilities**: `compiler_info.spirv_caps` is set to
   `implemented_capabilities` (made non-static) to enable all supported
   SPIR-V capabilities
2. **ACO chip family**: `compiler_info.debug.family` is set to
   `CHIP_GFX1013` (ACO reads from `debug.family`, not `key.family`)
3. **`radv_get_rt_shader_entrypoint`**: real implementation replaces
   NULL-returning stub (NULL caused `set_search` assertion in
   `nir_shader_gather_info`)
4. **`nir_lower_vars_to_ssa` after `radv_nir_lower_io`**: function_temp
   derefs created by `nir_lower_array_deref_of_vec` are lowered to SSA
   before ACO instruction selection
5. **Compute pipeline type**: uses `RADV_PIPELINE_COMPUTE` instead of
   hardcoded `RADV_PIPELINE_GRAPHICS` for compute shaders
6. **Descriptor layout from NIR**: `build_shader_layout_from_nir()` scans
   `vulkan_resource_index` intrinsics to build minimal
   `radv_descriptor_set_layout` entries in `stage.layout`, enabling
   SSBO/UBO descriptor lowering for all shader stages
