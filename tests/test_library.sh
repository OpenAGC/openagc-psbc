#!/bin/sh
set -eu

compiler=${GLSLANG_VALIDATOR:-glslangValidator}
test_binary=${1:-./tests/test_library}
tmpdir=$(mktemp -d "${TMPDIR:-/tmp}/openagc-psbc-library.XXXXXX")
trap 'rm -rf "$tmpdir"' EXIT HUP INT TERM

"$compiler" -V tests/varying.vert -o "$tmpdir/vertex.spv" >/dev/null
"$compiler" -V tests/library_spec.frag -o "$tmpdir/fragment.spv" >/dev/null
"$compiler" -V tests/library_resources.comp -o "$tmpdir/compute.spv" >/dev/null
"$compiler" -V tests/library_pre_spec.vert -o "$tmpdir/pre_vertex.spv" >/dev/null
"$compiler" -V tests/library_passthrough.geom -o "$tmpdir/geometry.spv" >/dev/null
"$compiler" -V tests/tessellation_position.vert -o "$tmpdir/tess_vertex.spv" >/dev/null
"$compiler" -V tests/tessellation_position.tesc -o "$tmpdir/tess_control.spv" >/dev/null
"$compiler" -V tests/tessellation_position.tese -o "$tmpdir/tess_evaluation.spv" >/dev/null
"$compiler" -V tests/tessellation.tesc -o "$tmpdir/linked_control.spv" >/dev/null
"$compiler" -V tests/tessellation.tese -o "$tmpdir/linked_evaluation.spv" >/dev/null
"$compiler" -V tests/library_draw_parameters.vert -o "$tmpdir/draw_parameters.spv" >/dev/null
"$compiler" -V tests/library_dual_source.frag -o "$tmpdir/dual_source.spv" >/dev/null
"$compiler" -V tests/library_sample_shading.frag -o "$tmpdir/sample_shading.spv" >/dev/null
"$compiler" -V tests/library_uint.frag -o "$tmpdir/integer_uint.spv" >/dev/null
"$compiler" -V tests/library_sint.frag -o "$tmpdir/integer_sint.spv" >/dev/null
"$compiler" -V --target-env vulkan1.2 tests/library_multiview.vert \
    -o "$tmpdir/multiview.spv" >/dev/null
"$compiler" -V --target-env vulkan1.2 tests/library_multiview.frag \
    -o "$tmpdir/multiview-fragment.spv" >/dev/null
"$test_binary" "$tmpdir/vertex.spv" "$tmpdir/fragment.spv" \
    "$tmpdir/compute.spv" "$tmpdir/pre_vertex.spv" "$tmpdir/geometry.spv" \
    "$tmpdir/tess_vertex.spv" "$tmpdir/tess_control.spv" \
    "$tmpdir/tess_evaluation.spv" "$tmpdir/linked_control.spv" \
    "$tmpdir/linked_evaluation.spv" "$tmpdir/draw_parameters.spv" \
    "$tmpdir/dual_source.spv" "$tmpdir/sample_shading.spv" \
    "$tmpdir/integer_uint.spv" "$tmpdir/integer_sint.spv" \
    "$tmpdir/multiview.spv" "$tmpdir/multiview-fragment.spv"
