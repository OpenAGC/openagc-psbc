#!/bin/sh
set -eu

PSBC=${1:-./psbc}
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
TMPDIR_ROOT=${TMPDIR:-/tmp}
WORK=$(mktemp -d "$TMPDIR_ROOT/openagc-psbc-ngg.XXXXXX")
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

glslangValidator -V --target-env vulkan1.2 \
	"$ROOT/tests/varying.vert" -o "$WORK/varying.spv" >/dev/null
glslangValidator -V --target-env vulkan1.2 \
	"$ROOT/tests/passthrough.geom" -o "$WORK/passthrough.spv" >/dev/null

if ! "$PSBC" -f "$WORK/passthrough.spv" -s geometry \
	--pre-vertex "$WORK/varying.spv" --wave32 \
	-o "$WORK/ngg_back.sb" --ngg-front "$WORK/ngg_front.sb" \
	--vertex-attribute 0:0:0:20:r32g32_float \
	--vertex-attribute 1:0:8:20:r32g32b32_float -vv \
	>"$WORK/ngg_compile.log" 2>&1; then
	cat "$WORK/ngg_compile.log" >&2
	exit 1
fi

# AgcShaderRecord.specials is a file offset stored at header byte 0x28.
# vgt_gs_out_prim_type follows the two reserved entries at Specials+0x10.
specials_offset=$(od -An -tu4 -j 40 -N 4 "$WORK/ngg_back.sb" | tr -d ' ')
if [ -z "$specials_offset" ] || [ "$specials_offset" -eq 0 ]; then
	echo "NGG record has no specials block" >&2
	exit 1
fi

out_prim_offset=$((specials_offset + 36))
out_prim=$(od -An -tu4 -j "$out_prim_offset" -N 4 \
	"$WORK/ngg_back.sb" | tr -d ' ')
if [ "$out_prim" -ne 2 ]; then
	echo "NGG triangle-strip output primitive is $out_prim, expected 2" >&2
	exit 1
fi

# gfx1013 is GFX10, so non-tessellation NGG must apply Mesa's five-vertex
# GE_CNTL workaround. The fixture computes max_gsprims=85 and
# hw_max_esverts=128, producing GE_CNTL=0x0000f655.
ge_cntl=$(od -An -tu4 -j $((specials_offset + 4)) -N 4 \
	"$WORK/ngg_back.sb" | tr -d ' ')
if [ "$ge_cntl" -ne 63061 ]; then
	echo "NGG GE_CNTL is $ge_cntl, expected 63061 (0x0000f655)" >&2
	exit 1
fi

# The GS-back program must execute in WGP mode on gfx1013.  SH register
# entries occupy [sh_registers, cx_registers), eight bytes per entry.
sh_offset=$(od -An -tu4 -j 32 -N 4 "$WORK/ngg_back.sb" | tr -d ' ')
cx_offset=$(od -An -tu4 -j 24 -N 4 "$WORK/ngg_back.sb" | tr -d ' ')
rsrc1=
entry_offset=$sh_offset
while [ "$entry_offset" -lt "$cx_offset" ]; do
	reg=$(od -An -tu4 -j "$entry_offset" -N 4 \
		"$WORK/ngg_back.sb" | tr -d ' ')
	if [ "$reg" -eq 138 ]; then
		rsrc1=$(od -An -tu4 -j $((entry_offset + 4)) -N 4 \
			"$WORK/ngg_back.sb" | tr -d ' ')
		break
	fi
	entry_offset=$((entry_offset + 8))
done
if [ -z "$rsrc1" ] || [ $((rsrc1 & 0x08000000)) -eq 0 ]; then
	echo "NGG GS-back RSRC1 is missing gfx1013 WGP_MODE" >&2
	exit 1
fi

# Separate GFX9+ GS programs receive ordinal packed offsets from hardware and
# multiply them by the real ESGS stride in the shader. Keep the context
# register at unit stride while passing 21 dwords through GS user SGPR 14.
hw_esgs_stride=
entry_offset=$cx_offset
while [ "$entry_offset" -lt "$specials_offset" ]; do
	reg=$(od -An -tu4 -j "$entry_offset" -N 4 \
		"$WORK/ngg_back.sb" | tr -d ' ')
	if [ "$reg" -eq 683 ]; then
		hw_esgs_stride=$(od -An -tu4 -j $((entry_offset + 4)) -N 4 \
			"$WORK/ngg_back.sb" | tr -d ' ')
		break
	fi
	entry_offset=$((entry_offset + 8))
done
if [ "$hw_esgs_stride" != 1 ]; then
	echo "NGG VGT_ESGS_RING_ITEMSIZE is ${hw_esgs_stride:-missing}, expected 1" >&2
	exit 1
fi

shader_esgs_stride=
entry_offset=$sh_offset
while [ "$entry_offset" -lt "$cx_offset" ]; do
	reg=$(od -An -tu4 -j "$entry_offset" -N 4 \
		"$WORK/ngg_back.sb" | tr -d ' ')
	if [ "$reg" -eq 154 ]; then
		shader_esgs_stride=$(od -An -tu4 -j $((entry_offset + 4)) -N 4 \
			"$WORK/ngg_back.sb" | tr -d ' ')
		break
	fi
	entry_offset=$((entry_offset + 8))
done
if [ "$shader_esgs_stride" != 21 ]; then
	echo "NGG shader ESGS stride is ${shader_esgs_stride:-missing}, expected 21" >&2
	exit 1
fi

# Standalone OpenAGC shaders do not expose RADV's dynamic query-state or
# GDS-backed GS statistics ABI. Check the lowered NIR for those operations;
# s_waitcnt expcnt(0) itself is also required for normal NGG barriers/exports.
if grep -Eq '@load_(prim_gen|pipeline_stat)_query_enabled_amd|@atomic_add_(gs_emit_prim_count|shader_invocation_count)_amd' \
	"$WORK/ngg_compile.log"; then
	echo "NGG record still contains unsupported shader-query operations" >&2
	exit 1
fi

echo "NGG record ABI: PASS"
