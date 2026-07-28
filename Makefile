# openagc-psbc — reusable SPIR-V to PS5 AGC Shader Binary compiler
#
# Build plan:
# 1. Generate Mesa sources (NIR opcodes, ACO opcodes, SPIRV info, etc.) via Python scripts
# 2. Compile all Mesa vendored sources (NIR, ACO, SPIRV, radv, util, amd/common)
# 3. Compile the public runtime compiler library
# 4. Link the thin psbc command-line adapter against that library
#
# Mesa 26.2.0 sources are vendored directly in src/.

CONFIG ?= config.mak
include $(CONFIG)

PSBC = psbc
LIBOPENAGC_PSBC = libopenagc_psbc.a

# AMD register JSON files (for codegen)
AMD_REGISTER_FILES = \
	src/amd/registers/gfx6.json \
	src/amd/registers/gfx7.json \
	src/amd/registers/gfx8.json \
	src/amd/registers/gfx81.json \
	src/amd/registers/gfx9.json \
	src/amd/registers/gfx940.json \
	src/amd/registers/gfx10.json \
	src/amd/registers/gfx103.json \
	src/amd/registers/gfx11.json \
	src/amd/registers/gfx115.json \
	src/amd/registers/gfx12.json \
	src/amd/registers/gfx10-rsrc.json \
	src/amd/registers/gfx11-rsrc.json \
	src/amd/registers/gfx12-rsrc.json \
	src/amd/registers/pkt3.json \
	src/amd/registers/registers-manually-defined.json

# Generated sources (via Python codegen from Mesa)
GENERATED_SRCS = \
	src/amd/common/amdgfxregs.h \
	src/amd/common/sid_tables.h \
	src/amd/compiler/aco_builder.h \
	src/amd/compiler/aco_opcodes.cpp \
	src/amd/compiler/aco_opcodes.h \
	src/compiler/nir/nir_builder_opcodes.h \
	src/compiler/nir/nir_constant_expressions.c \
	src/compiler/nir/nir_intrinsics.c \
	src/compiler/nir/nir_intrinsics.h \
	src/compiler/nir/nir_intrinsics_indices.h \
	src/compiler/nir/nir_opcodes.c \
	src/compiler/nir/nir_opcodes.h \
	src/compiler/nir/nir_opt_algebraic.c \
	src/compiler/spirv/spirv_info.c \
	src/compiler/spirv/spirv_info.h \
	src/compiler/spirv/vtn_gather_types.c \
	src/compiler/spirv/vtn_generator_ids.h \
	src/util/format/u_format_gen.h \
	src/util/format/u_format_pack.h \
	src/util/format/u_format_table.c \
	src/util/shader_stats.h \
	src/compiler/builtin_types.h \
	src/compiler/builtin_types.c \
	src/vulkan/util/vk_struct_type_cast.h \
	src/amd/common/amd_cp_packets_gfx11.h \
	src/amd/common/amd_cp_packets_gfx12.h \
	src/amd/common/gfx10_format_table.c \
	src/util/format_srgb.c

# psbc-specific sources
PSBC_SRCS = \
	src/vulkan/runtime/vk_nir_lower_descriptor_heaps.c

