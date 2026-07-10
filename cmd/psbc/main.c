/*
 * openagc-psbc — SPIR-V to PS5 AGC Shader Binary Compiler
 *
 * Compiles SPIR-V shaders into the PS5 AgcShaderRecord binary format
 * that sceAgcCreateShader consumes. Uses Mesa 26.2.0 NIR + ACO.
 * Targets GFX10.3 (RDNA2 / Navi21 / PS5 GPU).
 */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <agc_shader.h>
#include <agc_re.h>
#include <agc_types.h>

#include "aco_interface.h"
#include "ac_gpu_info.h"
#include "ac_shader_util.h"
#include "ac_binary.h"
#include "amd_family.h"
#include "nir/radv_nir.h"
#include "radv_shader.h"
#include "radv_shader_args.h"
#include "radv_shader_info.h"
#include "radv_aco_shader_info.h"
#include "radv_pipeline.h"
#include "radv_descriptor_set.h"
#include "sid.h"

static const char* VERSION_STR = "0.1.0";

/* Descriptor type sizes for GFX10.3 (no fmask) */
static uint32_t
desc_type_size(VkDescriptorType type)
{
   switch (type) {
   case VK_DESCRIPTOR_TYPE_SAMPLER: return RADV_SAMPLER_DESC_SIZE;
   case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: return align(32 + RADV_SAMPLER_DESC_SIZE, 32);
   case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
   case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: return 32;
   case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
   case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
   case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: return RADV_STORAGE_IMAGE_DESC_SIZE;
   case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
   case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
   case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
   case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: return RADV_BUFFER_DESC_SIZE;
   case VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR: return RADV_ACCEL_STRUCT_DESC_SIZE;
   default: return 16;
   }
}

/* Build a minimal radv_shader_layout from NIR descriptor usage.
 * Scans vulkan_resource_index intrinsics to determine which descriptor sets
 * and bindings are used, then creates minimal radv_descriptor_set_layout entries.
 *
 * Because radv_descriptor_set_layout has a flexible array member (binding[0]),
 * we allocate extra space for the bindings inline.
 */
#define MAX_BINDINGS_PER_SET 64
static void
build_shader_layout_from_nir(nir_shader *nir, struct radv_shader_layout *layout)
{
   /* Allocate set layouts with room for bindings — must persist until after compilation */
   typedef struct {
      struct radv_descriptor_set_layout base;
      struct radv_descriptor_set_binding_layout bindings[MAX_BINDINGS_PER_SET];
   } set_layout_with_bindings;

   static set_layout_with_bindings set_layouts[MAX_SETS];

   memset(set_layouts, 0, sizeof(set_layouts));
   memset(layout, 0, sizeof(*layout));

   /* Scan NIR for vulkan_resource_index to find used descriptor sets/bindings */
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic != nir_intrinsic_vulkan_resource_index)
               continue;
            unsigned desc_set = nir_intrinsic_desc_set(intrin);
            unsigned binding = nir_intrinsic_binding(intrin);
            if (desc_set >= MAX_SETS || binding >= MAX_BINDINGS_PER_SET)
               continue;

            if (!layout->set[desc_set].layout) {
               layout->set[desc_set].layout = &set_layouts[desc_set].base;
               set_layouts[desc_set].base.binding_count = MAX_BINDINGS_PER_SET;
               if (desc_set + 1 > layout->num_sets)
                  layout->num_sets = desc_set + 1;
            }

            struct radv_descriptor_set_binding_layout *bl =
               &set_layouts[desc_set].bindings[binding];
            if (bl->type == 0) {
               /* Default to storage buffer — most common for compute.
                * Both UBO and SSBO use RADV_BUFFER_DESC_SIZE so this works
                * for uniform buffers too. */
               bl->type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
               bl->size = RADV_BUFFER_DESC_SIZE;
               bl->array_size = 1;
               bl->offset = set_layouts[desc_set].base.size;
               set_layouts[desc_set].base.size += bl->size;
            }
         }
      }
   }
}

/* Forward declaration from radv_pipeline.c */
void radv_postprocess_nir(const struct radv_compiler_info *compiler_info,
                          const struct radv_graphics_state_key *gfx_state,
                          struct radv_shader_stage *stage);

