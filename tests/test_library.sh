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
"$test_binary" "$tmpdir/vertex.spv" "$tmpdir/fragment.spv" \
    "$tmpdir/compute.spv" "$tmpdir/pre_vertex.spv" "$tmpdir/geometry.spv"