# Mesa C sources
MESA_SRCS_C = \
	src/amd/common/nir/ac_nir.c \
	src/amd/common/nir/ac_nir_assign_io_locations.c \
	src/amd/common/nir/ac_nir_create_gs_copy_shader.c \
	src/amd/common/nir/ac_nir_cull.c \
	src/amd/common/nir/ac_nir_fixup_smem_loads_null_prt.c \
	src/amd/common/nir/ac_nir_lower_esgs_io_to_mem.c \
	src/amd/common/nir/ac_nir_lower_global_access.c \
	src/amd/common/nir/ac_nir_lower_image_opcodes_cdna.c \
	src/amd/common/nir/ac_nir_lower_image_tex.c \
	src/amd/common/nir/ac_nir_lower_intrinsics_to_args.c \
	src/amd/common/nir/ac_nir_lower_legacy_gs.c \
	src/amd/common/nir/ac_nir_lower_legacy_vs.c \
	src/amd/common/nir/ac_nir_lower_mem_access_bit_sizes.c \
	src/amd/common/nir/ac_nir_lower_ngg.c \
	src/amd/common/nir/ac_nir_lower_ngg_gs.c \
	src/amd/common/nir/ac_nir_lower_ngg_mesh.c \
	src/amd/common/nir/ac_nir_lower_ps_early.c \
	src/amd/common/nir/ac_nir_lower_ps_late.c \
	src/amd/common/nir/ac_nir_lower_resinfo.c \
	src/amd/common/nir/ac_nir_lower_sample_mask_in.c \
	src/amd/common/nir/ac_nir_lower_taskmesh_io_to_mem.c \
	src/amd/common/nir/ac_nir_lower_tess_io_to_mem.c \
	src/amd/common/nir/ac_nir_lower_tex_coords.c \
	src/amd/common/nir/ac_nir_meta_cs_blit.c \
	src/amd/common/nir/ac_nir_meta_cs_clear_copy_buffer.c \
	src/amd/common/nir/ac_nir_meta_ps_resolve.c \
	src/amd/common/nir/ac_nir_opt_flip_if_for_mem_loads.c \
	src/amd/common/nir/ac_nir_opt_outputs.c \
	src/amd/common/nir/ac_nir_opt_shared_append.c \
	src/amd/common/nir/ac_nir_prerast_utils.c \
	src/amd/common/nir/ac_nir_surface.c \
	src/amd/common/ac_shader_args.c \
	src/amd/common/ac_shader_util.c \
	src/amd/vulkan/nir/radv_nir_export_multiview.c \
	src/amd/vulkan/nir/radv_nir_lower_abi.c \
	src/amd/vulkan/nir/radv_nir_lower_call_abi.c \
	src/amd/vulkan/nir/radv_nir_lower_cooperative_matrix.c \
	src/amd/vulkan/nir/radv_nir_lower_descriptors.c \
	src/amd/vulkan/nir/radv_nir_lower_fs_barycentric.c \
	src/amd/vulkan/nir/radv_nir_lower_fs_intrinsics.c \
	src/amd/vulkan/nir/radv_nir_lower_immediate_samplers.c \
	src/amd/vulkan/nir/radv_nir_lower_intrinsics_early.c \
	src/amd/vulkan/nir/radv_nir_lower_io.c \
	src/amd/vulkan/nir/radv_nir_lower_opt_fs_frag_pos.c \
	src/amd/vulkan/nir/radv_nir_lower_primitive_shading_rate.c \
	src/amd/vulkan/nir/radv_nir_lower_printf.c \
	src/amd/vulkan/nir/radv_nir_lower_view_index.c \
	src/amd/vulkan/nir/radv_nir_lower_vs_inputs.c \
	src/amd/vulkan/nir/radv_nir_opt_fs_builtins.c \
	src/amd/vulkan/nir/radv_nir_opt_tid_function.c \
	src/amd/vulkan/nir/radv_nir_remap_color_attachment.c \
	src/amd/vulkan/nir/radv_nir_trim_fs_color_exports.c \
	src/amd/vulkan/radv_postprocess_nir_standalone.c \
	src/amd/vulkan/radv_shader_args.c \
	src/amd/vulkan/radv_shader_info.c \
	src/amd/vulkan/radv_shader.c \
	src/compiler/nir/nir.c \
	src/compiler/nir/nir_builder.c \
	src/compiler/nir/nir_builtin_builder.c \
	src/compiler/nir/nir_clip_cull_distance_io_utils.c \
	src/compiler/nir/nir_clone.c \
	src/compiler/nir/nir_constant_expressions.c \
	src/compiler/nir/nir_control_flow.c \
	src/compiler/nir/nir_deref.c \
	src/compiler/nir/nir_divergence_analysis.c \
	src/compiler/nir/nir_dominance.c \
	src/compiler/nir/nir_dominance_lca.c \
	src/compiler/nir/nir_downgrade_pls_vars.c \
	src/compiler/nir/nir_fixup_is_exported.c \
	src/compiler/nir/nir_format_convert.c \
	src/compiler/nir/nir_from_ssa.c \
	src/compiler/nir/nir_functions.c \
	src/compiler/nir/nir_gather_info.c \
	src/compiler/nir/nir_gather_output_deps.c \
	src/compiler/nir/nir_gather_tcs_info.c \
	src/compiler/nir/nir_gather_types.c \
	src/compiler/nir/nir_gather_xfb_info.c \
	src/compiler/nir/nir_gs_count_vertices.c \
	src/compiler/nir/nir_inline_sysval.c \
	src/compiler/nir/nir_inline_uniforms.c \
	src/compiler/nir/nir_instr_set.c \
	src/compiler/nir/nir_intrinsics.c \
	src/compiler/nir/nir_io_add_xfb_info.c \
	src/compiler/nir/nir_legacy.c \
	src/compiler/nir/nir_linking_helpers.c \
	src/compiler/nir/nir_liveness.c \
	src/compiler/nir/nir_loop_analyze.c \
	src/compiler/nir/nir_lower_abort.c \
	src/compiler/nir/nir_lower_alpha.c \
	src/compiler/nir/nir_lower_alu.c \
	src/compiler/nir/nir_lower_alu_width.c \
	src/compiler/nir/nir_lower_amul.c \
	src/compiler/nir/nir_lower_array_deref_of_vec.c \
	src/compiler/nir/nir_lower_atomics.c \
	src/compiler/nir/nir_lower_atomics_to_ssbo.c \
	src/compiler/nir/nir_lower_bit_size.c \
	src/compiler/nir/nir_lower_bitmap.c \
	src/compiler/nir/nir_lower_blend.c \
	src/compiler/nir/nir_lower_bool_to_float.c \
	src/compiler/nir/nir_lower_bool_to_int32.c \
	src/compiler/nir/nir_lower_calls_to_builtins.c \
	src/compiler/nir/nir_lower_cl_images.c \
	src/compiler/nir/nir_lower_clamp_color_outputs.c \
	src/compiler/nir/nir_lower_clip.c \
	src/compiler/nir/nir_lower_clip_disable.c \
	src/compiler/nir/nir_lower_clip_halfz.c \
	src/compiler/nir/nir_lower_const_arrays_to_uniforms.c \
	src/compiler/nir/nir_lower_continue_constructs.c \
	src/compiler/nir/nir_lower_convert_alu_types.c \
	src/compiler/nir/nir_lower_cooperative_matrix.c \
	src/compiler/nir/nir_lower_discard_if.c \
	src/compiler/nir/nir_lower_double_ops.c \
	src/compiler/nir/nir_lower_explicit_io.c \
	src/compiler/nir/nir_lower_fb_read.c \
	src/compiler/nir/nir_lower_flatshade.c \
	src/compiler/nir/nir_lower_floats.c \
	src/compiler/nir/nir_lower_flrp.c \
	src/compiler/nir/nir_lower_fp16_conv.c \
	src/compiler/nir/nir_lower_frag_coord_to_pixel_coord.c \
	src/compiler/nir/nir_lower_fragcolor.c \
	src/compiler/nir/nir_lower_fragcoord_wtrans.c \
	src/compiler/nir/nir_lower_frexp.c \
	src/compiler/nir/nir_lower_global_vars_to_local.c \
	src/compiler/nir/nir_lower_goto_ifs.c \
	src/compiler/nir/nir_lower_gs_intrinsics.c \
	src/compiler/nir/nir_lower_halt_to_return.c \
	src/compiler/nir/nir_lower_helper_writes.c \
	src/compiler/nir/nir_lower_idiv.c \
	src/compiler/nir/nir_lower_image.c \
	src/compiler/nir/nir_lower_image_atomics_to_global.c \
	src/compiler/nir/nir_lower_indirect_derefs_to_if_else_trees.c \
	src/compiler/nir/nir_lower_input_attachments.c \
	src/compiler/nir/nir_lower_int64.c \
	src/compiler/nir/nir_lower_int_to_float.c \
	src/compiler/nir/nir_lower_interpolation.c \
	src/compiler/nir/nir_lower_io.c \
	src/compiler/nir/nir_lower_io_array_vars_to_elements.c \
	src/compiler/nir/nir_lower_io_indirect_loads.c \
	src/compiler/nir/nir_lower_io_to_scalar.c \
	src/compiler/nir/nir_lower_io_vars_to_scalar.c \
	src/compiler/nir/nir_lower_io_vars_to_temporaries.c \
	src/compiler/nir/nir_lower_is_helper_invocation.c \
	src/compiler/nir/nir_lower_load_const_to_scalar.c \
	src/compiler/nir/nir_lower_locals_to_regs.c \
	src/compiler/nir/nir_lower_mediump.c \
	src/compiler/nir/nir_lower_mem_access_bit_sizes.c \
	src/compiler/nir/nir_lower_memcpy.c \
	src/compiler/nir/nir_lower_memory_model.c \
	src/compiler/nir/nir_lower_multiview.c \
	src/compiler/nir/nir_lower_non_uniform_access.c \
	src/compiler/nir/nir_lower_packing.c \
	src/compiler/nir/nir_lower_passthrough_edgeflags.c \
	src/compiler/nir/nir_lower_patch_vertices.c \
	src/compiler/nir/nir_lower_phis_to_scalar.c \
	src/compiler/nir/nir_lower_pntc_ytransform.c \
	src/compiler/nir/nir_lower_point_size.c \
	src/compiler/nir/nir_lower_point_smooth.c \
	src/compiler/nir/nir_lower_poly_line_smooth.c \
	src/compiler/nir/nir_lower_printf.c \
	src/compiler/nir/nir_lower_readonly_images_to_tex.c \
	src/compiler/nir/nir_lower_reg_intrinsics_to_ssa.c \
	src/compiler/nir/nir_lower_returns.c \
	src/compiler/nir/nir_lower_robust_access.c \
	src/compiler/nir/nir_lower_sample_shading.c \
	src/compiler/nir/nir_lower_samplers.c \
	src/compiler/nir/nir_lower_scratch.c \
	src/compiler/nir/nir_lower_scratch_to_var.c \
	src/compiler/nir/nir_lower_shader_calls.c \
	src/compiler/nir/nir_lower_single_sampled.c \
	src/compiler/nir/nir_lower_ssbo.c \
	src/compiler/nir/nir_lower_subgroups.c \
	src/compiler/nir/nir_lower_system_values.c \
	src/compiler/nir/nir_lower_sysvals_to_varyings.c \
	src/compiler/nir/nir_lower_task_shader.c \
	src/compiler/nir/nir_lower_terminate_to_demote.c \
	src/compiler/nir/nir_lower_tess_coord_z.c \
	src/compiler/nir/nir_lower_tex.c \
	src/compiler/nir/nir_lower_tex_shadow.c \
	src/compiler/nir/nir_lower_texcoord_replace.c \
	src/compiler/nir/nir_lower_texcoord_replace_late.c \
	src/compiler/nir/nir_lower_two_sided_color.c \
	src/compiler/nir/nir_lower_ubo_vec4.c \
	src/compiler/nir/nir_lower_undef_to_zero.c \
	src/compiler/nir/nir_lower_uniforms_to_ubo.c \
	src/compiler/nir/nir_lower_var_copies.c \
	src/compiler/nir/nir_lower_variable_initializers.c \
	src/compiler/nir/nir_lower_vars_to_ssa.c \
	src/compiler/nir/nir_lower_vec3_to_vec4.c \
	src/compiler/nir/nir_lower_vec_to_regs.c \
	src/compiler/nir/nir_lower_view_index_to_device_index.c \
	src/compiler/nir/nir_lower_viewport_transform.c \
	src/compiler/nir/nir_lower_workgroup_size.c \
	src/compiler/nir/nir_lower_wpos_center.c \
	src/compiler/nir/nir_lower_wpos_ytransform.c \
	src/compiler/nir/nir_lower_wrmasks.c \
	src/compiler/nir/nir_metadata.c \
	src/compiler/nir/nir_mod_analysis.c \
	src/compiler/nir/nir_move_output_stores_to_end.c \
	src/compiler/nir/nir_move_vec_src_uses_to_dest.c \
	src/compiler/nir/nir_normalize_cubemap_coords.c \
	src/compiler/nir/nir_normalize_sin_cos.c \
	src/compiler/nir/nir_opcodes.c \
	src/compiler/nir/nir_opt_access.c \
	src/compiler/nir/nir_opt_algebraic.c \
	src/compiler/nir/nir_opt_barriers.c \
	src/compiler/nir/nir_opt_barycentric.c \
	src/compiler/nir/nir_opt_call.c \
	src/compiler/nir/nir_opt_clip_cull_const.c \
	src/compiler/nir/nir_opt_combine_stores.c \
	src/compiler/nir/nir_opt_comparison_pre.c \
	src/compiler/nir/nir_opt_constant_folding.c \
	src/compiler/nir/nir_opt_copy_prop_vars.c \
	src/compiler/nir/nir_opt_copy_propagate.c \
	src/compiler/nir/nir_opt_cse.c \
	src/compiler/nir/nir_opt_dce.c \
	src/compiler/nir/nir_opt_dead_cf.c \
	src/compiler/nir/nir_opt_dead_write_vars.c \
	src/compiler/nir/nir_opt_find_array_copies.c \
	src/compiler/nir/nir_opt_fp_math_ctrl.c \
	src/compiler/nir/nir_opt_frag_coord_to_pixel_coord.c \
	src/compiler/nir/nir_opt_fragdepth.c \
	src/compiler/nir/nir_opt_gcm.c \
	src/compiler/nir/nir_opt_generate_bfi.c \
	src/compiler/nir/nir_opt_group_loads.c \
	src/compiler/nir/nir_opt_idiv_const.c \
	src/compiler/nir/nir_opt_if.c \
	src/compiler/nir/nir_opt_intrinsics.c \
	src/compiler/nir/nir_opt_large_constants.c \
	src/compiler/nir/nir_opt_licm.c \
	src/compiler/nir/nir_opt_load_skip_helpers.c \
	src/compiler/nir/nir_opt_load_store_vectorize.c \
	src/compiler/nir/nir_opt_loop.c \
	src/compiler/nir/nir_opt_loop_unroll.c \
	src/compiler/nir/nir_opt_memcpy.c \
	src/compiler/nir/nir_opt_move.c \
	src/compiler/nir/nir_opt_move_discards_to_top.c \
	src/compiler/nir/nir_opt_move_to_top.c \
	src/compiler/nir/nir_opt_mqsad.c \
	src/compiler/nir/nir_opt_non_uniform_access.c \
	src/compiler/nir/nir_opt_offsets.c \
	src/compiler/nir/nir_opt_peephole_select.c \
	src/compiler/nir/nir_opt_phi_precision.c \
	src/compiler/nir/nir_opt_phi_to_bool.c \
	src/compiler/nir/nir_opt_preamble.c \
	src/compiler/nir/nir_opt_ray_queries.c \
	src/compiler/nir/nir_opt_reassociate.c \
	src/compiler/nir/nir_opt_reassociate_bfi.c \
	src/compiler/nir/nir_opt_rematerialize_compares.c \
	src/compiler/nir/nir_opt_remove_phis.c \
	src/compiler/nir/nir_opt_shrink_stores.c \
	src/compiler/nir/nir_opt_shrink_vectors.c \
	src/compiler/nir/nir_opt_sink.c \
	src/compiler/nir/nir_opt_undef.c \
	src/compiler/nir/nir_opt_uniform_atomics.c \
	src/compiler/nir/nir_opt_uniform_subgroup.c \
	src/compiler/nir/nir_opt_uub.c \
	src/compiler/nir/nir_opt_varyings.c \
	src/compiler/nir/nir_opt_vectorize.c \
	src/compiler/nir/nir_opt_vectorize_io.c \
	src/compiler/nir/nir_opt_vectorize_io_vars.c \
	src/compiler/nir/nir_passthrough_gs.c \
	src/compiler/nir/nir_passthrough_tcs.c \
	src/compiler/nir/nir_phi_builder.c \
	src/compiler/nir/nir_print.c \
	src/compiler/nir/nir_propagate_invariant.c \
	src/compiler/nir/nir_range_analysis.c \
	src/compiler/nir/nir_recompute_io_bases.c \
	src/compiler/nir/nir_remove_dead_variables.c \
	src/compiler/nir/nir_remove_outputs.c \
	src/compiler/nir/nir_remove_tex_shadow.c \
	src/compiler/nir/nir_repair_ssa.c \
	src/compiler/nir/nir_scale_fdiv.c \
	src/compiler/nir/nir_schedule.c \
	src/compiler/nir/nir_search.c \
	src/compiler/nir/nir_separate_merged_clip_cull_io.c \
	src/compiler/nir/nir_serialize.c \
	src/compiler/nir/nir_shader_bisect.c \
	src/compiler/nir/nir_split_64bit_vec3_and_vec4.c \
	src/compiler/nir/nir_split_conversions.c \
	src/compiler/nir/nir_split_per_member_structs.c \
	src/compiler/nir/nir_split_var_copies.c \
	src/compiler/nir/nir_split_vars.c \
	src/compiler/nir/nir_sweep.c \
	src/compiler/nir/nir_to_lcssa.c \
	src/compiler/nir/nir_trivialize_registers.c \
	src/compiler/nir/nir_unlower_io_to_vars.c \
	src/compiler/nir/nir_use_dominance.c \
	src/compiler/nir/nir_validate.c \
	src/compiler/nir/nir_worklist.c \
	src/compiler/spirv/spirv_info.c \
	src/compiler/spirv/spirv_to_nir.c \
	src/compiler/spirv/vtn_alu.c \
	src/compiler/spirv/vtn_amd.c \
	src/compiler/spirv/vtn_cfg.c \
	src/compiler/spirv/vtn_gather_types.c \
	src/compiler/spirv/vtn_glsl450.c \
	src/compiler/spirv/vtn_opencl.c \
	src/compiler/spirv/vtn_subgroup.c \
	src/compiler/spirv/vtn_variables.c \
	src/compiler/spirv/vtn_debug.c \
	src/compiler/spirv/vtn_cmat.c \
	src/compiler/spirv/vtn_structured_cfg.c \
	src/compiler/shader_enums.c \
	src/compiler/glsl_types.c \
	src/compiler/builtin_types.c \
	src/util/mesa-blake3.c \
	src/util/blake3/blake3_portable.c \
	src/util/blake3/blake3_dispatch.c \
	src/util/blake3/blake3.c \
	src/util/blake3/blake3_neon.c \
	src/util/float8.c \
	src/util/format/u_format.c \
	src/util/format/u_format_table.c \
	src/util/format/u_format_unpack_neon.c \
	src/util/format/u_format_zs.c \
	src/util/format/u_format_bptc.c \
	src/util/format/u_format_etc.c \
	src/util/format/u_format_fxt1.c \
	src/util/format/u_format_latc.c \
	src/util/format/u_format_other.c \
	src/util/format/u_format_rgtc.c \
	src/util/format/u_format_s3tc.c \
	src/util/format/u_format_yuv.c \
	src/util/format_srgb.c \
	src/util/rgtc.c \
	src/util/blob.c \
	src/util/crc32.c \
	src/util/dag.c \
	src/util/double.c \
	src/util/fast_idiv_by_const.c \
	src/util/half_float.c \
	src/util/hash_table.c \
	src/util/log.c \
	src/util/memstream.c \
	src/util/os_file.c \
	src/util/os_misc.c \
	src/util/ralloc.c \
	src/util/set.c \
	src/util/simple_mtx.c \
	src/util/softfloat.c \
	src/util/u_call_once.c \
	src/util/u_cpu_detect.c \
	src/util/u_debug.c \
	src/util/u_printf.c \
	src/util/u_process.c \
	src/util/u_thread.c \
	src/util/u_vector.c \
	src/util/u_worklist.c \
	src/util/u_dynarray.c \
	src/util/range_minimum_query.c \
	src/util/rb_tree.c \
	src/util/futex.c \
	src/amd/common/ac_descriptors.c \
	src/amd/common/ac_formats.c \
	src/amd/common/gfx10_format_table.c \
	src/amd/common/ac_binary.c \
	src/vulkan/util/vk_util.c \
	src/vulkan/runtime/vk_nir_convert_ycbcr.c \
	src/util/helpers.c \
	src/c11/impl/threads_posix.c \
	src/c11/impl/time.c \
	psbc_stubs.c