typedef struct {
	const char* inputfile;
	const char* outputfile;
	const char* entrypoint;
	mesa_shader_stage stage;
	bool showhelp;
	bool optimise;
	bool verbose;
} CmdOptions;

static inline mesa_shader_stage findstage(const char* name) {
	if (!strcmp(name, "vertex")) {
		return MESA_SHADER_VERTEX;
	} else if (!strcmp(name, "tess-ctrl")) {
		return MESA_SHADER_TESS_CTRL;
	} else if (!strcmp(name, "tess-eval")) {
		return MESA_SHADER_TESS_EVAL;
	} else if (!strcmp(name, "geometry")) {
		return MESA_SHADER_GEOMETRY;
	} else if (!strcmp(name, "fragment")) {
		return MESA_SHADER_FRAGMENT;
	} else if (!strcmp(name, "compute")) {
		return MESA_SHADER_COMPUTE;
	} else if (!strcmp(name, "task")) {
		return MESA_SHADER_TASK;
	}
	return MESA_SHADER_NONE;
}

static CmdOptions parsecmdoptions(int argc, char* argv[]) {
	CmdOptions res = {
	    .entrypoint = "main",
	    .stage = MESA_SHADER_NONE,
	    .optimise = true,
	};

	for (int i = 0; i < argc; i += 1) {
		const char* curarg = argv[i];
		if (!strcmp(curarg, "-h")) {
			res.showhelp = true;
		} else if (!strcmp(curarg, "-f")) {
			if (i + 1 < argc) {
				res.inputfile = argv[i + 1];
			}
		} else if (!strcmp(curarg, "-o")) {
			if (i + 1 < argc) {
				res.outputfile = argv[i + 1];
			}
		} else if (!strcmp(curarg, "-e")) {
			if (i + 1 < argc) {
				res.entrypoint = argv[i + 1];
			}
		} else if (!strcmp(curarg, "-s")) {
			if (i + 1 < argc) {
				res.stage = findstage(argv[i + 1]);
			}
		} else if (!strcmp(curarg, "-Od")) {
			res.optimise = false;
		} else if (!strcmp(curarg, "-vv")) {
			res.verbose = true;
		}
	}

	return res;
}

static inline void showhelp(void) {
	printf(
	    "openagc-psbc %s\n"
	    "SPIR-V to PS5 AGC Shader Binary Compiler\n"
	    "Usage:\n"
	    "\t-f [path] -- The input SPIRV file to compile\n"
	    "\t-o [path] -- The output AGC shader binary file\n"
	    "\t-e [entrypoint] -- The entrypoint's name (default: \"main\")\n"
	    "\t-s [stage] -- The shader's stage name\n"
	    "\t-Od -- Disable some optimisations\n"
	    "\t-vv -- Enable verbose messages output\n"
	    "\t-h -- Show this help message\n",
	    VERSION_STR
	);
}

static inline _Noreturn void fatal(const char* msg) {
	fprintf(stderr, "%s\n", msg);
	exit(EXIT_FAILURE);
}
static inline _Noreturn void fatalf(const char* fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	putc('\n', stderr);
	exit(EXIT_FAILURE);
}

/*
 * Map mesa_shader_stage to AgcShaderType.
 */
static inline AgcShaderType agcshtype(mesa_shader_stage s) {
	switch (s) {
	case MESA_SHADER_FRAGMENT:
		return kAgcShaderTypePs;
	case MESA_SHADER_VERTEX:
		return kAgcShaderTypeVs;
	case MESA_SHADER_GEOMETRY:
		return kAgcShaderTypeGs;
	case MESA_SHADER_TESS_CTRL:
		return kAgcShaderTypeHs;
	case MESA_SHADER_TESS_EVAL:
		return kAgcShaderTypeLs;
	case MESA_SHADER_COMPUTE:
		return kAgcShaderTypeCs;
	default:
		fatalf("Unhandled shader type %u", s);
	}
}

/*
 * SH register indices for SPI_SHADER_PGM_LO/HI per shader type.
 * These are the register offsets relative to SI_SH_REG_OFFSET (0xB000),
 * matching the values observed in SharpEmu's sceAgcCreateShader.
 */
