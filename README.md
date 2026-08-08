# openagc-psbc

openagc-psbc is a SPIR-V to PlayStation 5 AGC Shader Binary compiler, built on
Mesa's NIR and ACO compilers.

It takes SPIR-V shaders and compiles them into the PS5 `AgcShaderRecord`
binary format that `sceAgcCreateShader` consumes.

The PS5 GPU is gfx1013 (Oberon, custom GFX10). The compiler targets this GPU
exclusively — no PS4 legacy targets.

## Role in the OpenAGC Runtime

`openagc-psbc` is the shader compiler and reflection producer for OpenAGC. It
must remain the single source of compiler-backed shader ABI facts; OpenAGC,
Vulkan-PS5, samples, and game ports must not independently guess user-SGPR,
descriptor-table, color-export, wave-size, tessellation, or fused-stage state.

The compiler has two outputs with different roles:

- `AgcShaderRecord` and executable bytes are the low-level Sony-compatible
  artifacts consumed by the existing shader loaders and binders.
- `OpenAgcPsbcMetadata` aliases the shared, versioned
  `AgcShaderReflection` application-runtime contract used to
  validate and create native `AgcShader`, `AgcGraphicsPipeline`, and
  `AgcComputePipeline` objects.

The native OpenAGC runtime described in `../OpenAGC/PLAN.md` consumes this
contract for shader and pipeline creation. Ordinary applications should create
OpenAGC shaders and pipelines instead of calling compiler-specific APIs and
manually translating the result into PM4 state. Vulkan-PS5 remains a
standards translation layer: it supplies SPIR-V and Vulkan pipeline context,
then consumes the same versioned OpenAGC reflection contract rather than
defining a second shader ABI.

Every emitted code body starts at a 256-byte record offset, matching
`SPI_SHADER_PGM_LO` address units and the native runtime's GPU-program
alignment requirement.

The CLI's `--reflection-header <path>` option emits the matching serialized
`AgcShaderReflection` as a C byte artifact. Use `--reflection-symbol <ident>`
to select its C name (the default is `openagc_psbc_reflection`). Applications
copy those bytes into the runtime struct; they do not reconstruct compiler
metadata from register records or shader convention. The artifact is
pointer-free and therefore safe to embed alongside its `.sb` shader file.

`OPENAGC_PSBC_ARTIFACT_VERSION` is the compatibility key for a serialized
compiler output, distinct from the call-level PSBC API version. Consumers that
persist generated shader bytes must record it with the OpenAGC reflection and
runtime identity, and the compiler must bump it whenever a code-generation or
serialized-artifact change makes an older output unsafe to replay.
Version 2 invalidates artifacts produced while concurrent runtime compilation
was enabled: host tests did not qualify Mesa/ACO's shared compiler state for
Prospero, and restoring serialized compilation cannot make already-persisted
version-1 output trustworthy.

For shader resources, pass the declared pipeline layout to the file compiler:
`--descriptor-binding SET:BIND:TYPE:COUNT` (where `TYPE` is one of
`sampler`, `combined-image-sampler`, `sampled-image`, `storage-image`,
`uniform-texel-buffer`, `storage-texel-buffer`, `uniform-buffer`,
`storage-buffer`, or `input-attachment`) and
`--push-constant-size BYTES`. The latter accepts a 4-byte multiple up to 256.
Those declared inputs are reflected into the sidecar and must stay consistent
with the SPIR-V interface.

API 18 filters reflection at descriptor-set granularity using the compiler's
actual user-SGPR layout: sets without a direct or indirect stage address are
omitted, while every declared binding in an addressable set is retained. It
also marks fragment binaries compiled with the alpha-to-one epilog so the
native pipeline can reject state/shader mismatches, and omits push-constant
and indirect-descriptor user SGPRs when the reflected interface uses neither.

Compiler API 19 emits OpenAGC reflection API 18 and distinguishes compute
`NumWorkGroups` from the union slot used for vertex-buffer tables in graphics
stages. A requested Wave32 or Wave64 size is now an authoritative pipeline
constraint even when subgroup intrinsics trigger Mesa's wider-wave heuristic.
This is covered by the generic compiler suite and clean host and Prospero
builds. Vulkan-PS5's dynamic-ID `subgroupBroadcast` compute probe compiled as
Wave32 and passed twice through cleanup, execution, readback, teardown, and
relaunch on exact PS5 FW 5.50 with identical ELF bytes.

