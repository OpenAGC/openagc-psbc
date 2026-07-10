# openagc-psbc

openagc-psbc is a SPIR-V to PlayStation 5 AGC Shader Binary compiler, built on
Mesa's NIR and ACO compilers.

It takes SPIR-V shaders and compiles them into the PS5 `AgcShaderRecord`
binary format that `sceAgcCreateShader` consumes.

The PS5 GPU is RDNA2 (GFX10.3, Navi21). The compiler targets this GPU
exclusively — no PS4 legacy targets.

## Features

- SPIR-V input → NIR → ACO → GCN ISA → PS5 AGC Shader Binary output
- Vertex, Pixel (Fragment), and Compute shaders supported
- Target: PS5 (GFX10.3/RDNA2, `CHIP_NAVI21`)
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
       - {offset, value} pairs for SPI_PS_INPUT_ENA/ADDR, DB_SHADER_CONTROL, etc.
[...]  Input semantics array
[...]  Output semantics array
[...]  Code body (raw GCN ISA machine code, 4-byte aligned)
```

## Usage

```sh
# Compile a vertex shader
openagc-psbc -s vertex -f input.spv -o output.sb

# Compile a fragment shader
openagc-psbc -s fragment -f input.spv -o output.sb

# Compile a compute shader
openagc-psbc -s compute -f input.spv -o output.sb

# Disable optimisations
openagc-psbc -s vertex -f input.spv -o output.sb -Od

# Verbose output (dumps NIR at each stage)
openagc-psbc -s vertex -f input.spv -o output.sb -vv
```

## Building

You need:
- A C11 compiler with GNU extensions
- A C++17 compiler
- GNU Make
- Python 3 with py3-mako package
- [openagc](../openagc) headers (for the AGC shader record format types)
- Mesa 26.2.0 sources (vendored in `src/`, symlinked from opengnm-psbc)

```sh
make
make install DESTDIR=/usr/local
```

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