static inline uint32_t sh_pgm_lo_reg(mesa_shader_stage s) {
	switch (s) {
	case MESA_SHADER_FRAGMENT:
		return 0x008;  /* SPI_SHADER_PGM_LO_PS */
	case MESA_SHADER_VERTEX:
	case MESA_SHADER_GEOMETRY:
		return 0x0C8;  /* SPI_SHADER_PGM_LO_ES */
	case MESA_SHADER_TESS_EVAL:
		return 0x148;  /* SPI_SHADER_PGM_LO_LS */
	case MESA_SHADER_COMPUTE:
		return 0x20C;  /* COMPUTE_PGM_LO */
	default:
		fatalf("Unhandled shader type for PGM_LO: %u", s);
	}
}

static inline uint32_t sh_pgm_hi_reg(mesa_shader_stage s) {
	switch (s) {
	case MESA_SHADER_FRAGMENT:
		return 0x009;  /* SPI_SHADER_PGM_HI_PS */
	case MESA_SHADER_VERTEX:
	case MESA_SHADER_GEOMETRY:
		return 0x0C9;  /* SPI_SHADER_PGM_HI_ES */
	case MESA_SHADER_TESS_EVAL:
		return 0x149;  /* SPI_SHADER_PGM_HI_LS */
	case MESA_SHADER_COMPUTE:
		return 0x20D;  /* COMPUTE_PGM_HI */
	default:
		fatalf("Unhandled shader type for PGM_HI: %u", s);
	}
}

/*
 * Compute the number of position exports from shader info.
 * Ported from radv_get_num_pos_exports() in radv_shader.c.
 */
static unsigned get_num_pos_exports(const struct radv_shader_info *info,
                                    unsigned *clip_dist_mask_out,
                                    unsigned *cull_dist_mask_out) {
	unsigned num = 1;

	if (info->outinfo.writes_pointsize || info->outinfo.writes_viewport_index ||
	    info->outinfo.writes_layer || info->outinfo.writes_primitive_shading_rate)
		num++;

	unsigned num_clip_dist_comps = util_bitcount(info->outinfo.clip_dist_mask);
	unsigned num_cull_dist_comps = info->has_ngg_culling ? 0 : util_bitcount(info->outinfo.cull_dist_mask);
	unsigned clip_cull_mask = BITFIELD_MASK(num_clip_dist_comps + num_cull_dist_comps);

	if (clip_cull_mask & 0x0f)
		num++;
	if (clip_cull_mask & 0xf0)
		num++;

	if (clip_dist_mask_out)
		*clip_dist_mask_out = BITFIELD_MASK(num_clip_dist_comps);
	if (cull_dist_mask_out)
		*cull_dist_mask_out = BITFIELD_RANGE(num_clip_dist_comps, num_cull_dist_comps);
	return num;
}

/*
 * Compute db_shader_control register value for PS.
 * Ported from radv_precompute_registers_hw_ps().
 */
static uint32_t compute_db_shader_control(const struct radv_shader_info *info) {
	unsigned conservative_z_export = V_02880C_EXPORT_ANY_Z;
	if (info->ps.depth_layout == FRAG_DEPTH_LAYOUT_GREATER)
		conservative_z_export = V_02880C_EXPORT_GREATER_THAN_Z;
	else if (info->ps.depth_layout == FRAG_DEPTH_LAYOUT_LESS)
		conservative_z_export = V_02880C_EXPORT_LESS_THAN_Z;

	const unsigned z_order =
		info->ps.early_fragment_test || !info->ps.writes_memory
			? V_02880C_EARLY_Z_THEN_LATE_Z : V_02880C_LATE_Z;

	return S_02880C_Z_EXPORT_ENABLE(info->ps.writes_z) |
	       S_02880C_STENCIL_TEST_VAL_EXPORT_ENABLE(info->ps.writes_stencil) |
	       S_02880C_KILL_ENABLE(info->ps.can_discard) |
	       S_02880C_MASK_EXPORT_ENABLE(info->ps.writes_sample_mask) |
	       S_02880C_CONSERVATIVE_Z_EXPORT(conservative_z_export) |
	       S_02880C_Z_ORDER(z_order) |
	       S_02880C_DEPTH_BEFORE_SHADER(info->ps.early_fragment_test) |
	       S_02880C_PRE_SHADER_DEPTH_COVERAGE_ENABLE(info->ps.post_depth_coverage) |
	       S_02880C_EXEC_ON_HIER_FAIL(info->ps.writes_memory) |
	       S_02880C_EXEC_ON_NOOP(info->ps.writes_memory) |
	       S_02880C_PRIMITIVE_ORDERED_PIXEL_SHADER(info->ps.pops);
}

