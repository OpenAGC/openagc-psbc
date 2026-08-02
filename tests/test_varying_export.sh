#!/bin/sh
set -eu

psbc=${1:-./psbc}
glslang=${GLSLANG_VALIDATOR:-glslangValidator}
tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/openagc-psbc-test.XXXXXX")
trap 'rm -rf "$tmpdir"' EXIT HUP INT TERM

command -v "$glslang" >/dev/null 2>&1 || {
    echo "glslangValidator is required for make test" >&2
    exit 1
}

record_has_bit() {
    file=$1
    register=$2
    mask=$3
    od -An -v -t u4 "$file" | awk -v register="$register" -v mask="$mask" '
        {
            for (i = 1; i <= NF; i++) {
                word = $i + 0
                if (after_register && int(word / mask) % 2 == 1)
                    found = 1
                after_register = (word == register)
            }
        }
        END { exit found ? 0 : 1 }
    '
}

record_has_pair() {
    file=$1
    register=$2
    value=$3
    od -An -v -t u4 "$file" | awk -v register="$register" -v value="$value" '
        {
            for (i = 1; i <= NF; i++) {
                word = $i + 0
                if (after_register && word == value)
                    found = 1
                after_register = (word == register)
            }
        }
        END { exit found ? 0 : 1 }
    '
}

record_has_value() {
    file=$1
    value=$2
    od -An -v -t u4 "$file" | awk -v value="$value" '
        {
            for (i = 1; i <= NF; i++)
                if ($i + 0 == value)
                    found = 1
        }
        END { exit found ? 0 : 1 }
    '
}

"$glslang" -V --target-env vulkan1.2 tests/varying.vert \
    -o "$tmpdir/varying.spv" >/dev/null
"$psbc" -f "$tmpdir/varying.spv" -s vertex \
    -o "$tmpdir/varying_back.sb" --ngg-front "$tmpdir/varying_front.sb" \
    --reflection-header "$tmpdir/varying_reflection.h" \
    --reflection-symbol varying_reflection \
    --wave32 \
    --vertex-attribute 0:0:0:20:r32g32_float \
    --vertex-attribute 1:0:8:20:r32g32b32_float \
    -vv >"$tmpdir/verbose.log" 2>&1

if ! grep -q 'varying_reflection_bytes' "$tmpdir/varying_reflection.h" ||
   ! grep -q 'varying_reflection_bytes_size' "$tmpdir/varying_reflection.h"; then
    echo "compiler did not emit the reflection byte artifact" >&2
    exit 1
fi

"$glslang" -V --target-env vulkan1.2 tests/library_resources.comp \
    -o "$tmpdir/resources.spv" >/dev/null
"$psbc" -f "$tmpdir/resources.spv" -s compute \
    -o "$tmpdir/resources.sb" \
    --reflection-header "$tmpdir/resources_reflection.h" \
    --reflection-symbol resources_reflection \
    --descriptor-binding 1:3:storage-buffer:1 \
    --push-constant-size 4

if ! grep -q 'resources_reflection_bytes' "$tmpdir/resources_reflection.h" ||
   ! grep -q 'resources_reflection_bytes_size' \
       "$tmpdir/resources_reflection.h"; then
    echo "compiler did not emit the resource reflection byte artifact" >&2
    exit 1
fi

if "$psbc" -f "$tmpdir/resources.spv" -s compute \
    -o "$tmpdir/invalid_resources.sb" --push-constant-size 6 \
    >/dev/null 2>&1; then
    echo "compiler accepted a non-word-aligned push-constant size" >&2
    exit 1
fi

if ! grep -Eq 'target=32, enabled_channels=7' "$tmpdir/verbose.log"; then
    echo "missing vec3 parameter export 0 (expected target=32, enabled_channels=7)" >&2
    exit 1
fi

if ! grep -Eq 'Vertex buffer table: user_sgpr=[0-9]+ sh_reg=0x[0-9a-f]+ bindings=0x1' \
    "$tmpdir/verbose.log"; then
    echo "missing binding-0 vertex descriptor-table user SGPR" >&2
    exit 1
fi

if ! grep -Eq 'load_(typed_)?buffer_amd' "$tmpdir/verbose.log"; then
    echo "vertex attributes were not lowered to GFX10 buffer loads" >&2
    exit 1
fi

# VGT_SHADER_STAGES_EN (0x2d5), GS_W32_EN (bit 22).
if ! record_has_bit "$tmpdir/varying_back.sb" 725 4194304; then
    echo "missing VGT_SHADER_STAGES_EN.GS_W32_EN in NGG record" >&2
    exit 1
fi

"$glslang" -V --target-env vulkan1.2 tests/passthrough.geom \
    -o "$tmpdir/passthrough.spv" >/dev/null
"$psbc" -f "$tmpdir/passthrough.spv" -s geometry \
    --pre-vertex "$tmpdir/varying.spv" \
    -o "$tmpdir/geometry_back.sb" --ngg-front "$tmpdir/geometry_front.sb" \
    --wave32 \
    --vertex-attribute 0:0:0:20:r32g32_float \
    --vertex-attribute 1:0:8:20:r32g32b32_float \
    -vv >"$tmpdir/geometry.log" 2>&1