# Mesa C++ sources (ACO)
MESA_SRCS_CPP = \
	src/amd/compiler/aco_assembler.cpp \
	src/amd/compiler/aco_dead_code_analysis.cpp \
	src/amd/compiler/aco_dominance.cpp \
	src/amd/compiler/aco_form_hard_clauses.cpp \
	src/amd/compiler/aco_insert_NOPs.cpp \
	src/amd/compiler/aco_insert_delay_alu.cpp \
	src/amd/compiler/aco_insert_exec_mask.cpp \
	src/amd/compiler/aco_insert_fp_mode.cpp \
	src/amd/compiler/aco_insert_waitcnt.cpp \
	src/amd/compiler/aco_interface.cpp \
	src/amd/compiler/aco_ir.cpp \
	src/amd/compiler/aco_live_var_analysis.cpp \
	src/amd/compiler/aco_lower_branches.cpp \
	src/amd/compiler/aco_lower_phis.cpp \
	src/amd/compiler/aco_lower_subdword.cpp \
	src/amd/compiler/aco_lower_to_cssa.cpp \
	src/amd/compiler/aco_lower_to_hw_instr.cpp \
	src/amd/compiler/aco_opcodes.cpp \
	src/amd/compiler/aco_opt_value_numbering.cpp \
	src/amd/compiler/aco_optimizer.cpp \
	src/amd/compiler/aco_optimizer_postRA.cpp \
	src/amd/compiler/aco_print_asm.cpp \
	src/amd/compiler/aco_print_ir.cpp \
	src/amd/compiler/aco_reduce_assign.cpp \
	src/amd/compiler/aco_register_allocation.cpp \
	src/amd/compiler/aco_reindex_ssa.cpp \
	src/amd/compiler/aco_repair_ssa.cpp \
	src/amd/compiler/aco_scheduler.cpp \
	src/amd/compiler/aco_scheduler_ilp.cpp \
	src/amd/compiler/aco_spill.cpp \
	src/amd/compiler/aco_spill_preserved.cpp \
	src/amd/compiler/aco_ssa_elimination.cpp \
	src/amd/compiler/aco_statistics.cpp \
	src/amd/compiler/aco_validate.cpp \
	src/amd/compiler/instruction_selection/aco_isel_cfg.cpp \
	src/amd/compiler/instruction_selection/aco_isel_helpers.cpp \
	src/amd/compiler/instruction_selection/aco_isel_setup.cpp \
	src/amd/compiler/instruction_selection/aco_select_nir.cpp \
	src/amd/compiler/instruction_selection/aco_select_nir_alu.cpp \
	src/amd/compiler/instruction_selection/aco_select_nir_intrinsics.cpp \
	src/amd/compiler/instruction_selection/aco_select_ps_epilog.cpp \
	src/amd/compiler/instruction_selection/aco_select_ps_prolog.cpp \
	src/amd/compiler/instruction_selection/aco_select_trap_handler.cpp \
	src/amd/compiler/instruction_selection/aco_select_vs_prolog.cpp \
	src/util/u_qsort.cpp