Compiler API 22 requires each compile request to provide the qualified
`address32_hi` dword used to reconstruct PS5 shader ABI pointers. It emits
OpenAGC reflection API 20 (reflection structure v3), records that high dword
in every artifact, and adds the pipeline
`multiview` contract. Vertex `ViewIndex` is preserved as a typed reflected
user SGPR and exported as the render-target layer; fragment `ViewIndex` is
lowered to that layer's ancillary input. The standalone compiler explicitly
retains the ancillary input through argument compaction, with vertex and
fragment library regressions covering both halves. Vulkan-PS5's view-mask
`0x21` probe rendered red view 0 and blue view 5 twice through cleanup,
readback, teardown, and immediate relaunch on exact FW 5.50 using ELF SHA-256
`00b5361b49d00fdb133ce2e2882618be82cba918df7b83732e268b8a96b01e22`.
The identical-byte FW 11.60 replay is deferred to the final endpoint gate.

OpenAGC validates the recorded `address32_hi` against the device's isolated
command-resource arena before allocating a native shader. An artifact built
for another 4 GiB window, or a legacy reflection artifact that uses an
address32 resource pointer without recording its window, is rejected. Runtime
compilers must query `agcGetDeviceAddress32High` after device creation and pass
that exact value in `OpenAgcPsbcCompileInfo`.

Reflection must describe every compiler-derived requirement needed for safe
pipeline creation, including:

- Stage, entry point, compiler/API version, code hash, and effective wave size.
- Direct and indirect descriptor/resource-table mappings.
- Push-constant ranges and alignment.
- User- and system-SGPR placement, including draw and dispatch builtins.
- Vertex input and interpolation requirements.
- Pixel color exports, component types, write masks, MRT use, and dual-source
  behavior.
- Local size, scratch, LDS, tessellation/offchip, geometry/NGG, fused-stage,
  and adjacent-stage linkage requirements.

OpenAGC pipeline creation must reject reflection/version, descriptor,
attachment/export, blend, sample-count, wave, or stage-linkage mismatches
before emitting commands. In particular, FP/normalized exports are not
interchangeable with UINT/SINT attachments and integer render targets are not
blendable.

Fragment reflection preserves the source output component class before Mesa's
late export lowering rewrites the transport variable. This is required for
shared `32_R`/`32_GR`/`32_ABGR` encodings, whose numeric class cannot be
reconstructed from the SPI format alone; packed UINT16/SINT16 exports remain
authoritative integer contracts. Library tests cover unsigned and signed
source outputs through both packed and shared export encodings. The resulting
Vulkan attachment path passed 36 bit-exact formats twice on PS5 FW 5.500.008.

Compiler/runtime evolution follows these rules:

1. Version public compile inputs and output metadata independently from the
   binary shader-record version.
2. Append fields with explicit size/version negotiation and reserved-zero
   behavior; never silently reinterpret an existing field.
3. Add regression fixtures for both accepted and rejected pipeline contracts.
4. Keep firmware selection, GPU allocation, resource-state tracking, PM4
   emission, queue submission, waits, and presentation outside the compiler.
5. Preserve the CLI and direct library API for tooling, offline compilation,
   diagnostics, and low-level consumers after the native runtime becomes the
   recommended application surface.

Integration work proceeds in this order:

1. Preserve the API version 12 inputs, shader-record bytes, and existing
   Vulkan-PS5/OpenAGC hardware fixtures as the compatibility baseline.
2. API version 14 shares `AgcShaderReflection` with OpenAGC and emits stage,
   entry, version/hash, wave, export, descriptor, push-range, SGPR,
   scratch/LDS, sample, NGG/fused, and stage-linkage facts.
3. Add compiler fixtures for valid and invalid render-target/export,
   integer-blend, descriptor, vertex-input, wave, tessellation, geometry/NGG,
   and fused-stage combinations.
4. The opt-in `OpenAGC` combined-tree integration target consumes compiler
   output to create native graphics and compute pipelines without sample-local
   register knowledge.
5. Migrate Vulkan-PS5 to those native pipeline objects only after the contract
   is stable; preserve direct compiler-library tests as a lower-level oracle.

## Features

- SPIR-V input → NIR → ACO → GCN ISA → PS5 AGC Shader Binary output
- Vertex, Geometry, Hull/Tessellation-Control, Domain/Tessellation-Evaluation,
  Pixel (Fragment), and Compute shaders supported
- Opt-in gfx1013 no-GS NGG lowering with GS-front/GS-back AGC records
- Merged gfx1013 VS+GS NGG compilation for API geometry shaders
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

### Runtime library

