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

"$glslang" -V --target-env vulkan1.2 tests/varying.vert \
    -o "$tmpdir/varying.spv" >/dev/null
"$psbc" -f "$tmpdir/varying.spv" -s vertex \
    -o "$tmpdir/varying_back.sb" --ngg-front "$tmpdir/varying_front.sb" \
    --wave32 \
    --vertex-attribute 0:0:0:20:r32g32_float \
    --vertex-attribute 1:0:8:20:r32g32b32_float \
    -vv >"$tmpdir/verbose.log" 2>&1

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

echo "vertex fetch and varying parameter export: PASS"
echo "texture descriptor binding and image sampling: PASS"
echo "gfx1013 NGG and fragment Wave32 metadata: PASS"