PSBC_OBJS = $(PSBC_SRCS:%.c=%.o) $(MESA_SRCS_C:%.c=%.o) $(MESA_SRCS_CPP:%.cpp=%.o)
COMPILER_OBJ = libopenagc_psbc/openagc_psbc.o
CLI_OBJ = cmd/psbc/cli.o
LIBRARY_TEST_OBJ = tests/test_library.o
LIBRARY_TEST = tests/test_library
LIBOPENAGC_PSBC_OBJS = $(COMPILER_OBJ) $(PSBC_OBJS)

.PHONY: all clean install generated test library

all: $(LIBOPENAGC_PSBC) $(PSBC)
library: $(LIBOPENAGC_PSBC)

test: $(PSBC) $(LIBRARY_TEST)
	$(SHELL) tests/test_library.sh ./$(LIBRARY_TEST)
	$(SHELL) tests/test_varying_export.sh ./$(PSBC)
	$(SHELL) tests/test_ngg_record.sh ./$(PSBC)
	$(SHELL) tests/test_tessellation_record.sh ./$(PSBC)

# Generate Mesa codegen sources
generated: $(GENERATED_SRCS)

# have regular sources depend on generated sources
$(PSBC_OBJS) $(COMPILER_OBJ) $(CLI_OBJ) $(LIBRARY_TEST_OBJ): $(GENERATED_SRCS)