`make` now produces `libopenagc_psbc.a` as well as the `psbc` CLI. Current
low-level consumers include `openagc_psbc.h` and call `openagcPsbcCompile`
during pipeline creation. The future native OpenAGC pipeline API will own this
translation for ordinary applications while retaining this direct interface
for tools and expert use.
The API accepts the SPIR-V stage and entry point, Vulkan-style specialization
constants, vertex attributes, descriptor-set bindings, push-constant size,
color-attachment count, and the geometry/tessellation fusion context. It
returns owned AGC shader records plus executable offsets, descriptor-table
mappings, user-SGPR metadata, and the pipeline-specific tessellation layout
inputs needed by OpenAGC. Release output with
`openagcPsbcFreeOutput`.

API version 12 adds `rasterization_samples` and
`pixel_shader_sample_count` pipeline context for 1x/4x gfx1013 pipelines.
Fragment compilation feeds the corresponding RADV/ACO multisample key and
reports the effective pixel-shader iteration count in output metadata. A
shader that uses a sample-qualified input or sample builtin requires one
iteration per rasterization sample even when the requested count is one;
explicit sample shading may request 2 or 4 iterations for a 4x target.
The sample-shading reflection flag describes that effective compiled rate,
including pipeline-forced partial sample shading when the shader does not read
a sample builtin, so consumers can validate the pipeline without rejecting a
valid compiler-selected iteration count.
Invalid or unsupported sample-count combinations fail before compilation.

API version 11 adds `robust_buffer_access` pipeline context. Vertex stages use
RADV's robustness1 per-attribute descriptor lowering, zero the compiler-side
attribute offset so the runtime can place each descriptor at the attribute
base, and report `vertex_descriptors_per_attribute` in output metadata. This
keeps robust vertex bounds tied to each Vulkan attribute instead of widening
them to the complete binding.

API version 8 adds per-attribute vertex/instance input rate and divisor state.
Instance-rate attributes use RADV's gfx1013 vertex-input lowering, including
constant divisors and base-instance addition, so the result does not depend on
a Vulkan-specific descriptor convention. Vertex-rate attributes require a
zero divisor field; instance-rate divisor zero is preserved for consumers that
separately expose and qualify zero-divisor semantics.

API version 7 added independent specialization maps and data for the primary
stage, an optional fused pre-stage, and an optional adjacent tessellation
interface stage. This preserves Vulkan semantics for VS+GS, VS+TCS, and TES+GS
compilation instead of applying one stage's specialization values to multiple
modules. The interface module is lowered and linked with the executable stages
so TCS outputs and TES inputs use the same offchip locations, but it does not
produce another executable or shader record. Supported interface pairs are
TCS+TES, TES+TCS, and TCS+TES+GS.

Version 7 also reports RADV's indirect descriptor-set-table user SGPR for
separately compiled gfx1013 merged stages. Consumers must populate that table
with the low 32-bit GPU address of each bound set and program the reported
register before a draw; treating it as a direct set pointer leaves the merged
shader reading the unmapped `0x2_00000000` base address.

Version 9 reports the draw-index user SGPR alongside the existing base-vertex
and start-instance metadata. Vulkan consumers can therefore program
`gl_DrawID`, `gl_BaseVertex`, and `gl_BaseInstance` for direct and indirect
draws without relying on a fixed shader ABI. Metadata follows RADV's compact
user-data order exactly: base vertex, optional draw index, then optional start
instance. A combined-builtin regression locks this ordering because swapping
the latter two makes DrawID and BaseInstance overwrite one another.

The linker marks the TCS/TES boundary before RADV lowers stage I/O to VRAM.
This selects the compact linked-location mapping in both separately emitted
executables; merely merging late shader metadata is not sufficient because
memory offsets have already been chosen by then. The fused VS/TCS boundary
remains explicitly unlinked because PS5 AGC stores the LS-front and HS-back as
independent executable records and therefore requires RADV's separate-stage
memory ABI. Both halves disable RADV's same-invocation temporary-VGPR shortcut:
the LS front stores every TCS input in LDS and the independently launched HS
back reloads it from LDS. Compilation rejects a separate HS back if any
per-vertex TCS input survives that lowering. TCS metadata also reports the
pipeline-specific hull LDS
requirement in bytes so OpenAGC can encode the allocation while binding the
separate records.

Compute results also report the resolved
`local_size_x/y/z` after SPIR-V specialization so command emitters can program
the gfx1013 thread dimensions without reparsing the module. TCS/TES results
report patch counts, input/output control-point counts, linked VS/TCS output
counts, primitive mode, and tess-factor reads; consumers combine those values
with OpenAGC's typed offchip-layout builder instead of using fixture-specific
packed constants.

