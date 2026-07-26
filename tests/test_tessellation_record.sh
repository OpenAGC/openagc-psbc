#!/bin/sh
set -eu

PSBC=${1:-./psbc}
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
TMPDIR_ROOT=${TMPDIR:-/tmp}
WORK=$(mktemp -d "$TMPDIR_ROOT/openagc-psbc-tess.XXXXXX")
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

glslangValidator -V --target-env vulkan1.2 -S vert \
	"$ROOT/tests/varying.vert" -o "$WORK/varying.spv" >/dev/null
glslangValidator -V --target-env vulkan1.2 -S tesc \
	"$ROOT/tests/tessellation.tesc" -o "$WORK/tessellation.tesc.spv" >/dev/null
glslangValidator -V --target-env vulkan1.2 -S tese \
	"$ROOT/tests/tessellation.tese" -o "$WORK/tessellation.tese.spv" >/dev/null
glslangValidator -V --target-env vulkan1.2 -S geom \
	"$ROOT/tests/passthrough.geom" -o "$WORK/passthrough.geom.spv" >/dev/null
glslangValidator -V --target-env vulkan1.2 -S geom \
	"$ROOT/tests/line_strip.geom" -o "$WORK/line_strip.geom.spv" >/dev/null

"$PSBC" -f "$WORK/tessellation.tesc.spv" -s tess-ctrl --wave32 \
	--pre-vertex "$WORK/varying.spv" --merged-front "$WORK/hs_front.sb" \
	--tess-control-points 3 --tess-patches 8 -o "$WORK/hs_back.sb" \
	>/dev/null 2>&1
"$PSBC" -f "$WORK/tessellation.tese.spv" -s tess-eval --wave32 \
	--ngg-front "$WORK/tes_front.sb" --tess-control-points 3 \
	--tess-patches 8 -o "$WORK/tes_back.sb" >/dev/null 2>&1
"$PSBC" -f "$WORK/passthrough.geom.spv" -s geometry --wave32 \
	--pre-tess-eval "$WORK/tessellation.tese.spv" \
	--ngg-front "$WORK/tess_gs_front.sb" --tess-control-points 3 \
	--tess-patches 8 -o "$WORK/tess_gs_back.sb" >/dev/null 2>&1
"$PSBC" -f "$WORK/line_strip.geom.spv" -s geometry --wave32 \
	--pre-tess-eval "$WORK/tessellation.tese.spv" \
	--ngg-front "$WORK/tess_lines_front.sb" --tess-control-points 3 \
	--tess-patches 8 -o "$WORK/tess_lines_back.sb" >/dev/null 2>&1

read_u32() {
	od -An -tu4 -j "$2" -N 4 "$1" | tr -d ' '
}

record_type() {
	od -An -tu1 -j 90 -N 1 "$1" | tr -d ' '
}

find_reg() {
	file=$1
	start=$2
	end=$3
	wanted=$4
	offset=$start
	while [ "$offset" -lt "$end" ]; do
		reg=$(read_u32 "$file" "$offset")
		if [ "$reg" -eq "$wanted" ]; then
			read_u32 "$file" $((offset + 4))
			return 0
		fi
		offset=$((offset + 8))
	done
	return 1
}

find_value() {
	file=$1
	start=$2
	end=$3
	wanted=$4
	offset=$start
	while [ "$offset" -lt "$end" ]; do
		value=$(read_u32 "$file" $((offset + 4)))
		if [ "$value" -eq "$wanted" ]; then
			return 0
		fi
		offset=$((offset + 8))
	done
	return 1
}

assert_type() {
	actual=$(record_type "$1")
	if [ "$actual" -ne "$2" ]; then
		echo "$1 record type is $actual, expected $2" >&2
		exit 1
	fi
}

# AGC merged-stage records: HsFront=5, HsBack=7, GsFront=4, GsBack=6.
assert_type "$WORK/hs_front.sb" 5
assert_type "$WORK/hs_back.sb" 7
assert_type "$WORK/tes_front.sb" 4
assert_type "$WORK/tes_back.sb" 6
assert_type "$WORK/tess_gs_front.sb" 4
assert_type "$WORK/tess_gs_back.sb" 6
assert_type "$WORK/tess_lines_front.sb" 4
assert_type "$WORK/tess_lines_back.sb" 6