# rebuild if config changes
$(PSBC_OBJS) $(COMPILER_OBJ) $(CLI_OBJ) $(LIBRARY_TEST_OBJ): config.mak

$(COMPILER_OBJ): cmd/psbc/main.c libopenagc_psbc/openagc_psbc.h
	$(CC) $(CFLAGS) -DOPENAGC_PSBC_LIBRARY -c $< -o $@

$(CLI_OBJ) $(LIBRARY_TEST_OBJ): libopenagc_psbc/openagc_psbc.h

# generated source files
src/amd/common/amdgfxregs.h: src/amd/registers/makeregheader.py
	$(PYTHON) $< $(AMD_REGISTER_FILES) > $@
src/amd/common/sid_tables.h: src/amd/common/sid_tables.py
	$(PYTHON) $< src/amd/common/sid.h $(AMD_REGISTER_FILES) > $@
src/amd/compiler/aco_builder.h: src/amd/compiler/aco_builder_h.py
	$(PYTHON) $< > $@
src/amd/compiler/aco_opcodes.cpp: src/amd/compiler/aco_opcodes_cpp.py
	$(PYTHON) $< > $@
src/amd/compiler/aco_opcodes.h: src/amd/compiler/aco_opcodes_h.py
	$(PYTHON) $< > $@