The runtime entry point serializes Mesa/ACO compilation by default. Host-only
stress tests did not qualify the complete native Prospero integration, and
concurrent Eden pipeline workers produced deterministic first-present memory
corruption on hardware. `openagcPsbcGetCapabilities()` therefore omits
`OPENAGC_PSBC_CAPABILITY_PARALLEL_COMPILE` in normal builds, while
`openagcPsbcGetCompileTelemetry()` exposes total, active, and peak work for
verification. An experimental build may define
`OPENAGC_PSBC_SERIALIZE_COMPILE=0` only for a separate hardware qualification;
it must not be promoted from host stress results alone.
Input buffers need to remain valid only for the duration of the call, and the
output is initialized on both success and failure.

For PS5 fragment pipelines, `dual_source_blend` preserves the native gfx1013
MRT0/MRT1 export path, maps the source-index-1 output to the second export, uses
full 32-bit ABGR exports for unambiguous component pairing, and sets the Oberon
DB dual-export state. GFX11 paired-lane export swizzling is not used on PS5.
The dual-source reflection flag belongs only to the compiled fragment stage;
pre-raster stages compiled with the same pipeline context must not inherit it.

```c
OpenAgcPsbcPipelineContext pipeline = {
    .color_attachment_count = 1,
    .dual_source_blend = true, /* when MRT0 has a source-index-1 output */
};
OpenAgcPsbcCompileInfo info = {
    .api_version = OPENAGC_PSBC_API_VERSION,
    .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
    .stage = OPENAGC_PSBC_STAGE_FRAGMENT,
    .spirv = words,
    .spirv_size = byte_count,
    .entry_point = "main",
    .pipeline = &pipeline,
    .optimize = true,
};
OpenAgcPsbcOutput output;
OpenAgcPsbcResult result = openagcPsbcCompile(&info, &output);
if (result == OPENAGC_PSBC_SUCCESS) {
    /* Consume output.shader and output.metadata. */
}
openagcPsbcFreeOutput(&output);
```

For a 16-bit unsigned-integer attachment, leave dual-source blending disabled
and set `pipeline.color_export_formats[0]` to
`OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR`.

`make install` installs the archive and public header using `LIBDIR` and
`INCLUDEDIR`. The CLI is only a file/argument adapter over this same API.

### Command line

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

# Compile a gfx1013 API geometry shader as a merged VS+GS NGG program.
# The executable is stored in the ES-front record. Real PS5 gfx1013 also
# requires a valid GS program pair in the back record for API geometry.
openagc-psbc -s geometry -f geometry.spv --pre-vertex vertex.spv \
    -o geometry_back.sb --ngg-front geometry_front.sb --wave32 \
    --vertex-attribute 0:0:0:20:r32g32_float \
    --vertex-attribute 1:0:8:20:r32g32b32_float

# API geometry record generation, deterministic raster readback, and the
# expected physical-display output are hardware-validated on FW 5.50.

# Compile a fragment shader
openagc-psbc -s fragment -f input.spv -o output.sb

# Compile an unsigned-integer fragment export for a 16-bit UINT attachment
openagc-psbc -s fragment -f uint16.spv -o uint16.sb \
    --color-export uint16_abgr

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

Fragment color exports default to `fp16_abgr`. Repeat `--color-export` in
attachment order when the render-target contract requires another encoding;
the number of options establishes the active color-attachment count.
Valid values are `32_r`, `32_gr`, `fp16_abgr`, `uint16_abgr`, `sint16_abgr`,
and `32_abgr`. Custom export selection cannot be combined with dual-source
blending. The explicit UINT16/SINT16 forms disable Mesa's 8-bit integer clamp;
they are not aliases for 8-bit integer attachment exports.

The Wave32 NGG, geometry, and fragment records are hardware-validated by
OpenAGC's `agc_graphics.elf` on a real PS5 gfx1013. Three consecutive FW 5.50
geometry runs produced identical centered FP16 coverage, eight sampled
interpolated colors, a live post-draw marker, and 1,800/1,800 completed flips.
The physical display confirmed a centered colorful triangle on a gray
background.

The six-vertex FW 5.50 amplification fixture is also hardware-validated. It
emits two color-preserving half-scale triangles with deterministic 127,488-pixel
FP16 coverage, eight sampled colors, a live marker, and 1,800/1,800 flips.

Extended FW 5.50 compiler coverage is hardware-validated for a line-list GS
input and `layout(triangles, invocations=2)`. The line fixture reconstructs one
full triangle from two input vertices; the invocation fixture emits two
half-scale copies with deterministic 127,488-pixel FP16 coverage. Both preserve
interpolated color and complete 1,800/1,800 display flips.

