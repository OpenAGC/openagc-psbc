# opengnm-psbc — SPIR-V to PS5 AGC Shader Binary Compiler
#
# Build plan:
# 1. Generate Mesa sources (NIR opcodes, ACO opcodes, SPIRV info, etc.) via Python scripts
# 2. Compile all Mesa vendored sources (NIR, ACO, SPIRV, radv, util, amd/common)
# 3. Compile psbc-specific code (cmd/psbc/main.c)
# 4. Link into the psbc binary
#
# Mesa 26.2.0 sources are vendored in src/ (symlinked from opengnm-psbc).

include config.mak

PSBC = psbc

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
	src/compiler/spirv/vtn_gather_types.c \
	src/compiler/spirv/vtn_generator_ids.h

# psbc-specific sources
PSBC_SRCS = \
	cmd/psbc/main.c

# Mesa C sources
MESA_SRCS_C = \
	src/amd/common/ac_nir.c \
	src/amd/common/ac_nir_lower_esgs_io_to_mem.c \
	src/amd/common/ac_nir_lower_global_access.c \
	src/amd/common/ac_nir_lower_resinfo.c \
	src/amd/common/ac_nir_lower_subdword_loads.c \
	src/amd/common/ac_nir_lower_tess_io_to_mem.c \
	src/amd/common/ac_shader_args.c \
	src/amd/common/ac_shader_util.c \
	src/amd/vulkan/nir/radv_nir_apply_pipeline_layout.c \
	src/amd/vulkan/nir/radv_nir_lower_io.c \
	src/amd/vulkan/nir/radv_nir_lower_intrinsics_early.c \
	src/amd/vulkan/nir/radv_nir_lower_primitive_shading_rate.c \
	src/amd/vulkan/nir/radv_nir_lower_vs_inputs.c \
	src/amd/vulkan/radv_pipeline.c \
	src/amd/vulkan/radv_pipeline_graphics.c \
	src/amd/vulkan/radv_shader_args.c \
	src/amd/vulkan/radv_shader_info.c \
	src/amd/vulkan/radv_shader.c \
	src/compiler/nir/nir.c \
	src/compiler/nir/nir_builder.c \
	src/compiler/nir/nir_builtin_builder.c \
	src/compiler/nir/nir_clone.c \
	src/compiler/nir/nir_constant_expressions.c \
	src/compiler/nir/nir_control_flow.c \
	src/compiler/nir/nir_deref.c \
	src/compiler/nir/nir_divergence_analysis.c \
	src/compiler/nir/nir_dominance.c \
	src/compiler/nir/nir_from_ssa.c \
	src/compiler/nir/nir_gather_info.c \
	src/compiler/nir/nir_gather_ssa_types.c \
	src/compiler/nir/nir_gather_xfb_info.c \
	src/compiler/nir/nir_group_loads.c \
	src/compiler/nir/nir_gs_count_vertices.c \
	src/compiler/nir/nir_inline_functions.c \
	src/compiler/nir/nir_inline_uniforms.c \
	src/compiler/nir/nir_instr_set.c \
	src/compiler/nir/nir_intrinsics.c \
	src/compiler/nir/nir_linking_helpers.c \
	src/compiler/nir/nir_liveness.c \
	src/compiler/nir/nir_loop_analyze.c \
	src/compiler/nir/nir_lower_alu.c \
	src/compiler/nir/nir_lower_alu_width.c \
	src/compiler/nir/nir_lower_alpha_test.c \
	src/compiler/nir/nir_lower_amul.c \
	src/compiler/nir/nir_lower_array_deref_of_vec.c \
	src/compiler/nir/nir_lower_atomics_to_ssbo.c \
	src/compiler/nir/nir_lower_bitmap.c \
	src/compiler/nir/nir_lower_blend.c \
	src/compiler/nir/nir_lower_bool_to_bitsize.c \
	src/compiler/nir/nir_lower_bool_to_float.c \
	src/compiler/nir/nir_lower_bool_to_int32.c \
	src/compiler/nir/nir_lower_cl_images.c \
	src/compiler/nir/nir_lower_clamp_color_outputs.c \
	src/compiler/nir/nir_lower_clip.c \
	src/compiler/nir/nir_lower_clip_cull_distance_arrays.c \
	src/compiler/nir/nir_lower_clip_disable.c \
	src/compiler/nir/nir_lower_clip_halfz.c \
	src/compiler/nir/nir_lower_const_arrays_to_uniforms.c \
	src/compiler/nir/nir_lower_continue_constructs.c \
	src/compiler/nir/nir_lower_convert_alu_types.c \
	src/compiler/nir/nir_lower_variable_initializers.c \
	src/compiler/nir/nir_lower_discard_if.c \
	src/compiler/nir/nir_lower_discard_or_demote.c \
	src/compiler/nir/nir_lower_double_ops.c \
	src/compiler/nir/nir_lower_drawpixels.c \
	src/compiler/nir/nir_lower_fb_read.c \
	src/compiler/nir/nir_lower_flatshade.c \
	src/compiler/nir/nir_lower_flrp.c \
	src/compiler/nir/nir_lower_fp16_conv.c \
	src/compiler/nir/nir_lower_fragcoord_wtrans.c \
	src/compiler/nir/nir_lower_fragcolor.c \
	src/compiler/nir/nir_lower_frexp.c \
	src/compiler/nir/nir_lower_global_vars_to_local.c \
	src/compiler/nir/nir_lower_goto_ifs.c \
	src/compiler/nir/nir_lower_gs_intrinsics.c \
	src/compiler/nir/nir_lower_helper_writes.c \
	src/compiler/nir/nir_lower_load_const_to_scalar.c \
	src/compiler/nir/nir_lower_locals_to_regs.c \
	src/compiler/nir/nir_lower_idiv.c \
	src/compiler/nir/nir_lower_image.c \
	src/compiler/nir/nir_lower_indirect_derefs.c \
	src/compiler/nir/nir_lower_input_attachments.c \
	src/compiler/nir/nir_lower_int64.c \
	src/compiler/nir/nir_lower_interpolation.c \
	src/compiler/nir/nir_lower_int_to_float.c \
	src/compiler/nir/nir_lower_io.c \
	src/compiler/nir/nir_lower_io_arrays_to_elements.c \
	src/compiler/nir/nir_lower_io_to_temporaries.c \
	src/compiler/nir/nir_lower_io_to_scalar.c \
	src/compiler/nir/nir_lower_io_to_vector.c \
	src/compiler/nir/nir_lower_is_helper_invocation.c \
	src/compiler/nir/nir_lower_multiview.c \
	src/compiler/nir/nir_lower_mediump.c \
	src/compiler/nir/nir_lower_mem_access_bit_sizes.c \
	src/compiler/nir/nir_lower_memcpy.c \
	src/compiler/nir/nir_lower_memory_model.c \
	src/compiler/nir/nir_lower_non_uniform_access.c \
	src/compiler/nir/nir_lower_packing.c \
	src/compiler/nir/nir_lower_passthrough_edgeflags.c \
	src/compiler/nir/nir_lower_patch_vertices.c \
	src/compiler/nir/nir_lower_phis_to_scalar.c \
	src/compiler/nir/nir_lower_pntc_ytransform.c \
	src/compiler/nir/nir_lower_point_size.c \
	src/compiler/nir/nir_lower_point_size_mov.c \
	src/compiler/nir/nir_lower_point_smooth.c \
	src/compiler/nir/nir_lower_poly_line_smooth.c \
	src/compiler/nir/nir_lower_printf.c \
	src/compiler/nir/nir_lower_regs_to_ssa.c \
	src/compiler/nir/nir_lower_readonly_images_to_tex.c \
	src/compiler/nir/nir_lower_returns.c \
	src/compiler/nir/nir_lower_samplers.c \
	src/compiler/nir/nir_lower_scratch.c \
	src/compiler/nir/nir_lower_shader_calls.c \
	src/compiler/nir/nir_lower_single_sampled.c \
	src/compiler/nir/nir_lower_ssbo.c \
	src/compiler/nir/nir_lower_subgroups.c \
	src/compiler/nir/nir_lower_system_values.c \
	src/compiler/nir/nir_lower_task_shader.c \
	src/compiler/nir/nir_lower_tex_shadow.c \
	src/compiler/nir/nir_lower_tex.c \
	src/compiler/nir/nir_lower_texcoord_replace.c \
	src/compiler/nir/nir_lower_texcoord_replace_late.c \
	src/compiler/nir/nir_lower_to_source_mods.c \
	src/compiler/nir/nir_lower_two_sided_color.c \
	src/compiler/nir/nir_lower_undef_to_zero.c \
	src/compiler/nir/nir_lower_vars_to_ssa.c \
	src/compiler/nir/nir_lower_var_copies.c \
	src/compiler/nir/nir_lower_vec_to_movs.c \
	src/compiler/nir/nir_lower_vec3_to_vec4.c \
	src/compiler/nir/nir_lower_viewport_transform.c \
	src/compiler/nir/nir_lower_wpos_center.c \
	src/compiler/nir/nir_lower_wpos_ytransform.c \
	src/compiler/nir/nir_lower_wrmasks.c \
	src/compiler/nir/nir_lower_bit_size.c \
	src/compiler/nir/nir_lower_ubo_vec4.c \
	src/compiler/nir/nir_lower_uniforms_to_ubo.c \
	src/compiler/nir/nir_lower_sysvals_to_varyings.c \
	src/compiler/nir/nir_metadata.c \
	src/compiler/nir/nir_mod_analysis.c \
	src/compiler/nir/nir_move_vec_src_uses_to_dest.c \
	src/compiler/nir/nir_normalize_cubemap_coords.c \
	src/compiler/nir/nir_opcodes.c \
	src/compiler/nir/nir_opt_access.c \
	src/compiler/nir/nir_opt_algebraic.c \
	src/compiler/nir/nir_opt_barriers.c \
	src/compiler/nir/nir_opt_combine_stores.c \
	src/compiler/nir/nir_opt_comparison_pre.c \
	src/compiler/nir/nir_opt_conditional_discard.c \
	src/compiler/nir/nir_opt_constant_folding.c \
	src/compiler/nir/nir_opt_copy_prop_vars.c \
	src/compiler/nir/nir_opt_copy_propagate.c \
	src/compiler/nir/nir_opt_cse.c \
	src/compiler/nir/nir_opt_dce.c \
	src/compiler/nir/nir_opt_dead_cf.c \
	src/compiler/nir/nir_opt_dead_write_vars.c \
	src/compiler/nir/nir_opt_find_array_copies.c \
	src/compiler/nir/nir_opt_fragdepth.c \
	src/compiler/nir/nir_opt_gcm.c \
	src/compiler/nir/nir_opt_idiv_const.c \
	src/compiler/nir/nir_opt_if.c \
	src/compiler/nir/nir_opt_intrinsics.c \
	src/compiler/nir/nir_opt_large_constants.c \
	src/compiler/nir/nir_opt_load_store_vectorize.c \
	src/compiler/nir/nir_opt_loop_unroll.c \
	src/compiler/nir/nir_opt_memcpy.c \
	src/compiler/nir/nir_opt_move.c \
	src/compiler/nir/nir_opt_move_discards_to_top.c \
	src/compiler/nir/nir_opt_non_uniform_access.c \
	src/compiler/nir/nir_opt_offsets.c \
	src/compiler/nir/nir_opt_peephole_select.c \
	src/compiler/nir/nir_opt_phi_precision.c \
	src/compiler/nir/nir_opt_preamble.c \
	src/compiler/nir/nir_opt_ray_queries.c \
	src/compiler/nir/nir_opt_rematerialize_compares.c \
	src/compiler/nir/nir_opt_remove_phis.c \
	src/compiler/nir/nir_opt_shrink_stores.c \
	src/compiler/nir/nir_opt_shrink_vectors.c \
	src/compiler/nir/nir_opt_sink.c \
	src/compiler/nir/nir_opt_trivial_continues.c \
	src/compiler/nir/nir_opt_undef.c \
	src/compiler/nir/nir_opt_uniform_atomics.c \
	src/compiler/nir/nir_opt_vectorize.c \
	src/compiler/nir/nir_passthrough_gs.c \
	src/compiler/nir/nir_passthrough_tcs.c \
	src/compiler/nir/nir_phi_builder.c \
	src/compiler/nir/nir_print.c \
	src/compiler/nir/nir_propagate_invariant.c \
	src/compiler/nir/nir_range_analysis.c \
	src/compiler/nir/nir_remove_dead_variables.c \
	src/compiler/nir/nir_repair_ssa.c \
	src/compiler/nir/nir_scale_fdiv.c \
	src/compiler/nir/nir_schedule.c \
	src/compiler/nir/nir_search.c \
	src/compiler/nir/nir_serialize.c \
	src/compiler/nir/nir_split_64bit_vec3_and_vec4.c \
	src/compiler/nir/nir_split_per_member_structs.c \
	src/compiler/nir/nir_split_var_copies.c \
	src/compiler/nir/nir_split_vars.c \
	src/compiler/nir/nir_sweep.c \
	src/compiler/nir/nir_to_lcssa.c \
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
	src/compiler/shader_enums.c \
	src/util/sha1/sha1.c \
	src/util/format/u_format.c \
	src/util/format/u_format_table.c \
	src/util/blob.c \
	src/util/crc32.c \
	src/util/dag.c \
	src/util/double.c \
	src/util/fast_idiv_by_const.c \
	src/util/half_float.c \
	src/util/hash_table.c \
	src/util/log.c \
	src/util/memstream.c \
	src/util/mesa-sha1.c \
	src/util/os_file.c \
	src/util/os_misc.c \
	src/util/ralloc.c \
	src/util/set.c \
	src/util/simple_mtx.c \
	src/util/softfloat.c \
	src/util/u_call_once.c \
	src/util/u_debug.c \
	src/util/u_printf.c \
	src/util/u_process.c \
	src/util/u_vector.c \
	src/util/u_worklist.c