src/compiler/nir/nir_builder_opcodes.h: src/compiler/nir/nir_builder_opcodes_h.py
	$(PYTHON) $< > $@
src/compiler/nir/nir_constant_expressions.c: src/compiler/nir/nir_constant_expressions.py
	$(PYTHON) $< > $@
src/compiler/nir/nir_intrinsics.c: src/compiler/nir/nir_intrinsics_c.py
	$(PYTHON) $< --out $@
src/compiler/nir/nir_intrinsics.h: src/compiler/nir/nir_intrinsics_h.py
	$(PYTHON) $< --out $@
src/compiler/nir/nir_intrinsics_indices.h: src/compiler/nir/nir_intrinsics_indices_h.py
	$(PYTHON) $< --out $@
src/compiler/nir/nir_opcodes.c: src/compiler/nir/nir_opcodes_c.py
	$(PYTHON) $< > $@
src/compiler/nir/nir_opcodes.h: src/compiler/nir/nir_opcodes_h.py
	$(PYTHON) $< > $@
src/compiler/nir/nir_opt_algebraic.c: src/compiler/nir/nir_opt_algebraic.py
	$(PYTHON) $< --out $@
src/compiler/spirv/spirv_info.c src/compiler/spirv/spirv_info.h: src/compiler/spirv/spirv_info_gen.py
	$(PYTHON) $< --json src/compiler/spirv/spirv.core.grammar.json --out-c src/compiler/spirv/spirv_info.c --out-h src/compiler/spirv/spirv_info.h