## Building

You need:
- A C11 compiler with GNU extensions (clang/gcc)
- A C++17 compiler (clang++/g++)
- GNU Make
- Python 3 with py3-mako and py3-yaml packages
- [openagc](../openagc) headers (for the AGC shader record format types)
- Mesa 26.2.0 sources vendored directly in `src/`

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

For a Prospero archive, use the payload SDK build file:

```sh
make -f Makefile.prospero
```

`OPENAGC_INCLUDE` and `VULKAN_INCLUDE` can point to installed OpenAGC and
Vulkan-Headers include directories when sibling source checkouts are not
present.

The payload SDK is expected to provide libc++ headers at
`target/include/c++/v1`. If an SDK installation keeps compatible target headers
elsewhere, set `PROSPERO_LIBCXX_INCLUDE=/path/to/c++/v1`. The output is
`libopenagc_psbc.prospero.a`.

The companion `pacbrew-repo` provides these target headers and runtime archives
through its `ps5-payload-libcxx` recipe (`libcxx/PKGBUILD`), which builds
libunwind, libc++abi, and libc++ into the payload SDK target prefix. A source
checkout of that repository is a package recipe; run its documented pacbrew
build/install flow so the files are present in the SDK before linking a final
PS5 application.

The Prospero archive is self-contained for Mesa utility support: it includes
CPU capability/thread-affinity support, the PS5 pthread-backed futex
implementation, and a thread-safe `tmpfile`-backed Mesa memstream replacement.
BLAKE3 uses its portable
backend on Prospero so the archive does not leave optional SSE/AVX translation
units unresolved. These facilities stay private to the compiler archive and do
not change the public runtime API.

The Prospero archive rule recreates the library before adding objects. This is
intentional: removing a translation unit from the source list must also remove
its old member from an existing archive.

## Testing

The regression tests require `glslangValidator`. They directly exercise the
public library for VS/PS/CS compilation, specialization constants, descriptor
and push-constant metadata, robust per-attribute vertex lowering, independent
fused pre-stage specialization, output ownership, and concurrent calls. The
retained CLI suite also verifies that a standalone
gfx1013 NGG vertex compile lowers an interleaved position/color binding to
GFX10 buffer loads, exposes the descriptor-table user SGPR, assigns parameter
export 0, preserves all three channels of a `vec3` varying, and emits Wave32
state for both NGG and fragment stages. It also compiles a pass-through API
geometry shader as a merged VS+GS NGG program and checks its maximum-vertex,
output-primitive, Wave32 state, ES-front executable placement, and the
PS5-required GS program pair. The geometry regression also carries a user
varying through GS to FS and verifies that the GS-back record owns fragment
parameter export 0; this prevents position-only geometry coverage from hiding
a missing varying export:

```sh
make test
```

This covers the RADV link-metadata path required for interpolated VS-to-PS
values; omitting it previously produced a constant-white triangle on hardware.
The API geometry regression validates compiler metadata and record layout,
including unit hardware ESGS offsets, the separate 21-dword shader stride,
and the required gfx1013 GFX10 `GE_CNTL` adjustment.
The retained compiler regression suite passes with the FW 5.50 pass-through
geometry fixes. Geometry shaders now use the same deterministic pre-raster
parameter-export assignment as vertex and tessellation-evaluation shaders.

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

The Mesa compiler sources and required generated stubs are tracked in this
repository. Source archives therefore build without sibling repositories,
symlinks, submodules, or moving external compiler checkouts.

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
- **Geometry shaders**: merged VS+GS NGG records implemented
  - Pass-through `triangles` to `triangle_strip` compiler fixture
  - Deterministic FW 5.50 readback and sustained execution validated
  - Physical-display output validated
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
7. **API-GS stage selection**: merged VS+GS records program
   `VGT_SHADER_STAGES_EN.GS_EN` in addition to the no-GS NGG stage bits and
   derive `VGT_GS_INSTANCE_CNT` from RADV's NGG metadata
8. **gfx1013 resource model**: the standalone `ac_compiler_info` matches
   Mesa's GFX10 allocation model (20 waves/SIMD, fixed 108 SGPRs, 512
   physical Wave64 VGPRs, and 4-VGPR allocation granularity)
9. **Merged-stage descriptor ABI**: shader records and metadata use the
   declared RADV argument locations, and metadata distinguishes the indirect
   descriptor-set pointer required by separately compiled LS+HS and ES+GS
   programs from ordinary direct descriptor-set pointers