/*
 * A single SH or CX register entry: {offset, value}.
 * The AGC firmware reads these as 8-byte pairs.
 */
typedef struct {
	uint32_t offset;
	uint32_t value;
} AgcRegEntry;

typedef struct {
	const char* outpath;
	const struct nir_shader* nir;
	const struct radv_shader_info* rinfo;
	const struct radv_shader_args* rargs;
	const struct ac_shader_config* config;
	enum amd_gfx_level gfx_level;
	enum radeon_family family;
	mesa_shader_stage stage;
} BuildContext;

/*
 * Build the AGC shader binary file.
 *
 * File layout:
 *   [0x00] AgcShaderRecord header (0x60 bytes)
 *   [0x60] SH register block (num_sh_regs * 8 bytes)
 *   [0x60 + sh_size] CX register block (num_cx_regs * 8 bytes)
 *   [..]  Input semantics array
 *   [..]  Output semantics array
 *   [..]  Code body (GCN ISA, 4-byte aligned)
 *
 * The AgcShaderRecord uses file offsets as "pointers" — the firmware
 * (sceAgcCreateShader) relocates them to GPU virtual addresses at load time.
 * The SPI_SHADER_PGM_LO/HI register values are also patched by the firmware
 * with the actual code address, so we set them to the code offset here.
 */