hs_sh=$(read_u32 "$WORK/hs_back.sb" 32)
hs_cx=$(read_u32 "$WORK/hs_back.sb" 24)
hs_specials=$(read_u32 "$WORK/hs_back.sb" 40)

# Independently compiled HsFront/HsBack programs communicate through LDS and
# receive the two tessellation ring descriptors from HS user SGPRs s0:s1.
ring_lo=$(find_reg "$WORK/hs_back.sb" "$hs_sh" "$hs_cx" 258)
ring_hi=$(find_reg "$WORK/hs_back.sb" "$hs_sh" "$hs_cx" 259)
offchip_layout=$(find_reg "$WORK/hs_back.sb" "$hs_sh" "$hs_cx" 279)
if [ "$ring_lo" -ne $((0x524e474c)) ] || \
	[ "$ring_hi" -ne $((0x524e4748)) ] || \
	[ "$offchip_layout" -ne $((0x54434f4c)) ]; then
	echo "HS runtime tessellation patch sentinels are missing" >&2
	exit 1
fi

# Both hardware programs and the 8-patch, 3-input, 3-output control-point
# layout must be present in the back record.
find_reg "$WORK/hs_back.sb" "$hs_sh" "$hs_cx" 256 >/dev/null
find_reg "$WORK/hs_back.sb" "$hs_sh" "$hs_cx" 328 >/dev/null
ls_hs_config=$(find_reg "$WORK/hs_back.sb" "$hs_cx" "$hs_specials" 726)
if [ "$ls_hs_config" -ne $((0xc308)) ]; then
	echo "HS VGT_LS_HS_CONFIG is $ls_hs_config, expected 0xc308" >&2
	exit 1
fi

# The specials block must select LS+HS, dynamic HS and Wave32.
hs_stages=$(read_u32 "$WORK/hs_back.sb" $((hs_specials + 12)))
if [ $((hs_stages & 0x200105)) -ne $((0x200105)) ]; then
	echo "HS VGT_SHADER_STAGES_EN is incomplete: $hs_stages" >&2
	exit 1
fi

tes_cx=$(read_u32 "$WORK/tes_back.sb" 24)
tes_sh=$(read_u32 "$WORK/tes_back.sb" 32)
tes_specials=$(read_u32 "$WORK/tes_back.sb" 40)
tes_ge_cntl=$(read_u32 "$WORK/tes_back.sb" $((tes_specials + 4)))
tes_ring_lo=$(find_reg "$WORK/tes_back.sb" "$tes_sh" "$tes_cx" 130)
tes_ring_hi=$(find_reg "$WORK/tes_back.sb" "$tes_sh" "$tes_cx" 131)
if [ "$tes_ring_lo" -ne $((0x524e474c)) ] || \
	[ "$tes_ring_hi" -ne $((0x524e4748)) ]; then
	echo "TES ring descriptor pointer sentinels are missing" >&2
	exit 1
fi
if ! find_value "$WORK/tes_back.sb" "$tes_sh" "$tes_cx" $((0x54434f4c)); then
	echo "TES offchip-layout sentinel is missing" >&2
	exit 1
fi
tes_ls_hs=$(find_reg "$WORK/tes_back.sb" "$tes_cx" "$tes_specials" 726)
tf_param=$(find_reg "$WORK/tes_back.sb" "$tes_cx" "$tes_specials" 731)
if [ "$tes_ls_hs" -ne $((0xc308)) ] || [ "$tf_param" -ne $((0x61)) ] || \
	[ "$tes_ge_cntl" -ne $((0x80)) ]; then
	echo "TES patch or triangle/integer/CCW state is incorrect" >&2
	exit 1
fi