# Mesa C++ sources (ACO)
MESA_SRCS_CPP = \
	src/amd/compiler/aco_dead_code_analysis.cpp \
	src/amd/compiler/aco_dominance.cpp \
	src/amd/compiler/aco_instruction_selection.cpp \
	src/amd/compiler/aco_instruction_selection_setup.cpp \
	src/amd/compiler/aco_interface.cpp \
	src/amd/compiler/aco_ir.cpp \
	src/amd/compiler/aco_assembler.cpp \
	src/amd/compiler/aco_form_hard_clauses.cpp \
	src/amd/compiler/aco_insert_exec_mask.cpp \
	src/amd/compiler/aco_insert_NOPs.cpp \
	src/amd/compiler/aco_insert_waitcnt.cpp \
	src/amd/compiler/aco_reduce_assign.cpp \
	src/amd/compiler/aco_register_allocation.cpp \
	src/amd/compiler/aco_live_var_analysis.cpp \
	src/amd/compiler/aco_lower_phis.cpp \
	src/amd/compiler/aco_lower_to_cssa.cpp \
	src/amd/compiler/aco_lower_to_hw_instr.cpp \
	src/amd/compiler/aco_opcodes.cpp \
	src/amd/compiler/aco_optimizer.cpp \
	src/amd/compiler/aco_optimizer_postRA.cpp \
	src/amd/compiler/aco_opt_value_numbering.cpp \
	src/amd/compiler/aco_print_asm.cpp \
	src/amd/compiler/aco_print_ir.cpp \
	src/amd/compiler/aco_reindex_ssa.cpp \
	src/amd/compiler/aco_scheduler.cpp \
	src/amd/compiler/aco_spill.cpp \
	src/amd/compiler/aco_ssa_elimination.cpp \
	src/amd/compiler/aco_statistics.cpp \
	src/amd/compiler/aco_validate.cpp \
	src/util/u_qsort.cpp