static void buildshaderbinary(
    const BuildContext* ctx,
    const uint32_t* code, uint32_t code_dw
) {
	FILE* h = fopen(ctx->outpath, "wb");
	if (!h) {
		fatalf("Failed to open output file with %s", strerror(errno));
	}

	uint32_t codesize = code_dw * sizeof(uint32_t);

	/* --- Build SH register block --- */
	/* For VS with prolog, prepend a fetch shader jump instruction. */
	uint32_t* finalcode = (uint32_t*)malloc(codesize + sizeof(uint32_t));
	uint32_t* codeptr = finalcode;

	if (ctx->nir->info.stage == MESA_SHADER_VERTEX &&
	    ctx->rinfo->vs.has_prolog) {
		/* s_swappc_b64 s[0:1], s[0:1] */
		finalcode[0] = 0xbe802100;
		codeptr = finalcode + 1;
		codesize += sizeof(uint32_t);
	}
	memcpy(codeptr, code, code_dw * sizeof(uint32_t));

	AgcRegEntry sh_regs[16];
	uint32_t num_sh_regs = 0;

	const uint32_t pgm_lo = sh_pgm_lo_reg(ctx->stage);
	const uint32_t pgm_hi = sh_pgm_hi_reg(ctx->stage);

	/* SPI_SHADER_PGM_LO: low 32 bits of code address (>> 8).
	 * The firmware patches this at load time, but we set the file offset
	 * so the structure is complete. */
	sh_regs[num_sh_regs++] = (AgcRegEntry){ pgm_lo,  0 };  /* patched by firmware */
	sh_regs[num_sh_regs++] = (AgcRegEntry){ pgm_hi,  0 };  /* patched by firmware */

	/* SPI_SHADER_PGM_RSRC1 / RSRC2 from ACO config */
	/* RSRC1 register offset = PGM_LO + 2 */
	sh_regs[num_sh_regs++] = (AgcRegEntry){ pgm_lo + 2, ctx->config->rsrc1 };
	/* RSRC2 register offset = PGM_LO + 3 */
	sh_regs[num_sh_regs++] = (AgcRegEntry){ pgm_lo + 3, ctx->config->rsrc2 };

	/* For GFX10.3, RSRC3 is also set (PGM_LO + 4) */
	if (ctx->gfx_level >= GFX10_3) {
		sh_regs[num_sh_regs++] = (AgcRegEntry){ pgm_lo + 4, ctx->config->rsrc3 };
	}

	/* --- Build CX register block --- */
	AgcRegEntry cx_regs[16];
	uint32_t num_cx_regs = 0;

	if (ctx->stage == MESA_SHADER_FRAGMENT) {
		/* SPI_PS_INPUT_ENA (0x1B3) and SPI_PS_INPUT_ADDR (0x1B4) */
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x1B3, ctx->config->spi_ps_input_ena };
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x1B4, ctx->config->spi_ps_input_addr };

		/* SPI_PS_IN_CONTROL (0x2C0) */
		const bool param_gen = ctx->gfx_level >= GFX11 &&
				       !ctx->rinfo->ps.num_inputs &&
				       ctx->config->lds_size;
		/* On GFX10.3, NUM_INTERP is not precomputed because
		 * per-primitive attributes are tracked separately in NUM_PRIM_INTERP. */
		const uint32_t spi_ps_in_control =
			(ctx->gfx_level != GFX10_3
			     ? S_0286D8_NUM_INTERP(ctx->rinfo->ps.num_inputs)
			     : 0) |
			S_0286D8_PS_W32_EN(ctx->rinfo->wave_size == 32) |
			S_0286D8_PARAM_GEN(param_gen);
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x2C0, spi_ps_in_control };

		/* SPI_BARYC_CNTL (0x2C8) */
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x2C8, S_0286E0_FRONT_FACE_ALL_BITS(1) };

		/* DB_SHADER_CONTROL (0x8C0 in context space, index 0x203) */
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x203, compute_db_shader_control(ctx->rinfo) };

		/* CB_SHADER_MASK (0x8C4 in context space, index 0x204) */
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x204,
			ac_get_cb_shader_mask(ctx->rinfo->ps.spi_shader_col_format) };

		/* SPI_SHADER_COL_FORMAT (0x1B8 in context space, index 0x087) */
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x087, ctx->rinfo->ps.spi_shader_col_format };

		/* SPI_SHADER_Z_FORMAT (0x1B0 in context space, index 0x086) */
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x086,
			ac_get_spi_shader_z_format(
				ctx->rinfo->ps.writes_z,
				ctx->rinfo->ps.writes_stencil,
				ctx->rinfo->ps.writes_sample_mask,
				ctx->rinfo->ps.writes_mrt0_alpha
			) };
	}

	if (ctx->stage == MESA_SHADER_VERTEX) {
		/* SPI_VS_OUT_CONFIG (0x6C4 in context space, index 0x0B1) */
		const uint32_t nparams = MAX2(ctx->rinfo->outinfo.param_exports, 1);
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x0B1, S_0286C4_VS_EXPORT_COUNT(nparams - 1) };

		/* SPI_SHADER_POS_FORMAT (0x70C in context space, index 0x0C7) */
		unsigned clip_dist_mask = 0, cull_dist_mask = 0;
		const unsigned num_pos_exports =
		    get_num_pos_exports(ctx->rinfo, &clip_dist_mask, &cull_dist_mask);
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x0C7,
			S_02870C_POS0_EXPORT_FORMAT(V_02870C_SPI_SHADER_4COMP) |
			S_02870C_POS1_EXPORT_FORMAT(num_pos_exports > 1 ? V_02870C_SPI_SHADER_4COMP : V_02870C_SPI_SHADER_NONE) |
			S_02870C_POS2_EXPORT_FORMAT(num_pos_exports > 2 ? V_02870C_SPI_SHADER_4COMP : V_02870C_SPI_SHADER_NONE) |
			S_02870C_POS3_EXPORT_FORMAT(num_pos_exports > 3 ? V_02870C_SPI_SHADER_4COMP : V_02870C_SPI_SHADER_NONE) };

		/* PA_CL_VS_OUT_CNTL (0x81C in context space, index 0x207) */
		const uint32_t total_mask = clip_dist_mask | cull_dist_mask;
		const bool misc_vec_ena =
			ctx->rinfo->outinfo.writes_pointsize ||
			ctx->rinfo->outinfo.writes_layer ||
			ctx->rinfo->outinfo.writes_viewport_index ||
			ctx->rinfo->outinfo.writes_primitive_shading_rate;
		cx_regs[num_cx_regs++] = (AgcRegEntry){ 0x207,
			S_02881C_USE_VTX_POINT_SIZE(ctx->rinfo->outinfo.writes_pointsize) |
			S_02881C_USE_VTX_RENDER_TARGET_INDX(ctx->rinfo->outinfo.writes_layer) |
			S_02881C_USE_VTX_VIEWPORT_INDX(ctx->rinfo->outinfo.writes_viewport_index) |
			S_02881C_USE_VTX_VRS_RATE(ctx->rinfo->outinfo.writes_primitive_shading_rate) |
			S_02881C_VS_OUT_MISC_VEC_ENA(misc_vec_ena) |
			S_02881C_VS_OUT_MISC_SIDE_BUS_ENA(
				misc_vec_ena || (ctx->gfx_level >= GFX10_3 && num_pos_exports > 1)) |
			S_02881C_VS_OUT_CCDIST0_VEC_ENA((total_mask & 0x0f) != 0) |
			S_02881C_VS_OUT_CCDIST1_VEC_ENA((total_mask & 0xf0) != 0) |
			total_mask << 8 | clip_dist_mask };
	}

	/* --- Build input/output semantics --- */
	/* PS5 AGC uses simple uint32_t arrays for input/output semantics.
	 * Each entry is a semantic index. The exact format is still being
	 * reverse-engineered; we use the same semantic indexing as PS4 GNM. */
	const uint32_t num_input_semantics =
		util_bitcount64(ctx->nir->info.inputs_read);
	/* Exclude position from output exports (doesn't count as a semantic). */
	const uint32_t num_output_semantics =
		util_bitcount64(ctx->nir->info.outputs_written & ~VARYING_BIT_POS);

	uint32_t* input_semantics = calloc(num_input_semantics, sizeof(uint32_t));
	uint32_t* output_semantics = calloc(num_output_semantics, sizeof(uint32_t));

	for (uint32_t i = 0; i < num_input_semantics; i++) {
		input_semantics[i] = 15 + i;
	}
	for (uint32_t i = 0; i < num_output_semantics; i++) {
		output_semantics[i] = 15 + i;
	}

	/* --- Compute file layout --- */
	const uint32_t header_size = sizeof(AgcShaderRecord);  /* 0x60 */
	const uint32_t sh_block_size = num_sh_regs * sizeof(AgcRegEntry);
	const uint32_t cx_block_size = num_cx_regs * sizeof(AgcRegEntry);
	const uint32_t input_sem_size = num_input_semantics * sizeof(uint32_t);
	const uint32_t output_sem_size = num_output_semantics * sizeof(uint32_t);

	/* Offsets from start of file */
	uint32_t sh_offset = header_size;
	uint32_t cx_offset = sh_offset + sh_block_size;
	uint32_t input_sem_offset = cx_offset + cx_block_size;
	uint32_t output_sem_offset = input_sem_offset + input_sem_size;
	uint32_t code_offset = output_sem_offset + output_sem_size;

	/* Align code to 4 bytes (should already be, but just in case) */
	code_offset = (code_offset + 3) & ~3u;

	/* --- Write AgcShaderRecord header --- */
	AgcShaderRecord record = {0};
	record.magic = AGC_SHADER_RECORD_MAGIC;
	record.version = AGC_SHADER_RECORD_VERSION_GEN5;
	record.user_data = 0;  /* no user data table for now */
	record.code = code_offset;
	record.cx_registers = cx_offset;
	record.sh_registers = sh_offset;
	record.specials = 0;  /* no specials for now */
	record.input_semantics = input_sem_offset;
	record.output_semantics = output_sem_offset;

	/* num_input_semantics at offset 0x50 */
	memcpy(record.num_input_semantics, &num_input_semantics, sizeof(uint32_t));
	/* num_output_semantics at offset 0x56 */
	memcpy(record.num_output_semantics, &num_output_semantics, sizeof(uint32_t));
	/* shader_type at offset 0x5A */
	record.shader_type = (uint8_t)agcshtype(ctx->stage);
	/* num_sh_registers at offset 0x5C */
	record.num_sh_registers = (uint8_t)num_sh_regs;

	fwrite(&record, 1, sizeof(record), h);

	/* --- Write SH register block --- */
	for (uint32_t i = 0; i < num_sh_regs; i++) {
		fwrite(&sh_regs[i], 1, sizeof(AgcRegEntry), h);
	}

	/* --- Write CX register block --- */
	for (uint32_t i = 0; i < num_cx_regs; i++) {
		fwrite(&cx_regs[i], 1, sizeof(AgcRegEntry), h);
	}

	/* --- Write input semantics --- */
	fwrite(input_semantics, 1, input_sem_size, h);

	/* --- Write output semantics --- */
	fwrite(output_semantics, 1, output_sem_size, h);

	/* --- Alignment padding before code --- */
	uint32_t pad_size = code_offset - (output_sem_offset + output_sem_size);
	for (uint32_t i = 0; i < pad_size; i++) {
		uint8_t zero = 0;
		fwrite(&zero, 1, 1, h);
	}

	/* --- Write shader code --- */
	fwrite(finalcode, 1, codesize, h);

	free(finalcode);
	free(input_semantics);
	free(output_semantics);
	fclose(h);
}