if ! grep -Eq 'NGG executable stages: separate ES-front \+ GS-back' "$tmpdir/geometry.log"; then
    echo "separate VS+GS executables were not assigned to both records" >&2
    exit 1
fi

front_code_offset=$(od -An -j 48 -N 8 -t u8 "$tmpdir/geometry_front.sb")
back_code_offset=$(od -An -j 48 -N 8 -t u8 "$tmpdir/geometry_back.sb")
front_code_size=$(($(wc -c < "$tmpdir/geometry_front.sb") - front_code_offset))
back_code_size=$(($(wc -c < "$tmpdir/geometry_back.sb") - back_code_offset))
if [ "$front_code_size" -le 4 ] || [ "$back_code_size" -le 4 ]; then
    echo "ES-front and GS-back records must both contain real executables" >&2
    exit 1
fi

if ! record_has_pair "$tmpdir/geometry_back.sb" 136 0; then
    echo "API-GS NGG record is missing the PS5-required PGM_LO_GS pair" >&2
    exit 1
fi

if ! grep -Eq 'separate NGG halves: ES-front \+ GS-back' "$tmpdir/geometry.log"; then
    echo "geometry shader was not compiled as separate PS5 NGG halves" >&2
    exit 1
fi
if ! grep -Eq 'Parameter exports: stage=3 count=1' "$tmpdir/geometry.log"; then
    echo "geometry user varying was not assigned a fragment parameter export" >&2
    exit 1
fi

if ! record_has_value "$tmpdir/geometry_back.sb" 1314411600; then
    echo "missing GS-back continuation-PC user SGPR placeholder" >&2
    exit 1
fi

# VGT_GS_MAX_VERT_OUT (0x2ce) must match max_vertices=3.
if ! record_has_pair "$tmpdir/geometry_back.sb" 718 3; then
    echo "missing geometry max_vertices=3 state" >&2
    exit 1
fi

# VGT_GS_INSTANCE_CNT (0x2e4) must select one NGG GS invocation.
if ! record_has_pair "$tmpdir/geometry_back.sb" 740 4; then
    echo "missing geometry invocation-count state" >&2
    exit 1
fi

# VGT_GS_OUT_PRIM_TYPE (0x29b) must select triangle strip (2).
if ! record_has_pair "$tmpdir/geometry_back.sb" 667 2; then
    echo "missing triangle-strip geometry output state" >&2
    exit 1
fi

# GE_USER_VGPR_EN (0x262) remains disabled; ES LDS indexing comes from mbcnt.
if ! record_has_pair "$tmpdir/geometry_back.sb" 610 0; then
    echo "unexpected separate-ES user VGPR enable" >&2
    exit 1
fi

if ! record_has_bit "$tmpdir/geometry_back.sb" 725 4194304; then
    echo "missing Wave32 state in merged VS+GS record" >&2
    exit 1
fi

if ! record_has_bit "$tmpdir/geometry_back.sb" 725 8388608; then
    echo "missing VS Wave32 state in separate VS+GS record" >&2
    exit 1
fi

# VGT_SHADER_STAGES_EN.GS_EN (bit 5) distinguishes API GS from no-GS NGG.
if ! record_has_bit "$tmpdir/geometry_back.sb" 725 32; then
    echo "missing API geometry-stage enable bit" >&2
    exit 1
fi

"$glslang" -V --target-env vulkan1.2 tests/texture.frag \
    -o "$tmpdir/texture.spv" >/dev/null
"$psbc" -f "$tmpdir/texture.spv" -s fragment \
    -o "$tmpdir/texture.sb" -vv >"$tmpdir/texture.log" 2>&1

if ! grep -Eq 'Descriptor set 0: user_sgpr=[0-9]+ sh_reg=0x[0-9a-f]+' \
    "$tmpdir/texture.log"; then
    echo "missing set-0 combined image/sampler descriptor-table user SGPR" >&2
    exit 1
fi

if ! grep -Eq 'tex .*texture_handle.*sampler_handle' "$tmpdir/texture.log"; then
    echo "sampled texture was not lowered to image and sampler handles" >&2
    exit 1
fi

# SPI_PS_IN_CONTROL (0x1b6), PS_W32_EN (bit 15).
if ! record_has_bit "$tmpdir/texture.sb" 438 32768; then
    echo "missing SPI_PS_IN_CONTROL.PS_W32_EN in fragment record" >&2
    exit 1
fi

"$glslang" -V --target-env vulkan1.2 tests/mrt.frag \
    -o "$tmpdir/mrt.spv" >/dev/null
"$psbc" -f "$tmpdir/mrt.spv" -s fragment -o "$tmpdir/mrt.sb" \
    --color-export fp16_abgr --color-export fp16_abgr

# SPI_SHADER_COL_FORMAT (0x1c5) packs FP16_ABGR for MRT0 and MRT1 as 0x44.
if ! record_has_pair "$tmpdir/mrt.sb" 453 68; then
    echo "repeated color exports did not produce an MRT0/MRT1 epilogue" >&2
    exit 1
fi

echo "vertex fetch and varying parameter export: PASS"
echo "texture descriptor binding and image sampling: PASS"
echo "gfx1013 NGG and fragment Wave32 metadata: PASS"
echo "MRT color-export CLI mapping: PASS"
echo "separate gfx1013 VS+GS NGG metadata: PASS"