PSBC_OBJS = $(PSBC_SRCS:%.c=%.o) $(MESA_SRCS_C:%.c=%.o) $(MESA_SRCS_CPP:%.cpp=%.o)

.PHONY: all clean install generated

all: $(PSBC)

# Generate Mesa codegen sources
generated: $(GENERATED_SRCS)

# have regular sources depend on generated sources
$(PSBC_OBJS): $(GENERATED_SRCS)

# rebuild if config changes
$(PSBC_OBJS): config.mak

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
	$(PYTHON) $< --outdir src/compiler/nir
src/compiler/nir/nir_intrinsics.h: src/compiler/nir/nir_intrinsics_h.py
	$(PYTHON) $< --outdir src/compiler/nir
src/compiler/nir/nir_intrinsics_indices.h: src/compiler/nir/nir_intrinsics_indices_h.py
	$(PYTHON) $< --outdir src/compiler/nir
src/compiler/nir/nir_opcodes.c: src/compiler/nir/nir_opcodes_c.py
	$(PYTHON) $< > $@
src/compiler/nir/nir_opcodes.h: src/compiler/nir/nir_opcodes_h.py
	$(PYTHON) $< > $@
src/compiler/nir/nir_opt_algebraic.c: src/compiler/nir/nir_opt_algebraic.py
	$(PYTHON) $< > $@
src/compiler/spirv/spirv_info.c: src/compiler/spirv/spirv_info_gen.py
	$(PYTHON) $< src/compiler/spirv/spirv.core.grammar.json $@
src/compiler/spirv/vtn_gather_types.c: src/compiler/spirv/vtn_gather_types_c.py
	$(PYTHON) $< src/compiler/spirv/spirv.core.grammar.json $@
src/compiler/spirv/vtn_generator_ids.h: src/compiler/spirv/vtn_generator_ids_h.py
	$(PYTHON) $< src/compiler/spirv/spir-v.xml $@

# linker
$(PSBC): $(PSBC_OBJS)
	$(LD) -o $@ $(PSBC_OBJS) $(LDFLAGS)

clean:
	rm -f $(PSBC) $(PSBC_OBJS) $(GENERATED_SRCS)

install: all
	install -d $(DESTDIR)$(BINDIR)
	install -m 755 $(PSBC) $(DESTDIR)$(BINDIR)/