src/compiler/spirv/vtn_gather_types.c: src/compiler/spirv/vtn_gather_types_c.py
	$(PYTHON) $< src/compiler/spirv/spirv.core.grammar.json $@
src/compiler/spirv/vtn_generator_ids.h: src/compiler/spirv/vtn_generator_ids_h.py
	$(PYTHON) $< src/compiler/spirv/spir-v.xml $@
src/util/format/u_format_gen.h: src/util/format/u_format_table.py src/util/format/u_format.yaml
	$(PYTHON) src/util/format/u_format_table.py src/util/format/u_format.yaml --enums > $@
src/util/format/u_format_pack.h: src/util/format/u_format_table.py src/util/format/u_format.yaml
	$(PYTHON) src/util/format/u_format_table.py src/util/format/u_format.yaml --header > $@
src/util/format/u_format_table.c: src/util/format/u_format_table.py src/util/format/u_format.yaml
	$(PYTHON) src/util/format/u_format_table.py src/util/format/u_format.yaml > $@
src/util/shader_stats.h: src/util/process_shader_stats.py src/util/shader_stats.rnc src/util/shader_stats.xml
	$(PYTHON) src/util/process_shader_stats.py src/util/shader_stats.rnc src/util/shader_stats.xml > $@
src/compiler/builtin_types.h: src/compiler/builtin_types_h.py src/compiler/builtin_types.py
	$(PYTHON) src/compiler/builtin_types_h.py $@