# TES executes as the DS export stage feeding the gfx1013 NGG primitive
# generator. Require ES_STAGE=DS, PRIMGEN and Wave32 on both merged halves.
tes_stages=$(read_u32 "$WORK/tes_back.sb" $((tes_specials + 12)))
if [ $((tes_stages & 0x18)) -ne 8 ] || \
	[ $((tes_stages & 0xc02000)) -ne $((0xc02000)) ]; then
	echo "TES NGG VGT_SHADER_STAGES_EN is incomplete: $tes_stages" >&2
	exit 1
fi

# A TES+GS compilation uses TES as the DS export stage and preserves its
# tessellation-ring ABI while the GS back program emits triangle strips.
tess_gs_cx=$(read_u32 "$WORK/tess_gs_back.sb" 24)
tess_gs_sh=$(read_u32 "$WORK/tess_gs_back.sb" 32)
tess_gs_specials=$(read_u32 "$WORK/tess_gs_back.sb" 40)
tess_gs_ge_cntl=$(read_u32 "$WORK/tess_gs_back.sb" \
	$((tess_gs_specials + 4)))
tess_gs_ring_lo=$(find_reg "$WORK/tess_gs_back.sb" \
	"$tess_gs_sh" "$tess_gs_cx" 130)
tess_gs_ring_hi=$(find_reg "$WORK/tess_gs_back.sb" \
	"$tess_gs_sh" "$tess_gs_cx" 131)
if [ "$tess_gs_ring_lo" -ne $((0x524e474c)) ] || \
	[ "$tess_gs_ring_hi" -ne $((0x524e4748)) ]; then
	echo "TES+GS ring descriptor pointer sentinels are missing" >&2
	exit 1
fi
if ! find_value "$WORK/tess_gs_back.sb" "$tess_gs_sh" "$tess_gs_cx" \
	$((0x54434f4c)); then
	echo "TES+GS offchip-layout sentinel is missing" >&2
	exit 1
fi
tess_gs_tf=$(find_reg "$WORK/tess_gs_back.sb" \
	"$tess_gs_cx" "$tess_gs_specials" 731)
tess_gs_out_prim=$(read_u32 "$WORK/tess_gs_back.sb" \
	$((tess_gs_specials + 36)))
tess_gs_stages=$(read_u32 "$WORK/tess_gs_back.sb" \
	$((tess_gs_specials + 12)))
if [ "$tess_gs_tf" -ne $((0x61)) ] || \
	[ "$tess_gs_ge_cntl" -ne $((0x55)) ] || \
	[ "$tess_gs_out_prim" -ne 2 ] || \
	[ $((tess_gs_stages & 0x18)) -ne 8 ] || \
	[ $((tess_gs_stages & 0xc02000)) -ne $((0xc02000)) ]; then
	echo "TES+GS tessellation or NGG geometry state is incomplete" >&2
	exit 1
fi

# Changing only the GS output topology must preserve the TES ring ABI and
# select line-strip output in the Specials block.
tess_lines_cx=$(read_u32 "$WORK/tess_lines_back.sb" 24)
tess_lines_sh=$(read_u32 "$WORK/tess_lines_back.sb" 32)
tess_lines_specials=$(read_u32 "$WORK/tess_lines_back.sb" 40)
tess_lines_ring_lo=$(find_reg "$WORK/tess_lines_back.sb" \
	"$tess_lines_sh" "$tess_lines_cx" 130)
tess_lines_ring_hi=$(find_reg "$WORK/tess_lines_back.sb" \
	"$tess_lines_sh" "$tess_lines_cx" 131)
tess_lines_tf=$(find_reg "$WORK/tess_lines_back.sb" \
	"$tess_lines_cx" "$tess_lines_specials" 731)
tess_lines_out_prim=$(read_u32 "$WORK/tess_lines_back.sb" \
	$((tess_lines_specials + 36)))
if [ "$tess_lines_ring_lo" -ne $((0x524e474c)) ] || \
	[ "$tess_lines_ring_hi" -ne $((0x524e4748)) ] || \
	[ "$tess_lines_tf" -ne $((0x61)) ] || \
	[ "$tess_lines_out_prim" -ne 1 ]; then
	echo "TES+GS line-strip topology or tessellation state is incomplete" >&2
	exit 1
fi

echo "Tessellation record ABI: PASS"