int main(int argc, char** argv) {
	const CmdOptions opts = parsecmdoptions(argc, argv);

	if (opts.showhelp) {
		showhelp();
		return EXIT_SUCCESS;
	}

	if (!opts.inputfile) {
		fatal("Please pass an input file");
	}
	if (!opts.outputfile) {
		fatal("Please pass an output file");
	}
	if (opts.stage == MESA_SHADER_NONE) {
		fatal("Please pass a valid shader stage");
	}

	FILE* inputhandle = fopen(opts.inputfile, "rb");
	if (!inputhandle) {
		fatalf("Failed to open input file with %s", strerror(errno));
	}

	fseek(inputhandle, 0, SEEK_END);
	size_t inputlen = ftell(inputhandle);
	fseek(inputhandle, 0, SEEK_SET);

	void* input = malloc(inputlen);
	if (!input) {
		abort();
	}

	if (fread(input, 1, inputlen, inputhandle) != inputlen) {
		fatalf("Failed to read input file with %s", strerror(errno));
	}

	fclose(inputhandle);

	/* PS5 GPU is RDNA2 (GFX10.3), CHIP_NAVI21 */
	const enum amd_gfx_level gfxlevel = GFX10_3;
	const enum radeon_family chipfamily = CHIP_NAVI21;

	glsl_type_singleton_init_or_ref();

	/* Construct ac_compiler_info for PS5 (GFX10.3 / RDNA2) */
	struct ac_compiler_info ac_info = {0};
	ac_info.gfx_level = gfxlevel;
	ac_info.max_waves_per_simd = 16;
	ac_info.num_physical_sgprs_per_simd = 128 * 16;
	ac_info.num_physical_wave64_vgprs_per_simd = 256;
	ac_info.num_simd_per_compute_unit = 2;
	ac_info.min_sgpr_alloc = 1;
	ac_info.max_sgpr_alloc = 128;
	ac_info.sgpr_alloc_granularity = 1;
	ac_info.min_wave64_vgpr_alloc = 4;
	ac_info.max_vgpr_alloc = 256;
	ac_info.wave64_vgpr_alloc_granularity = 4;
	ac_info.has_packed_math_16bit = true;
	ac_info.has_fma_mix = true;

	/* Construct radv_compiler_info */
	struct radv_compiler_info compiler_info = {0};
	compiler_info.ac = &ac_info;
	compiler_info.hw.address32_hi = 0;
	compiler_info.key.ge_wave_size = 64;
	compiler_info.key.ps_wave_size = 32;  /* PS5 PS uses wave32 */
	compiler_info.key.cs_wave_size = 32;  /* PS5 CS uses wave32 */
	compiler_info.key.rt_wave_size = 64;
	compiler_info.key.family = chipfamily;
	compiler_info.debug.family = chipfamily;
	compiler_info.key.load_grid_size_from_user_sgpr = true;

	/* Enable all implemented SPIR-V capabilities */
	extern const struct spirv_capabilities implemented_capabilities;
	compiler_info.spirv_caps = implemented_capabilities;

	/* Initialize NIR options for all stages */
	radv_get_nir_options(&compiler_info);

	/* Construct radv_shader_stage */
	struct radv_shader_stage stage = {0};
	stage.stage = opts.stage;
	stage.next_stage = (opts.stage == MESA_SHADER_VERTEX) ? MESA_SHADER_FRAGMENT : MESA_SHADER_NONE;
	stage.spirv.data = (const char*)input;
	stage.spirv.size = inputlen;
	stage.entrypoint = opts.entrypoint;
	stage.key.optimisations_disabled = !opts.optimise;

	/* SPIR-V to NIR */
	const struct radv_spirv_to_nir_options spirv_options = {
	    .lower_view_index_to_zero = true,
	    .lower_view_index_to_device_index = false,
	};

	nir_shader* nir = radv_shader_spirv_to_nir(
	    &compiler_info, &stage, &spirv_options, false
	);

	if (!nir) {
		fatal("SPIRV to NIR compilation failed");
	}

	if (opts.verbose) {
		puts("========================");
		puts("BEFORE NIR OPTIMISATIONS");
		puts("========================");
		nir_print_shader(nir, stdout);
	}

	/* Optimize NIR */
	radv_optimize_nir(nir, !opts.optimise);

	/* Gather info again — outputs_read can be out-of-date */
	nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
	radv_nir_lower_io(nir);
	NIR_PASS(_, nir, nir_lower_vars_to_ssa);
	NIR_PASS(_, nir, nir_opt_dce);

	if (opts.verbose) {
		puts("=======================");
		puts("AFTER NIR OPTIMISATIONS");
		puts("=======================");
		nir_print_shader(nir, stdout);
	}

	/* Shader info + args + postprocess */
	radv_nir_shader_info_init(stage.stage, stage.next_stage, &stage.info);

	/* Build descriptor layout from NIR reflection into stage.layout */
	build_shader_layout_from_nir(nir, &stage.layout);

	struct radv_graphics_state_key gfx_state = {0};
	gfx_state.ps.epilog.spi_shader_col_format = V_028714_SPI_SHADER_FP16_ABGR;
	gfx_state.ps.epilog.color_is_int8 = 0xff;
	gfx_state.ps.has_epilog = false;

	enum radv_pipeline_type pipeline_type =
	    (opts.stage == MESA_SHADER_COMPUTE) ? RADV_PIPELINE_COMPUTE : RADV_PIPELINE_GRAPHICS;

	radv_nir_shader_info_pass(
	    &compiler_info, nir, &stage.layout, &stage.key, &gfx_state,
	    pipeline_type, false, &stage.info
	);

	radv_declare_shader_args(
	    &compiler_info, &gfx_state, &stage, MESA_SHADER_NONE, NULL
	);

	stage.nir = nir;
	stage.info.user_sgprs_locs = stage.args.user_sgprs_locs;
	stage.info.inline_push_constant_mask = stage.args.ac.inline_push_const_mask;

	radv_postprocess_nir(
	    &compiler_info, &gfx_state, &stage
	);

	if (opts.verbose) {
		puts("==========================");
		puts("AFTER RADV POSTPROCESS NIR");
		puts("==========================");
		nir_print_shader(nir, stdout);
	}

	/* Compile NIR to GCN ISA via ACO */
	struct radv_shader_binary* binary = radv_shader_nir_to_asm(
	    &compiler_info, &stage, &nir, 1, &gfx_state
	);

	if (!binary) {
		fatal("ACO shader compilation failed");
	}

	/* Extract code from radv_shader_binary_legacy */
	struct radv_shader_binary_legacy* legacy =
	    (struct radv_shader_binary_legacy*)binary;

	const uint32_t* code = (const uint32_t*)(legacy->data + legacy->stats_size);
	uint32_t code_dw = legacy->code_size / sizeof(uint32_t);

	/* Build the PS5 AGC shader binary file */
	const BuildContext buildctx = {
	    .outpath = opts.outputfile,
	    .rinfo = &binary->info,
	    .rargs = &stage.args,
	    .config = &binary->config,
	    .nir = nir,
	    .gfx_level = gfxlevel,
	    .family = chipfamily,
	    .stage = opts.stage,
	};
	buildshaderbinary(&buildctx, code, code_dw);

	free(binary);
	glsl_type_singleton_decref();

	return EXIT_SUCCESS;
}