src/compiler/builtin_types.c: src/compiler/builtin_types_c.py src/compiler/builtin_types.py
	$(PYTHON) src/compiler/builtin_types_c.py $@
src/vulkan/util/vk_struct_type_cast.h: src/vulkan/util/vk_struct_type_cast_gen.py src/vulkan/registry/vk.xml
	$(PYTHON) src/vulkan/util/vk_struct_type_cast_gen.py --xml src/vulkan/registry/vk.xml --out $@ --beta 0
src/amd/common/amd_cp_packets_gfx11.h: src/amd/packets/parse_cp_pm4_table_data_json.py src/amd/packets/cp_pm4_table_data_gfx11.json src/amd/packets/pm4_it_opcodes_gfx11.h
	$(PYTHON) src/amd/packets/parse_cp_pm4_table_data_json.py src/amd/packets/cp_pm4_table_data_gfx11.json src/amd/packets/pm4_it_opcodes_gfx11.h gfx11 packets_h > $@
src/amd/common/amd_cp_packets_gfx12.h: src/amd/packets/parse_cp_pm4_table_data_json.py src/amd/packets/cp_pm4_table_data_gfx12.json src/amd/packets/pm4_it_opcodes_gfx12.h
	$(PYTHON) src/amd/packets/parse_cp_pm4_table_data_json.py src/amd/packets/cp_pm4_table_data_gfx12.json src/amd/packets/pm4_it_opcodes_gfx12.h gfx12 packets_h > $@
src/amd/common/gfx10_format_table.c: src/amd/common/gfx10_format_table.py src/util/format/u_format.yaml src/amd/registers/gfx10-rsrc.json src/amd/registers/gfx11-rsrc.json
	$(PYTHON) src/amd/common/gfx10_format_table.py src/util/format/u_format.yaml src/amd/registers/gfx10-rsrc.json src/amd/registers/gfx11-rsrc.json > $@
src/util/format_srgb.c: src/util/format_srgb.py
	$(PYTHON) $< > $@

# reusable compiler library and thin CLI
$(LIBOPENAGC_PSBC): $(LIBOPENAGC_PSBC_OBJS)
	$(AR) rcs $@ $^

$(PSBC): $(CLI_OBJ) $(LIBOPENAGC_PSBC)
	$(LD) -o $@ $(CLI_OBJ) $(LIBOPENAGC_PSBC) $(LDFLAGS)

$(LIBRARY_TEST): $(LIBRARY_TEST_OBJ) $(LIBOPENAGC_PSBC)
	$(LD) -o $@ $(LIBRARY_TEST_OBJ) $(LIBOPENAGC_PSBC) $(LDFLAGS)

clean:
	rm -f $(PSBC) $(LIBOPENAGC_PSBC) $(LIBRARY_TEST) $(PSBC_OBJS) $(COMPILER_OBJ) $(CLI_OBJ) $(LIBRARY_TEST_OBJ) $(GENERATED_SRCS)

install: all
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(PSBC) $(DESTDIR)$(BINDIR)/
	install -d $(DESTDIR)$(LIBDIR) $(DESTDIR)$(INCLUDEDIR)
	install -m 644 $(LIBOPENAGC_PSBC) $(DESTDIR)$(LIBDIR)/
	install -m 644 libopenagc_psbc/openagc_psbc.h $(DESTDIR)$(INCLUDEDIR)/
