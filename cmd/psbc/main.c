/*
 * openagc-psbc — SPIR-V to PS5 AGC Shader Binary Compiler
 *
 * Compiles SPIR-V shaders into the PS5 AgcShaderRecord binary format
 * that sceAgcCreateShader consumes. Uses Mesa 26.2.0 NIR + ACO.
 * Targets the PS5 gfx1013 (Oberon, custom GFX10) GPU.
 */

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <agc_shader.h>
#include <agc_re.h>
#include <agc_registers.h>
#include <agc_types.h>

#include "openagc_psbc.h"

#include "aco_interface.h"
#include "ac_gpu_info.h"
#include "ac_nir.h"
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

#ifndef OPENAGC_PSBC_LIBRARY
static const char* VERSION_STR = "0.1.0";
#endif

typedef struct CompilerErrorTrap {
	jmp_buf jump;
	OpenAgcPsbcResult result;
	bool glsl_initialized;
} CompilerErrorTrap;

static _Thread_local CompilerErrorTrap* current_error_trap;
#ifndef OPENAGC_PSBC_SERIALIZE_COMPILE
#define OPENAGC_PSBC_SERIALIZE_COMPILE 1
#endif
#if OPENAGC_PSBC_SERIALIZE_COMPILE
static pthread_mutex_t compiler_mutex = PTHREAD_MUTEX_INITIALIZER;
#endif
static atomic_uint_fast64_t compiler_compile_calls;
static atomic_uint_fast32_t compiler_active_compiles;
static atomic_uint_fast32_t compiler_max_active_compiles;

static void compiler_compile_begin(void)
{
	const uint_fast32_t active = atomic_fetch_add_explicit(
		&compiler_active_compiles, 1u, memory_order_relaxed) + 1u;
	uint_fast32_t maximum = atomic_load_explicit(
		&compiler_max_active_compiles, memory_order_relaxed);
	while (active > maximum && !atomic_compare_exchange_weak_explicit(
		&compiler_max_active_compiles, &maximum, active,
		memory_order_relaxed, memory_order_relaxed)) {}
	atomic_fetch_add_explicit(&compiler_compile_calls, 1u,
		memory_order_relaxed);
}

static void compiler_compile_end(void)
{
	atomic_fetch_sub_explicit(&compiler_active_compiles, 1u,
		memory_order_relaxed);
}

/* Descriptor type sizes for GFX10 (no fmask) */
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
 * Scans vulkan_resource_index intrinsics and texture/image derefs to determine
 * which descriptor sets and bindings are used, then creates minimal
 * radv_descriptor_set_layout entries with correct descriptor types.
 *
 * Because radv_descriptor_set_layout has a flexible array member (binding[0]),
 * we allocate extra space for the bindings inline.
 */
#define MAX_BINDINGS_PER_SET 256
typedef struct {
   struct radv_descriptor_set_layout base;
   struct radv_descriptor_set_binding_layout bindings[MAX_BINDINGS_PER_SET];
} PsbcSetLayout;

typedef struct {
   PsbcSetLayout sets[MAX_SETS];
} PsbcLayoutStorage;

static VkDescriptorType api_descriptor_type(OpenAgcPsbcDescriptorType type)
{
   switch (type) {
   case OPENAGC_PSBC_DESCRIPTOR_SAMPLER: return VK_DESCRIPTOR_TYPE_SAMPLER;
   case OPENAGC_PSBC_DESCRIPTOR_COMBINED_IMAGE_SAMPLER:
      return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   case OPENAGC_PSBC_DESCRIPTOR_SAMPLED_IMAGE:
      return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
   case OPENAGC_PSBC_DESCRIPTOR_STORAGE_IMAGE:
      return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   case OPENAGC_PSBC_DESCRIPTOR_UNIFORM_TEXEL_BUFFER:
      return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
   case OPENAGC_PSBC_DESCRIPTOR_STORAGE_TEXEL_BUFFER:
      return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
   case OPENAGC_PSBC_DESCRIPTOR_UNIFORM_BUFFER:
      return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
   case OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER:
      return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   case OPENAGC_PSBC_DESCRIPTOR_INPUT_ATTACHMENT:
      return VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
   default: return VK_DESCRIPTOR_TYPE_MAX_ENUM;
   }
}

static bool
build_shader_layout_from_nir(nir_shader *nir, struct radv_shader_layout *layout,
                             const OpenAgcPsbcPipelineContext *pipeline,
                             PsbcLayoutStorage *storage)
{
   const bool explicit_layout = pipeline && pipeline->descriptor_binding_count;
   bool valid = true;
   memset(storage, 0, sizeof(*storage));
   memset(layout, 0, sizeof(*layout));

   if (explicit_layout) {
      for (uint32_t i = 0; i < pipeline->descriptor_binding_count; ++i) {
         const OpenAgcPsbcDescriptorBinding *source =
            &pipeline->descriptor_bindings[i];
         if (source->set >= MAX_SETS || source->binding >= MAX_BINDINGS_PER_SET ||
             !source->array_size) {
            fprintf(stderr,
                    "[psbc] invalid pipeline binding set=%u binding=%u "
                    "array=%u\n", source->set, source->binding,
                    source->array_size);
            valid = false;
            continue;
         }
         VkDescriptorType type = api_descriptor_type(source->type);
         if (type == VK_DESCRIPTOR_TYPE_MAX_ENUM) {
            valid = false;
            continue;
         }
         PsbcSetLayout *set_layout = &storage->sets[source->set];
         struct radv_descriptor_set_binding_layout *binding =
            &set_layout->bindings[source->binding];
         if (binding->array_size) {
            valid = false;
            continue;
         }
         binding->type = type;
         binding->size = desc_type_size(type);
         binding->array_size = source->array_size;
         binding->offset = set_layout->base.size;
         set_layout->base.size += binding->size * binding->array_size;
         set_layout->base.binding_count = MAX2(
            set_layout->base.binding_count, source->binding + 1);
         layout->set[source->set].layout = &set_layout->base;
         layout->num_sets = MAX2(layout->num_sets, source->set + 1);
      }
   }

   /* Helper to ensure a set layout exists */
#define ENSURE_SET(ds) do { \
      if (desc_set >= MAX_SETS) { \
         fprintf(stderr, "[psbc] NIR descriptor set out of range: %u\n", \
                 desc_set); \
         valid = false; \
         continue; \
      } \
      if (!layout->set[desc_set].layout) { \
         layout->set[desc_set].layout = &storage->sets[desc_set].base; \
         storage->sets[desc_set].base.binding_count = MAX_BINDINGS_PER_SET; \
         if (desc_set + 1 > layout->num_sets) \
            layout->num_sets = desc_set + 1; \
      } \
   } while (0)

   /* Helper to set up a binding if not already set */
#define SET_BINDING(ds, bn, vtype, vsize) do { \
      if (binding >= MAX_BINDINGS_PER_SET) { \
         fprintf(stderr, \
                 "[psbc] NIR descriptor binding out of range: " \
                 "set=%u binding=%u\n", desc_set, binding); \
         valid = false; \
         continue; \
      } \
      struct radv_descriptor_set_binding_layout *bl = \
         &storage->sets[desc_set].bindings[binding]; \
      if (explicit_layout && bl->array_size == 0) { \
         fprintf(stderr, \
                 "[psbc] NIR descriptor missing from pipeline layout: " \
                 "set=%u binding=%u type=%u\n", desc_set, binding, \
                 (unsigned)(vtype)); \
         valid = false; \
         continue; \
      } \
      if (bl->array_size == 0) { \
         bl->type = vtype; \
         bl->size = vsize; \
         bl->array_size = 1; \
         bl->offset = storage->sets[desc_set].base.size; \
         storage->sets[desc_set].base.size += bl->size; \
      } \
   } while (0)

   /* Pass 1: Scan NIR for vulkan_resource_index (UBO/SSBO descriptors) */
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
            ENSURE_SET(desc_set);
            /* Default to storage buffer — both UBO and SSBO use
             * RADV_BUFFER_DESC_SIZE so this works for uniform buffers too. */
            SET_BINDING(desc_set, binding,
                        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, RADV_BUFFER_DESC_SIZE);
         }
      }
   }

   /* Pass 2: Scan NIR for texture instructions (sampled images / samplers) */
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_tex)
               continue;
            nir_tex_instr *tex = nir_instr_as_tex(instr);

            /* Check for texture deref and sampler deref sources */
            nir_deref_instr *tex_deref = NULL;
            nir_deref_instr *samp_deref = NULL;

            int tex_src = nir_tex_instr_src_index(tex, nir_tex_src_texture_deref);
            if (tex_src >= 0)
               tex_deref = nir_src_as_deref(tex->src[tex_src].src);

            int samp_src = nir_tex_instr_src_index(tex, nir_tex_src_sampler_deref);
            if (samp_src >= 0)
               samp_deref = nir_src_as_deref(tex->src[samp_src].src);

            /* Combined image sampler: both derefs point to the same variable */
            if (tex_deref && samp_deref) {
               nir_variable *tex_var = nir_deref_instr_get_variable(tex_deref);
               nir_variable *samp_var = nir_deref_instr_get_variable(samp_deref);
               if (tex_var && tex_var == samp_var) {
                  unsigned desc_set = tex_var->data.descriptor_set;
                  unsigned binding = tex_var->data.binding;
                  ENSURE_SET(desc_set);
                  SET_BINDING(desc_set, binding,
                              VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                              align(32 + RADV_SAMPLER_DESC_SIZE, 32));
                  continue;
               }
            }

            /* Separate texture */
            if (tex_deref) {
               nir_variable *var = nir_deref_instr_get_variable(tex_deref);
               if (var) {
                  unsigned desc_set = var->data.descriptor_set;
                  unsigned binding = var->data.binding;
                  ENSURE_SET(desc_set);
                  SET_BINDING(desc_set, binding,
                              VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 32);
               }
            }

            /* Separate sampler */
            if (samp_deref) {
               nir_variable *var = nir_deref_instr_get_variable(samp_deref);
               if (var) {
                  unsigned desc_set = var->data.descriptor_set;
                  unsigned binding = var->data.binding;
                  ENSURE_SET(desc_set);
                  SET_BINDING(desc_set, binding,
                              VK_DESCRIPTOR_TYPE_SAMPLER, RADV_SAMPLER_DESC_SIZE);
               }
            }
         }
      }
   }

   /* Pass 3: Scan NIR for image_deref intrinsics (storage images) */
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);

            /* Check for image_deref_* intrinsics (storage images) */
            const char *iname = nir_intrinsic_infos[intrin->intrinsic].name;
            if (!iname || strncmp(iname, "image_deref", 11) != 0)
               continue;

            nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
            if (!deref)
               continue;
            nir_variable *var = nir_deref_instr_get_variable(deref);
            if (!var)
               continue;

            unsigned desc_set = var->data.descriptor_set;
            unsigned binding = var->data.binding;
            ENSURE_SET(desc_set);
            SET_BINDING(desc_set, binding,
                        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, RADV_STORAGE_IMAGE_DESC_SIZE);
         }
      }
   }

#undef ENSURE_SET
#undef SET_BINDING
   return valid;
}

/* Forward declaration from radv_pipeline.c */
void radv_postprocess_nir(const struct radv_compiler_info *compiler_info,
                          const struct radv_graphics_state_key *gfx_state,
                          struct radv_shader_stage *stage);

typedef struct {
	uint32_t location;
	uint32_t binding;
	uint32_t offset;
	uint32_t stride;
	enum pipe_format format;
	OpenAgcPsbcVertexInputRate input_rate;
	uint32_t divisor;
} VertexAttributeOption;

typedef struct {
	const char* inputfile;
	const char* prevertexfile;
	const char* outputfile;
	const char* nggfrontfile;
	const char* entrypoint;
	const char* pre_entrypoint;
	const char* interface_entrypoint;
	mesa_shader_stage stage;
	mesa_shader_stage pre_stage;
	mesa_shader_stage interface_stage;
	bool showhelp;
	bool optimise;
	bool verbose;
	bool ngg;
	bool wave32;
	uint32_t tess_control_points;
	uint32_t tess_patches;
	VertexAttributeOption vertex_attributes[MAX_VERTEX_ATTRIBS];
	uint32_t num_vertex_attributes;
	const OpenAgcPsbcCompileInfo* api_info;
} CmdOptions;

#ifndef OPENAGC_PSBC_LIBRARY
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

static enum pipe_format parse_vertex_format(const char* name)
{
	if (!strcmp(name, "r32_float"))
		return PIPE_FORMAT_R32_FLOAT;
	if (!strcmp(name, "r32g32_float"))
		return PIPE_FORMAT_R32G32_FLOAT;
	if (!strcmp(name, "r32g32b32_float"))
		return PIPE_FORMAT_R32G32B32_FLOAT;
	if (!strcmp(name, "r32g32b32a32_float"))
		return PIPE_FORMAT_R32G32B32A32_FLOAT;
	return PIPE_FORMAT_NONE;
}

static bool parse_vertex_attribute(const char* spec,
                                   VertexAttributeOption* attribute)
{
	char format_name[32];
	if (sscanf(spec, "%u:%u:%u:%u:%31s",
	           &attribute->location, &attribute->binding,
	           &attribute->offset, &attribute->stride,
	           format_name) != 5)
		return false;
	attribute->format = parse_vertex_format(format_name);
	return attribute->format != PIPE_FORMAT_NONE &&
	       attribute->location < MAX_VERTEX_ATTRIBS &&
	       attribute->binding < MAX_VBS &&
	       attribute->stride <= 0x3fffu;
}

static CmdOptions parsecmdoptions(int argc, char* argv[]) {
	CmdOptions res = {
	    .entrypoint = "main",
	    .pre_entrypoint = "main",
	    .stage = MESA_SHADER_NONE,
	    .pre_stage = MESA_SHADER_NONE,
	    .optimise = true,
	    .tess_control_points = 3,
	    .tess_patches = 8,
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
		} else if (!strcmp(curarg, "--pre-vertex")) {
			if (i + 1 < argc) {
				res.prevertexfile = argv[i + 1];
				res.pre_stage = MESA_SHADER_VERTEX;
			}
		} else if (!strcmp(curarg, "--pre-tess-eval")) {
			if (i + 1 < argc) {
				res.prevertexfile = argv[i + 1];
				res.pre_stage = MESA_SHADER_TESS_EVAL;
			}
		} else if (!strcmp(curarg, "--ngg-front")) {
			if (i + 1 < argc) {
				res.nggfrontfile = argv[i + 1];
				res.ngg = true;
			}
		} else if (!strcmp(curarg, "--merged-front")) {
			if (i + 1 < argc)
				res.nggfrontfile = argv[i + 1];
		} else if (!strcmp(curarg, "--tess-control-points")) {
			if (i + 1 < argc)
				res.tess_control_points = (uint32_t)strtoul(argv[i + 1], NULL, 0);
		} else if (!strcmp(curarg, "--tess-patches")) {
			if (i + 1 < argc)
				res.tess_patches = (uint32_t)strtoul(argv[i + 1], NULL, 0);
		} else if (!strcmp(curarg, "--wave32")) {
			res.wave32 = true;
		} else if (!strcmp(curarg, "--vertex-attribute")) {
			if (i + 1 >= argc ||
			    res.num_vertex_attributes >= MAX_VERTEX_ATTRIBS ||
			    !parse_vertex_attribute(
			        argv[i + 1],
			        &res.vertex_attributes[res.num_vertex_attributes])) {
				fprintf(stderr,
				    "Invalid --vertex-attribute; expected "
				    "location:binding:offset:stride:format\n");
				exit(EXIT_FAILURE);
			}
			res.num_vertex_attributes++;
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
	    "\t--ngg-front [path] -- Enable NGG and write its GS-front record\n"
	    "\t--merged-front [path] -- Write a non-NGG merged front-stage record\n"
	    "\t--pre-vertex [path] -- Vertex SPIR-V merged before geometry or tess-ctrl\n"
	    "\t--pre-tess-eval [path] -- Tess-eval SPIR-V merged before geometry\n"
	    "\t--tess-control-points [count] -- Tessellation patch size (default: 3)\n"
	    "\t--tess-patches [count] -- Patches per HS workgroup (default: 8)\n"
	    "\t--wave32 -- Compile graphics stages for 32-lane waves\n"
	    "\t--vertex-attribute [loc:binding:offset:stride:format] (repeatable)\n"
	    "\t-e [entrypoint] -- The entrypoint's name (default: \"main\")\n"
	    "\t-s [stage] -- The shader's stage name\n"
	    "\t-Od -- Disable some optimisations\n"
	    "\t-vv -- Enable verbose messages output\n"
	    "\t-h -- Show this help message\n",
	    VERSION_STR
	);
}
#endif

static inline _Noreturn void fatal(const char* msg) {
	fprintf(stderr, "[psbc] %s\n", msg);
	if (current_error_trap) {
		longjmp(current_error_trap->jump, 1);
	}
	exit(EXIT_FAILURE);
}
static inline _Noreturn void fatalf(const char* fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	fputs("[psbc] ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	putc('\n', stderr);
	if (current_error_trap)
		longjmp(current_error_trap->jump, 1);
	exit(EXIT_FAILURE);
}

static _Noreturn void compiler_fatal(OpenAgcPsbcResult result, const char* message)
{
	if (current_error_trap)
		current_error_trap->result = result;
	fatal(message);
}

/*
 * Map mesa_shader_stage to AgcShaderType.
 */
static inline AgcShaderType agcshtype(mesa_shader_stage s) {
	switch (s) {
	case MESA_SHADER_FRAGMENT:
		return kAgcShaderTypePs;     /* 1 */
	case MESA_SHADER_VERTEX:
		return kAgcShaderTypeVs;     /* 3 */
	case MESA_SHADER_GEOMETRY:
		return kAgcShaderTypeGs;     /* 4 */
	case MESA_SHADER_TESS_CTRL:
		return kAgcShaderTypeHs;     /* 5 */
	case MESA_SHADER_TESS_EVAL:
		return kAgcShaderTypeLs;     /* 7 */
	case MESA_SHADER_COMPUTE:
		return kAgcShaderTypeCs;     /* 0 */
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

/* RSRC1/RSRC2/RSRC3 SH register offsets per shader type.
 * For graphics stages (PS/VS/GS/HS), RSRC1 = PGM_LO + 2, RSRC2 = PGM_LO + 3.
 * For compute, the register layout is different — RSRC1/2/3 are at fixed
 * offsets 0x212/0x213/0x228, NOT relative to PGM_LO. */
static inline uint32_t sh_rsrc1_reg(mesa_shader_stage s) {
	switch (s) {
	case MESA_SHADER_FRAGMENT:
		return 0x00A;  /* SPI_SHADER_PGM_RSRC1_PS */
	case MESA_SHADER_VERTEX:
	case MESA_SHADER_GEOMETRY:
		return 0x0CA;  /* SPI_SHADER_PGM_RSRC1_ES */
	case MESA_SHADER_TESS_EVAL:
		return 0x14A;  /* SPI_SHADER_PGM_RSRC1_LS */
	case MESA_SHADER_COMPUTE:
		return 0x212;  /* COMPUTE_PGM_RSRC1 (MMIO 0xB848) */
	default:
		fatalf("Unhandled shader type for RSRC1: %u", s);
	}
}

static inline uint32_t sh_rsrc2_reg(mesa_shader_stage s) {
	switch (s) {
	case MESA_SHADER_FRAGMENT:
		return 0x00B;  /* SPI_SHADER_PGM_RSRC2_PS */
	case MESA_SHADER_VERTEX:
	case MESA_SHADER_GEOMETRY:
		return 0x0CB;  /* SPI_SHADER_PGM_RSRC2_ES */
	case MESA_SHADER_TESS_EVAL:
		return 0x14B;  /* SPI_SHADER_PGM_RSRC2_LS */
	case MESA_SHADER_COMPUTE:
		return 0x213;  /* COMPUTE_PGM_RSRC2 (MMIO 0xB84C) */
	default:
		fatalf("Unhandled shader type for RSRC2: %u", s);
	}
}

static inline uint32_t sh_rsrc3_reg(mesa_shader_stage s) {
	switch (s) {
	case MESA_SHADER_FRAGMENT:
		return 0x007;  /* SPI_SHADER_PGM_RSRC3_PS */
	case MESA_SHADER_VERTEX:
	case MESA_SHADER_GEOMETRY:
		return 0x087;  /* SPI_SHADER_PGM_RSRC3_GS */
	case MESA_SHADER_TESS_EVAL:
		return 0x107;  /* SPI_SHADER_PGM_RSRC3_HS */
	case MESA_SHADER_COMPUTE:
		return 0x228;  /* COMPUTE_PGM_RSRC3 (MMIO 0xB8A0, GFX10+) */
	default:
		fatalf("Unhandled shader type for RSRC3: %u", s);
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
	       ((uint32_t)info->ps.mrt0_is_dual_src <<
	        AGC_REG_DB_SHADER_CONTROL_DUAL_EXPORT_ENABLE_SHIFT) |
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
	OpenAgcPsbcBinary* output;
	OpenAgcPsbcBinary* front_output;
	const struct nir_shader* nir;
	const struct nir_shader* front_nir;
	const struct radv_shader_info* rinfo;
	const struct radv_shader_info* front_rinfo;
	const struct radv_shader_args* rargs;
	const struct ac_shader_config* config;
	const struct ac_shader_config* front_config;
	enum amd_gfx_level gfx_level;
	enum radeon_family family;
	mesa_shader_stage stage;
	uint32_t gs_output_prim;
	uint32_t tess_control_points;
	uint32_t tess_output_points;
	uint32_t tess_patches;
	bool ngg;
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
 *   [..]  Code body (GCN ISA, 256-byte aligned)
 *
 * The AgcShaderRecord uses file offsets as "pointers" — the firmware
 * (sceAgcCreateShader) relocates them to GPU virtual addresses at load time.
 * The SPI_SHADER_PGM_LO/HI register values are also patched by the firmware
 * with the actual code address, so we set them to the code offset here.
 */
static void write_shader_record(
    OpenAgcPsbcBinary* output, uint8_t shader_type,
    const AgcRegEntry* sh_regs, uint32_t num_sh_regs,
    const AgcRegEntry* cx_regs, uint32_t num_cx_regs,
    const AgcShaderSpecials* specials,
    const uint32_t* input_semantics, uint32_t num_input_semantics,
    const uint32_t* output_semantics, uint32_t num_output_semantics,
    const uint8_t* code, uint32_t code_size)
{
	const uint32_t header_size = sizeof(AgcShaderRecord);
	const uint32_t sh_offset = header_size;
	const uint32_t cx_offset =
		sh_offset + num_sh_regs * sizeof(AgcRegEntry);
	const uint32_t specials_offset =
		cx_offset + num_cx_regs * sizeof(AgcRegEntry);
	const uint32_t input_offset =
		specials_offset + (specials ? sizeof(*specials) : 0);
	const uint32_t output_offset =
		input_offset + num_input_semantics * sizeof(uint32_t);
	uint32_t code_offset =
		output_offset + num_output_semantics * sizeof(uint32_t);
	/* SPI_SHADER_PGM_LO stores the program address in 256-byte units. */
	code_offset = (code_offset + 255u) & ~255u;
	const size_t total_size = (size_t)code_offset + code_size;
	uint8_t* bytes = calloc(1, total_size);
	if (!bytes)
		compiler_fatal(OPENAGC_PSBC_ERROR_OUT_OF_MEMORY,
		               "Failed to allocate AGC shader record");

	AgcShaderRecord record = {0};
	record.magic = AGC_SHADER_RECORD_MAGIC;
	record.version = AGC_SHADER_RECORD_VERSION_GEN5;
	record.code = code_offset;
	record.cx_registers = num_cx_regs ? cx_offset : 0;
	record.sh_registers = num_sh_regs ? sh_offset : 0;
	record.specials = specials ? specials_offset : 0;
	record.input_semantics = num_input_semantics ? input_offset : 0;
	record.output_semantics = num_output_semantics ? output_offset : 0;
	memcpy(record.num_input_semantics, &num_input_semantics, sizeof(uint32_t));
	memcpy(record.num_output_semantics, &num_output_semantics, sizeof(uint32_t));
	record.shader_type = shader_type;
	record.num_cx_registers = (uint8_t)num_cx_regs;
	record.num_sh_registers = (uint8_t)num_sh_regs;

	memcpy(bytes, &record, sizeof(record));
	if (num_sh_regs)
		memcpy(bytes + sh_offset, sh_regs,
		       num_sh_regs * sizeof(AgcRegEntry));
	if (num_cx_regs)
		memcpy(bytes + cx_offset, cx_regs,
		       num_cx_regs * sizeof(AgcRegEntry));
	if (specials)
		memcpy(bytes + specials_offset, specials, sizeof(*specials));
	if (num_input_semantics)
		memcpy(bytes + input_offset, input_semantics,
		       num_input_semantics * sizeof(uint32_t));
	if (num_output_semantics)
		memcpy(bytes + output_offset, output_semantics,
		       num_output_semantics * sizeof(uint32_t));
	memcpy(bytes + code_offset, code, code_size);

	output->data = bytes;
	output->size = total_size;
}

#ifndef OPENAGC_PSBC_LIBRARY
static void write_binary_file(const char* path, const OpenAgcPsbcBinary* binary)
{
	FILE* file = fopen(path, "wb");
	if (!file)
		fatalf("Failed to open output file with %s", strerror(errno));
	if (fwrite(binary->data, 1, binary->size, file) != binary->size) {
		fclose(file);
		fatalf("Failed to write output file with %s", strerror(errno));
	}
	fclose(file);
}
#endif

static void buildshaderbinary(
    const BuildContext* ctx,
    const uint32_t* code, uint32_t code_dw,
    const uint32_t* front_code, uint32_t front_code_dw)
{
	const nir_shader* tess_nir =
		ctx->stage == MESA_SHADER_TESS_EVAL ? ctx->nir :
		(ctx->front_nir &&
		 ctx->front_nir->info.stage == MESA_SHADER_TESS_EVAL
			? ctx->front_nir : NULL);
	uint32_t code_size = code_dw * sizeof(uint32_t);
	uint32_t* final_code = malloc(code_size + sizeof(uint32_t));
	uint32_t* code_ptr = final_code;

	if (!final_code)
		compiler_fatal(OPENAGC_PSBC_ERROR_OUT_OF_MEMORY,
		               "Failed to allocate shader code");

	if (ctx->nir->info.stage == MESA_SHADER_VERTEX &&
	    ctx->rinfo->vs.has_prolog) {
		/* s_swappc_b64 s[0:1], s[0:1] */
		final_code[0] = 0xbe802100;
		code_ptr = final_code + 1;
		code_size += sizeof(uint32_t);
	}
	memcpy(code_ptr, code, code_dw * sizeof(uint32_t));

	AgcRegEntry cx_regs[24];
	uint32_t num_cx_regs = 0;

	if (ctx->stage == MESA_SHADER_FRAGMENT) {
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_PS_INPUT_ENA, ctx->config->spi_ps_input_ena};
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_PS_INPUT_ADDR, ctx->config->spi_ps_input_addr};

		const bool param_gen =
			ctx->gfx_level >= GFX11 &&
			!ctx->rinfo->ps.num_inputs &&
			ctx->config->lds_size;
		const uint32_t spi_ps_in_control =
			(ctx->gfx_level != GFX10_3
			     ? S_0286D8_NUM_INTERP(ctx->rinfo->ps.num_inputs)
			     : 0) |
			S_0286D8_PS_W32_EN(ctx->rinfo->wave_size == 32) |
			S_0286D8_PARAM_GEN(param_gen);
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_PS_IN_CONTROL, spi_ps_in_control};
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_BARYC_CNTL, S_0286E0_FRONT_FACE_ALL_BITS(1)};
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_DB_SHADER_CONTROL, compute_db_shader_control(ctx->rinfo)};
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_CB_SHADER_MASK,
			    ac_get_cb_shader_mask(
			        ctx->rinfo->ps.spi_shader_col_format)};
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_COL_FORMAT,
			    ctx->rinfo->ps.spi_shader_col_format};
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_Z_FORMAT,
			    ac_get_spi_shader_z_format(
			        ctx->rinfo->ps.writes_z,
			        ctx->rinfo->ps.writes_stencil,
			        ctx->rinfo->ps.writes_sample_mask,
			        ctx->rinfo->ps.writes_mrt0_alpha)};
	}

	if (ctx->stage == MESA_SHADER_VERTEX ||
	    ctx->stage == MESA_SHADER_TESS_EVAL ||
	    ctx->stage == MESA_SHADER_GEOMETRY) {
		const uint32_t nparams =
			MAX2(ctx->rinfo->outinfo.param_exports, 1);
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_VS_OUT_CONFIG,
			    S_0286C4_VS_EXPORT_COUNT(nparams - 1)};

		unsigned clip_dist_mask = 0;
		unsigned cull_dist_mask = 0;
		const unsigned num_pos_exports =
			get_num_pos_exports(
			    ctx->rinfo, &clip_dist_mask, &cull_dist_mask);
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_POS_FORMAT,
			    S_02870C_POS0_EXPORT_FORMAT(
			        V_02870C_SPI_SHADER_4COMP) |
			    S_02870C_POS1_EXPORT_FORMAT(
			        num_pos_exports > 1
			            ? V_02870C_SPI_SHADER_4COMP
			            : V_02870C_SPI_SHADER_NONE) |
			    S_02870C_POS2_EXPORT_FORMAT(
			        num_pos_exports > 2
			            ? V_02870C_SPI_SHADER_4COMP
			            : V_02870C_SPI_SHADER_NONE) |
			    S_02870C_POS3_EXPORT_FORMAT(
			        num_pos_exports > 3
			            ? V_02870C_SPI_SHADER_4COMP
			            : V_02870C_SPI_SHADER_NONE)};

		const uint32_t total_mask =
			clip_dist_mask | cull_dist_mask;
		const bool misc_vec_ena =
			ctx->rinfo->outinfo.writes_pointsize ||
			ctx->rinfo->outinfo.writes_layer ||
			ctx->rinfo->outinfo.writes_viewport_index ||
			ctx->rinfo->outinfo.writes_primitive_shading_rate;
		cx_regs[num_cx_regs++] =
			(AgcRegEntry){AGC_REG_PA_CL_VS_OUT_CNTL,
			    S_02881C_USE_VTX_POINT_SIZE(
			        ctx->rinfo->outinfo.writes_pointsize) |
			    S_02881C_USE_VTX_RENDER_TARGET_INDX(
			        ctx->rinfo->outinfo.writes_layer) |
			    S_02881C_USE_VTX_VIEWPORT_INDX(
			        ctx->rinfo->outinfo.writes_viewport_index) |
			    S_02881C_USE_VTX_VRS_RATE(
			        ctx->rinfo->outinfo.writes_primitive_shading_rate) |
			    S_02881C_VS_OUT_MISC_VEC_ENA(misc_vec_ena) |
			    S_02881C_VS_OUT_MISC_SIDE_BUS_ENA(
			        misc_vec_ena ||
			        (ctx->gfx_level >= GFX10_3 &&
			         num_pos_exports > 1)) |
			    S_02881C_VS_OUT_CCDIST0_VEC_ENA(
			        (total_mask & 0x0f) != 0) |
			    S_02881C_VS_OUT_CCDIST1_VEC_ENA(
			        (total_mask & 0xf0) != 0) |
			    total_mask << 8 | clip_dist_mask};
	}

	uint32_t input_semantics[64] = {0};
	uint32_t output_semantics[64] = {0};
	uint32_t num_input_semantics = 0;
	uint32_t num_output_semantics = 0;
	const uint64_t user_varying_mask =
		~((1ull << VARYING_SLOT_VAR0) - 1ull);
	uint64_t input_mask =
		ctx->nir->info.inputs_read & user_varying_mask;
	uint64_t output_mask =
		ctx->nir->info.outputs_written & user_varying_mask;

	for (uint32_t slot = 0; slot < 64; slot++) {
		if (input_mask & (1ull << slot)) {
			input_semantics[num_input_semantics] =
				(slot & 0xffu) |
				((num_input_semantics & 0x1fu) << 8u);
			num_input_semantics++;
		}
		if (output_mask & (1ull << slot)) {
			output_semantics[num_output_semantics] =
				(slot & 0xffu) |
				((num_output_semantics & 0x1fu) << 8u);
			num_output_semantics++;
		}
	}

	if (ctx->stage == MESA_SHADER_TESS_CTRL) {
		const uint32_t checksum = 0;
		const uint32_t stage_value =
			S_028B54_LS_EN(V_028B54_LS_STAGE_ON) |
			S_028B54_HS_EN(V_028B54_HS_STAGE_ON) |
			S_028B54_DYNAMIC_HS(1) |
			S_028B54_HS_W32_EN(ctx->rinfo->wave_size == 32);
		const AgcShaderSpecials specials = {
			.ge_cntl = {AGC_REG_GE_CNTL, 0},
			.vgt_shader_stages_en =
				{AGC_REG_VGT_SHADER_STAGES_EN, stage_value},
			.vgt_gs_out_prim_type =
				{AGC_REG_VGT_GS_OUT_PRIM_TYPE, 0},
			.ge_user_vgpr_en = {AGC_REG_GE_USER_VGPR_EN, 0},
		};
		const struct ac_shader_config* front_config =
			ctx->front_config ? ctx->front_config : ctx->config;
		const AgcRegEntry front_regs[] = {
			{AGC_SPI_SHADER_PGM_CHKSUM_HS, checksum},
			{AGC_SPI_SHADER_PGM_CHKSUM_HS, checksum},
			{AGC_SPI_SHADER_PGM_RSRC1_HS, front_config->rsrc1},
			{AGC_SPI_SHADER_PGM_RSRC2_HS, front_config->rsrc2},
		};
		AgcRegEntry back_regs[24 + MAX_SETS];
		uint32_t num_back_regs = 0;
		const uint32_t user_data_base_reg =
			(ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2;
		back_regs[num_back_regs++] = (AgcRegEntry){
			AGC_REG_SPI_SHADER_USER_DATA_ADDR_LO_HS,
			OPENAGC_RING_OFFSETS_LO_PLACEHOLDER};
		back_regs[num_back_regs++] = (AgcRegEntry){
			AGC_REG_SPI_SHADER_USER_DATA_ADDR_HI_HS,
			OPENAGC_RING_OFFSETS_HI_PLACEHOLDER};
		const int layout_sgpr = ctx->rargs->user_sgprs_locs
			.shader_data[AC_UD_TCS_OFFCHIP_LAYOUT].sgpr_idx;
		if (layout_sgpr >= 0) {
			back_regs[num_back_regs++] = (AgcRegEntry){
				user_data_base_reg + (uint32_t)layout_sgpr,
				OPENAGC_TCS_OFFCHIP_LAYOUT_PLACEHOLDER};
		}
		const int next_stage_pc_sgpr = ctx->rargs->user_sgprs_locs
			.shader_data[AC_UD_NEXT_STAGE_PC].sgpr_idx;
		if (next_stage_pc_sgpr < 0)
			fatal("RADV did not allocate the HS continuation-PC SGPR");
		back_regs[num_back_regs++] = (AgcRegEntry){
			user_data_base_reg + (uint32_t)next_stage_pc_sgpr,
			OPENAGC_NEXT_STAGE_PC_PLACEHOLDER};
		const struct radv_shader_info* vertex_info =
			ctx->front_rinfo ? ctx->front_rinfo : ctx->rinfo;
		const int vb_desc_sgpr = ctx->rargs->user_sgprs_locs
			.shader_data[AC_UD_VS_VERTEX_BUFFERS].sgpr_idx;
		if (vertex_info->vs.vb_desc_usage_mask) {
			if (vb_desc_sgpr < 0)
				fatal("RADV did not allocate the HS vertex-buffer table SGPR");
			back_regs[num_back_regs++] = (AgcRegEntry){
				user_data_base_reg + (uint32_t)vb_desc_sgpr,
				OPENAGC_VERTEX_BUFFER_TABLE_PLACEHOLDER};
		}
		for (uint32_t set = 0; set < MAX_SETS; ++set) {
			if (!(ctx->rargs->user_sgprs_locs.descriptor_sets_enabled &
			      (1u << set)))
				continue;
			const int desc_sgpr = ctx->rargs->user_sgprs_locs
				.descriptor_sets[set].sgpr_idx;
			if (desc_sgpr < 0)
				fatalf("RADV enabled HS descriptor set %u without a user SGPR",
				       set);
			const uint32_t desc_reg =
				user_data_base_reg + (uint32_t)desc_sgpr;
			back_regs[num_back_regs++] = (AgcRegEntry){
				desc_reg, OPENAGC_DESCRIPTOR_SET_PLACEHOLDER(set)};
			fprintf(stderr,
			    "[psbc] HS descriptor set %u: user_sgpr=%d sh_reg=0x%x\n",
			    set, desc_sgpr, desc_reg);
		}
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_CHKSUM_HS, checksum};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_CHKSUM_HS, checksum};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_RSRC1_HS, ctx->config->rsrc1};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_RSRC2_HS, ctx->config->rsrc2};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_RSRC3_HS, 0x003fffffu};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_RSRC4_HS, 0x0000ffffu};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_LO_HS, 0};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_HI_HS, 0};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_LO_LS, 0};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_HI_LS, 0};
		const AgcRegEntry hs_cx_regs[] = {
			{AGC_REG_VGT_LS_HS_CONFIG,
			 ctx->tess_patches |
			 (ctx->tess_control_points << 8) |
			 (ctx->tess_output_points << 14)},
		};
		if (!front_code || !front_code_dw)
			fatal("tess-ctrl requires an executable VS front stage");
		fprintf(stderr, "[psbc] HS executable stages: separate LS-front + HS-back\n");
		write_shader_record(
			ctx->front_output, (uint8_t)kAgcShaderBinaryTypeHsFront,
			front_regs, ARRAY_SIZE(front_regs), NULL, 0, &specials,
			NULL, 0, NULL, 0,
			(const uint8_t*)front_code, front_code_dw * sizeof(uint32_t));
		write_shader_record(
			ctx->output, (uint8_t)kAgcShaderBinaryTypeHsBack,
			back_regs, num_back_regs,
			hs_cx_regs, ARRAY_SIZE(hs_cx_regs), &specials,
			input_semantics, num_input_semantics,
			output_semantics, num_output_semantics,
			(const uint8_t*)final_code, code_size);
	} else if (ctx->ngg) {
		const uint32_t checksum = 0;
		const uint32_t stage_value =
			S_028B54_ES_EN(tess_nir
				? V_028B54_ES_STAGE_DS : V_028B54_ES_STAGE_REAL) |
			S_028B54_GS_EN(ctx->stage == MESA_SHADER_GEOMETRY) |
			S_028B54_PRIMGEN_EN(1) |
			S_028B54_MAX_PRIMGRP_IN_WAVE(2) |
			S_028B54_GS_W32_EN(ctx->rinfo->wave_size == 32) |
			S_028B54_VS_W32_EN(ctx->rinfo->wave_size == 32) |
			S_028B54_NGG_WAVE_ID_EN(ctx->rinfo->ngg_wave_id_en) |
			S_028B54_PRIMGEN_PASSTHRU_EN(
			    ctx->rinfo->is_ngg_passthrough);
		uint32_t vert_grp_size = ctx->rinfo->ngg_info.hw_max_esverts;
		/* The tessellator supplies DS vertices to NGG dynamically. Mesa requires
		 * GE_CNTL.VERT_GRP_SIZE=0 for every tessellation pipeline; using ACO's
		 * generic ES group size can form an invalid GFX10 launch group. */
		if (tess_nir)
			vert_grp_size = 0u;
		/* GFX10 GE allocation checks happen after reserving a complete GS
		 * primitive. For non-tessellation NGG, Mesa therefore programs five
		 * fewer vertices than VGT_GS_ONCHIP_CNTL unless grouping is disabled
		 * with 256. gfx1013 is a GFX10 target and requires the same rule. */
		if (ctx->gfx_level == GFX10 && !tess_nir &&
		    vert_grp_size != 256u && vert_grp_size > 5u)
			vert_grp_size -= 5u;
		const uint32_t ge_cntl =
			S_03096C_PRIM_GRP_SIZE_GFX10(
			    ctx->rinfo->ngg_info.max_gsprims) |
			S_03096C_VERT_GRP_SIZE(vert_grp_size);
		if (tess_nir) {
			uint32_t tess_type = 1u;
			if (tess_nir->info.tess._primitive_mode == TESS_PRIMITIVE_ISOLINES)
				tess_type = 0u;
			else if (tess_nir->info.tess._primitive_mode == TESS_PRIMITIVE_QUADS)
				tess_type = 2u;
			uint32_t partitioning = 0u;
			if (tess_nir->info.tess.spacing == TESS_SPACING_FRACTIONAL_ODD)
				partitioning = 2u;
			else if (tess_nir->info.tess.spacing == TESS_SPACING_FRACTIONAL_EVEN)
				partitioning = 3u;
			uint32_t topology = tess_nir->info.tess.point_mode ? 0u :
				(tess_nir->info.tess._primitive_mode == TESS_PRIMITIVE_ISOLINES
				 ? 1u : (tess_nir->info.tess.ccw ? 3u : 2u));
			cx_regs[num_cx_regs++] = (AgcRegEntry){
				AGC_REG_VGT_HOS_MAX_TESS_LEVEL, 0x42800000u};
			cx_regs[num_cx_regs++] = (AgcRegEntry){
				AGC_REG_VGT_HOS_MIN_TESS_LEVEL, 0};
			cx_regs[num_cx_regs++] = (AgcRegEntry){
				AGC_REG_VGT_LS_HS_CONFIG,
				ctx->tess_patches |
				(ctx->tess_control_points << 8) |
				(ctx->tess_output_points << 14)};
			cx_regs[num_cx_regs++] = (AgcRegEntry){
				AGC_REG_VGT_TF_PARAM,
				tess_type | (partitioning << 2) | (topology << 5)};
		}

		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_SPI_SHADER_IDX_FORMAT,
			S_028708_IDX0_EXPORT_FORMAT(
			    V_028708_SPI_SHADER_1COMP)};
		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_GE_MAX_OUTPUT_PER_SUBGROUP,
			S_0287FC_MAX_VERTS_PER_SUBGROUP(
			    ctx->rinfo->ngg_info.max_out_verts)};
		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_GE_NGG_SUBGRP_CNTL,
			S_028B4C_PRIM_AMP_FACTOR(
			    ctx->rinfo->ngg_info.prim_amp_factor) |
			S_028B4C_THDS_PER_SUBGRP(0)};
		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_VGT_GS_ONCHIP_CNTL,
			S_028A44_ES_VERTS_PER_SUBGRP(
			    ctx->rinfo->ngg_info.hw_max_esverts) |
			S_028A44_GS_PRIMS_PER_SUBGRP(
			    ctx->rinfo->ngg_info.max_gsprims) |
			S_028A44_GS_INST_PRIMS_IN_SUBGRP(
			    ctx->rinfo->ngg_info.max_gsprims)};
		const uint32_t gs_num_invocations =
			ctx->stage == MESA_SHADER_GEOMETRY
				? MAX2(ctx->rinfo->gs.invocations, 1u) : 1u;
		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_VGT_GS_INSTANCE_CNT,
			S_028B90_CNT(MIN2(gs_num_invocations, 127u)) |
			S_028B90_ENABLE(gs_num_invocations > 1u) |
			S_028B90_EN_MAX_VERT_OUT_PER_GS_INSTANCE(
			    ctx->rinfo->ngg_info.max_vert_out_per_gs_instance)};
		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_VGT_GS_MAX_VERT_OUT,
			ctx->rinfo->gs.vertices_out};
		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_VGT_PRIMITIVEID_EN,
			S_028A84_NGG_DISABLE_PROVOK_REUSE(
			    ctx->rinfo->outinfo.export_prim_id)};
		cx_regs[num_cx_regs++] = (AgcRegEntry){
			AGC_REG_VGT_ESGS_RING_ITEMSIZE,
			/* GFX9+ uses this register only to generate packed GS input
			 * offsets. The separately compiled GS multiplies those ordinal
			 * offsets by AC_UD_VGT_ESGS_RING_ITEMSIZE itself. */
			ctx->stage == MESA_SHADER_GEOMETRY ? 1u
			    : ctx->rinfo->ngg_info.vgt_esgs_ring_itemsize};

		uint32_t output_prim_type = 2u;
		if (ctx->stage == MESA_SHADER_GEOMETRY) {
			switch (ctx->gs_output_prim) {
			case MESA_PRIM_POINTS:
				output_prim_type = 0u;
				break;
			case MESA_PRIM_LINE_STRIP:
				output_prim_type = 1u;
				break;
			case MESA_PRIM_TRIANGLE_STRIP:
				output_prim_type = 2u;
				break;
			default:
				fatalf("unsupported geometry output primitive %u",
				       ctx->gs_output_prim);
			}
		}
		const AgcShaderSpecials specials = {
			.ge_cntl =
				{AGC_REG_GE_CNTL, ge_cntl},
			.vgt_shader_stages_en =
				{AGC_REG_VGT_SHADER_STAGES_EN, stage_value},
			.vgt_gs_out_prim_type =
				{AGC_REG_VGT_GS_OUT_PRIM_TYPE, output_prim_type},
			.ge_user_vgpr_en =
				{AGC_REG_GE_USER_VGPR_EN, 0u},
		};
		const struct ac_shader_config* front_config =
			ctx->front_config ? ctx->front_config : ctx->config;
		const AgcRegEntry front_regs[] = {
			{AGC_SPI_SHADER_PGM_CHKSUM_GS, checksum},
			{AGC_SPI_SHADER_PGM_CHKSUM_GS, checksum},
			{AGC_SPI_SHADER_PGM_RSRC1_GS, front_config->rsrc1},
			{AGC_SPI_SHADER_PGM_RSRC2_GS, front_config->rsrc2},
		};
		const int ngg_lds_layout_sgpr =
			ctx->rargs->user_sgprs_locs.shader_data[AC_UD_NGG_LDS_LAYOUT].sgpr_idx;
		if (ngg_lds_layout_sgpr < 0) {
			fatalf("RADV did not allocate the required NGG LDS layout user SGPR");
		}
		const uint32_t ngg_lds_layout_reg =
			((ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2) +
			(uint32_t)ngg_lds_layout_sgpr;
		const uint32_t ngg_lds_layout =
			ctx->rinfo->ngg_info.esgs_ring_size & 0xffffu;
		fprintf(stderr,
		    "[psbc] NGG LDS layout: user_sgpr=%d sh_reg=0x%x gs_out_vertex_base=%u\n",
		    ngg_lds_layout_sgpr, ngg_lds_layout_reg, ngg_lds_layout);

		AgcRegEntry back_regs[24 + MAX_SETS];
		uint32_t num_back_regs = 0;
		if (tess_nir) {
			/* GFX9+ merged shaders receive the preserved ring descriptor
			 * pointer in system s0:s1 through the dedicated address pair;
			 * ordinary GS user-data registers begin at merged-wave s8. */
			back_regs[num_back_regs++] = (AgcRegEntry){
				AGC_REG_SPI_SHADER_USER_DATA_ADDR_LO_GS,
				OPENAGC_RING_OFFSETS_LO_PLACEHOLDER};
			back_regs[num_back_regs++] = (AgcRegEntry){
				AGC_REG_SPI_SHADER_USER_DATA_ADDR_HI_GS,
				OPENAGC_RING_OFFSETS_HI_PLACEHOLDER};
			const int layout_sgpr =
				ctx->rargs->user_sgprs_locs
					.shader_data[AC_UD_TCS_OFFCHIP_LAYOUT].sgpr_idx;
			if (layout_sgpr < 0) {
				fatalf("RADV did not allocate the TES offchip-layout user SGPR");
			}
			back_regs[num_back_regs++] = (AgcRegEntry){
				((ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2) +
					(uint32_t)layout_sgpr,
				OPENAGC_TCS_OFFCHIP_LAYOUT_PLACEHOLDER};
		}
		back_regs[num_back_regs++] =
			(AgcRegEntry){ngg_lds_layout_reg, ngg_lds_layout};
		const int ngg_state_sgpr =
			ctx->rargs->user_sgprs_locs.shader_data[AC_UD_NGG_STATE].sgpr_idx;
		if (ngg_state_sgpr >= 0) {
			const uint32_t ngg_state_reg =
				((ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2) +
				(uint32_t)ngg_state_sgpr;
			/* Query and dynamic-topology bits are disabled by default. */
			back_regs[num_back_regs++] =
				(AgcRegEntry){ngg_state_reg, 0};
		}
		const int esgs_itemsize_sgpr =
			ctx->rargs->user_sgprs_locs
				.shader_data[AC_UD_VGT_ESGS_RING_ITEMSIZE].sgpr_idx;
		if (esgs_itemsize_sgpr >= 0) {
			back_regs[num_back_regs++] = (AgcRegEntry){
				((ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2) +
					(uint32_t)esgs_itemsize_sgpr,
				ctx->rinfo->ngg_info.vgt_esgs_ring_itemsize};
		}
		const int next_stage_pc_sgpr =
			ctx->rargs->user_sgprs_locs
				.shader_data[AC_UD_NEXT_STAGE_PC].sgpr_idx;
		if (next_stage_pc_sgpr >= 0) {
			back_regs[num_back_regs++] = (AgcRegEntry){
				((ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2) +
					(uint32_t)next_stage_pc_sgpr,
				OPENAGC_NEXT_STAGE_PC_PLACEHOLDER};
		}
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_CHKSUM_GS, checksum};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_CHKSUM_GS, checksum};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_RSRC1_GS, ctx->config->rsrc1};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_RSRC2_GS, ctx->config->rsrc2};
		/* ACO has no physical-device CU mask. Match the hardware-validated
		 * PS5 gfx1013 launch state: all CU banks enabled, maximum wave count,
		 * and topology-dependent late allocation disabled. */
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_RSRC3_GS, 0x003fffffu};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_RSRC4_GS, 0x0000ffffu};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_LO_GS, 0};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_REG_SPI_SHADER_PGM_LO_GS + 1u, 0};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_LO_ES, 0};
		back_regs[num_back_regs++] =
			(AgcRegEntry){AGC_SPI_SHADER_PGM_LO_ES + 1u, 0};

		const uint32_t user_data_base_reg =
			(ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2;
		const int vb_desc_sgpr =
			ctx->rargs->user_sgprs_locs
				.shader_data[AC_UD_VS_VERTEX_BUFFERS].sgpr_idx;
		if (ctx->rinfo->vs.vb_desc_usage_mask) {
			if (vb_desc_sgpr < 0)
				fatalf("RADV did not allocate the vertex-buffer table SGPR");
			const uint32_t vb_desc_reg =
				user_data_base_reg + (uint32_t)vb_desc_sgpr;
			back_regs[num_back_regs++] = (AgcRegEntry){
				vb_desc_reg, OPENAGC_VERTEX_BUFFER_TABLE_PLACEHOLDER};
			fprintf(stderr,
			    "[psbc] Vertex buffer table: user_sgpr=%d sh_reg=0x%x bindings=0x%x\n",
			    vb_desc_sgpr, vb_desc_reg,
			    ctx->rinfo->vs.vb_desc_usage_mask);
		}
		for (uint32_t set = 0; set < MAX_SETS; ++set) {
			if (!(ctx->rargs->user_sgprs_locs.descriptor_sets_enabled &
			      (1u << set)))
				continue;
			const int desc_sgpr = ctx->rargs->user_sgprs_locs
				.descriptor_sets[set].sgpr_idx;
			if (desc_sgpr < 0)
				fatalf("RADV enabled NGG descriptor set %u without a user SGPR",
				       set);
			const uint32_t desc_reg =
				user_data_base_reg + (uint32_t)desc_sgpr;
			back_regs[num_back_regs++] = (AgcRegEntry){
				desc_reg, OPENAGC_DESCRIPTOR_SET_PLACEHOLDER(set)};
			fprintf(stderr,
			    "[psbc] NGG descriptor set %u: user_sgpr=%d sh_reg=0x%x\n",
			    set, desc_sgpr, desc_reg);
		}
		const int base_vertex_sgpr =
			ctx->rargs->user_sgprs_locs
				.shader_data[AC_UD_VS_BASE_VERTEX_START_INSTANCE].sgpr_idx;
		if (base_vertex_sgpr >= 0) {
			back_regs[num_back_regs++] = (AgcRegEntry){
				user_data_base_reg + (uint32_t)base_vertex_sgpr, 0};
		}
		const uint32_t end_program = 0xbf810000u;
		const bool separate_halves = front_code && front_code_dw;
		const uint8_t* front_record_code = separate_halves
			? (const uint8_t*)front_code : (const uint8_t*)final_code;
		const uint32_t front_record_code_size = separate_halves
			? front_code_dw * sizeof(uint32_t) : code_size;
		const uint8_t* back_record_code = separate_halves
			? (const uint8_t*)final_code : (const uint8_t*)&end_program;
		const uint32_t back_record_code_size = separate_halves
			? code_size : sizeof(end_program);

		fprintf(stderr, separate_halves
		    ? "[psbc] NGG executable stages: separate ES-front + GS-back\n"
		    : "[psbc] NGG executable stage: ES-front\n");

		write_shader_record(
			ctx->front_output,
			(uint8_t)kAgcShaderBinaryTypeGsFront,
			front_regs, ARRAY_SIZE(front_regs),
			NULL, 0, &specials,
			NULL, 0, NULL, 0,
			front_record_code, front_record_code_size);
		write_shader_record(
			ctx->output,
			(uint8_t)kAgcShaderBinaryTypeGsBack,
			back_regs, num_back_regs,
			cx_regs, num_cx_regs, &specials,
			input_semantics, num_input_semantics,
			output_semantics, num_output_semantics,
			back_record_code, back_record_code_size);
	} else {
		AgcRegEntry sh_regs[8 + MAX_SETS];
		uint32_t num_sh_regs = 0;
		sh_regs[num_sh_regs++] =
			(AgcRegEntry){sh_pgm_lo_reg(ctx->stage), 0};
		sh_regs[num_sh_regs++] =
			(AgcRegEntry){sh_pgm_hi_reg(ctx->stage), 0};
		sh_regs[num_sh_regs++] =
			(AgcRegEntry){
			    sh_rsrc1_reg(ctx->stage), ctx->config->rsrc1};
		sh_regs[num_sh_regs++] =
			(AgcRegEntry){
			    sh_rsrc2_reg(ctx->stage), ctx->config->rsrc2};
		if (ctx->gfx_level >= GFX10) {
			/* Physical CU masks and wave limits are not produced by ACO.
			 * Match Mesa's conservative graphics launch state. */
			const uint32_t rsrc3 = ctx->stage == MESA_SHADER_FRAGMENT
				? 0x003fffffu
				: ctx->config->rsrc3;
			sh_regs[num_sh_regs++] =
				(AgcRegEntry){sh_rsrc3_reg(ctx->stage), rsrc3};
		}

		const uint32_t user_data_base_reg =
			(ctx->rinfo->user_data_0 - SI_SH_REG_OFFSET) >> 2;
		for (uint32_t set = 0; set < MAX_SETS; set++) {
			if (!(ctx->rargs->user_sgprs_locs.descriptor_sets_enabled &
			      (1u << set)))
				continue;
			const int desc_sgpr =
				ctx->rargs->user_sgprs_locs.descriptor_sets[set].sgpr_idx;
			if (desc_sgpr < 0)
				fatalf("RADV enabled descriptor set %u without a user SGPR", set);
			const uint32_t desc_reg =
				user_data_base_reg + (uint32_t)desc_sgpr;
			sh_regs[num_sh_regs++] = (AgcRegEntry){
				desc_reg, OPENAGC_DESCRIPTOR_SET_PLACEHOLDER(set)};
			fprintf(stderr,
			    "[psbc] Descriptor set %u: user_sgpr=%d sh_reg=0x%x\n",
			    set, desc_sgpr, desc_reg);
		}

		write_shader_record(
			ctx->output, (uint8_t)agcshtype(ctx->stage),
			sh_regs, num_sh_regs,
			cx_regs, num_cx_regs, NULL,
			input_semantics, num_input_semantics,
			output_semantics, num_output_semantics,
			(const uint8_t*)final_code, code_size);
	}

	free(final_code);
}

static void add_user_sgpr(OpenAgcPsbcMetadata* metadata,
                          OpenAgcPsbcUserSgprKind kind, uint32_t index,
                          uint32_t register_offset, uint32_t dword_count)
{
	if (metadata->user_sgpr_count >= OPENAGC_PSBC_MAX_USER_SGPRS)
		return;
	OpenAgcPsbcUserSgpr* entry =
		&metadata->user_sgprs[metadata->user_sgpr_count++];
	entry->kind = kind;
	entry->index = index;
	entry->register_offset = register_offset;
	entry->dword_count = dword_count;
}

static uint64_t reflection_hash_bytes(
    uint64_t hash, const void* data, size_t size)
{
	const uint8_t* bytes = data;
	for (size_t i = 0; i < size; ++i) {
		hash ^= bytes[i];
		hash *= UINT64_C(1099511628211);
	}
	return hash;
}

/* This is deliberately the same byte order as OpenAGC's v3 reflection
 * validator: metadata is a portable sidecar, not a native-memory hash. */
static uint64_t reflection_hash_u32_le(uint64_t hash, uint32_t value)
{
	const uint8_t bytes[4] = {
		(uint8_t)(value >> 0u), (uint8_t)(value >> 8u),
		(uint8_t)(value >> 16u), (uint8_t)(value >> 24u),
	};

	return reflection_hash_bytes(hash, bytes, sizeof(bytes));
}

static AgcShaderStage reflection_stage(mesa_shader_stage stage)
{
	switch (stage) {
	case MESA_SHADER_VERTEX: return kAgcShaderStageVs;
	case MESA_SHADER_TESS_CTRL: return kAgcShaderStageHs;
	case MESA_SHADER_TESS_EVAL: return kAgcShaderStageDs;
	case MESA_SHADER_GEOMETRY: return kAgcShaderStageGs;
	case MESA_SHADER_FRAGMENT: return kAgcShaderStagePs;
	case MESA_SHADER_COMPUTE: return kAgcShaderStageCs;
	default: return kAgcShaderStageCount;
	}
}

static AgcShaderPrimitiveTopology reflection_primitive(enum mesa_prim primitive)
{
	switch (primitive) {
	case MESA_PRIM_POINTS: return AGC_SHADER_PRIMITIVE_POINTS;
	case MESA_PRIM_LINES: return AGC_SHADER_PRIMITIVE_LINES;
	case MESA_PRIM_LINE_STRIP: return AGC_SHADER_PRIMITIVE_LINE_STRIP;
	case MESA_PRIM_TRIANGLES: return AGC_SHADER_PRIMITIVE_TRIANGLES;
	case MESA_PRIM_TRIANGLE_STRIP:
		return AGC_SHADER_PRIMITIVE_TRIANGLE_STRIP;
	case MESA_PRIM_LINES_ADJACENCY:
		return AGC_SHADER_PRIMITIVE_LINES_ADJACENCY;
	case MESA_PRIM_TRIANGLES_ADJACENCY:
		return AGC_SHADER_PRIMITIVE_TRIANGLES_ADJACENCY;
	default: return AGC_SHADER_PRIMITIVE_UNDEFINED;
	}
}

static uint32_t reflection_vertex_component_mask(
    OpenAgcPsbcVertexFormat format)
{
	switch (format) {
	case OPENAGC_PSBC_VERTEX_FORMAT_R32_SFLOAT:
		return 0x1u;
	case OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT:
	case OPENAGC_PSBC_VERTEX_FORMAT_R16G16_SFLOAT:
		return 0x3u;
	case OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT:
		return 0x7u;
	default:
		return 0xfu;
	}
}

static AgcShaderComponentClass reflection_component_class(
    const nir_shader* nir, uint32_t location,
    OpenAgcPsbcColorExportFormat format)
{
	/* A pipeline-forced packed integer export is authoritative. Late NIR
	 * lowering may represent its transport variable as float even though the
	 * Vulkan fragment output and SPI export remain integer typed. */
	if (format == OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR)
		return AGC_SHADER_COMPONENT_UINT;
	if (format == OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR)
		return AGC_SHADER_COMPONENT_SINT;
	nir_foreach_shader_out_variable(variable, nir) {
		if (variable->data.location != FRAG_RESULT_DATA0 + location)
			continue;
		switch (glsl_get_base_type(glsl_without_array(variable->type))) {
		case GLSL_TYPE_UINT:
			return AGC_SHADER_COMPONENT_UINT;
		case GLSL_TYPE_INT:
			return AGC_SHADER_COMPONENT_SINT;
		default:
			return AGC_SHADER_COMPONENT_FLOAT_OR_NORMALIZED;
		}
	}
	return AGC_SHADER_COMPONENT_FLOAT_OR_NORMALIZED;
}

static uint32_t reflection_descriptor_access(const nir_shader *nir,
    const OpenAgcPsbcDescriptorBinding *binding)
{
    uint32_t access = 0u;

    if (binding->type != OPENAGC_PSBC_DESCRIPTOR_STORAGE_IMAGE &&
        binding->type != OPENAGC_PSBC_DESCRIPTOR_STORAGE_TEXEL_BUFFER &&
        binding->type != OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER)
        return AGC_SHADER_DESCRIPTOR_ACCESS_READ_BIT;
    nir_foreach_variable_with_modes(variable, nir,
            nir_var_uniform | nir_var_mem_ssbo | nir_var_image) {
        if (variable->data.descriptor_set != binding->set ||
            variable->data.binding != binding->binding)
            continue;
        if ((variable->data.access & ACCESS_NON_READABLE) == 0u)
            access |= AGC_SHADER_DESCRIPTOR_ACCESS_READ_BIT;
        if ((variable->data.access & ACCESS_NON_WRITEABLE) == 0u)
            access |= AGC_SHADER_DESCRIPTOR_ACCESS_WRITE_BIT;
    }
    return access != 0u ? access : AGC_SHADER_DESCRIPTOR_ACCESS_READ_BIT |
        AGC_SHADER_DESCRIPTOR_ACCESS_WRITE_BIT;
}

static void fill_output_metadata(
    const OpenAgcPsbcPipelineContext* pipeline,
    const PsbcLayoutStorage* layout_storage,
    const struct radv_shader_info* info,
    const struct radv_shader_info* front_info,
    const struct ac_shader_config* config,
    const struct radv_shader_args* args,
    const nir_shader* nir, const nir_shader* front_nir,
    const AgcShaderComponentClass* color_component_classes,
    const CmdOptions* opts, OpenAgcPsbcOutput* output,
    uint32_t tess_control_points, uint32_t tess_patches)
{
	OpenAgcPsbcMetadata* metadata = &output->metadata;
	metadata->struct_size = sizeof(*metadata);
	metadata->version = AGC_SHADER_REFLECTION_VERSION;
	metadata->stage = reflection_stage(nir->info.stage);
	metadata->front_stage = kAgcShaderStageCount;
	metadata->compiler_api_version = AGC_SHADER_COMPILER_API_VERSION;
	metadata->address32_hi = opts->api_info->address32_hi;
	metadata->wave_size = info->wave_size;
	metadata->hash_algorithm = AGC_SHADER_HASH_FNV1A64;
	const uint64_t user_varying_mask =
		~((UINT64_C(1) << VARYING_SLOT_VAR0) - UINT64_C(1));
	metadata->stage_input_mask = nir->info.inputs_read & user_varying_mask;
	metadata->stage_output_mask =
		nir->info.outputs_written & user_varying_mask;
	metadata->patch_input_mask = nir->info.patch_inputs_read;
	metadata->patch_output_mask = nir->info.patch_outputs_written;
	if (output->front_shader.data) {
		const nir_shader* reflected_front = front_nir ? front_nir : nir;
		metadata->front_stage = reflection_stage(reflected_front->info.stage);
		metadata->front_stage_input_mask =
			reflected_front->info.inputs_read & user_varying_mask;
		metadata->front_stage_output_mask =
			reflected_front->info.outputs_written & user_varying_mask;
		metadata->front_patch_input_mask =
			reflected_front->info.patch_inputs_read;
		metadata->front_patch_output_mask =
			reflected_front->info.patch_outputs_written;
	}
	metadata->scratch_bytes_per_wave = config->scratch_bytes_per_wave;
	metadata->lds_size = info->nir_shared_size;
	metadata->push_constant_alignment = 4u;
	if (opts->entrypoint)
		memcpy(metadata->entry_point, opts->entrypoint,
		       strlen(opts->entrypoint) + 1u);
	if (info->is_ngg)
		metadata->flags |= AGC_SHADER_REFLECTION_NGG_BIT;
	if (front_info)
		metadata->flags |= AGC_SHADER_REFLECTION_FUSED_STAGE_BIT;
	if (pipeline && pipeline->dual_source_blend &&
	    nir->info.stage == MESA_SHADER_FRAGMENT)
		metadata->flags |= AGC_SHADER_REFLECTION_DUAL_SOURCE_EXPORT_BIT;
	if (pipeline && pipeline->alpha_to_one &&
	    nir->info.stage == MESA_SHADER_FRAGMENT)
		metadata->flags |= AGC_SHADER_REFLECTION_ALPHA_TO_ONE_BIT;
	metadata->push_constant_size = info->push_constant_size;
	metadata->inline_push_constant_mask = info->inline_push_constant_mask;
	if (metadata->push_constant_size != 0u) {
		AgcShaderPushConstantRange* range =
			&metadata->push_constant_ranges[0];
		metadata->push_constant_range_count = 1u;
		range->size = metadata->push_constant_size;
		range->alignment = metadata->push_constant_alignment;
		range->stage_mask = 1u << metadata->stage;
	}
	if (nir->info.stage == MESA_SHADER_FRAGMENT) {
		const uint32_t rasterization_samples = pipeline &&
			pipeline->rasterization_samples ?
			pipeline->rasterization_samples : 1u;
		const uint32_t requested_samples = pipeline &&
			pipeline->pixel_shader_sample_count ?
			pipeline->pixel_shader_sample_count : 1u;
		metadata->pixel_shader_sample_count =
			info->ps.uses_sample_shading ? rasterization_samples :
			requested_samples;
		if (info->ps.writes_z)
			metadata->flags |= AGC_SHADER_REFLECTION_WRITES_DEPTH_BIT;
		if (info->ps.writes_stencil)
			metadata->flags |= AGC_SHADER_REFLECTION_WRITES_STENCIL_BIT;
		/* Pipeline-forced sample shading is just as real as a shader that
		 * reads a sample builtin. Reflection must describe the compiled
		 * iteration rate so the runtime can validate the pipeline contract. */
		if (metadata->pixel_shader_sample_count > 1u)
			metadata->flags |= AGC_SHADER_REFLECTION_USES_SAMPLE_SHADING_BIT;
		for (uint32_t i = 0; i < AGC_SHADER_MAX_COLOR_EXPORTS; ++i) {
			const uint32_t write_mask =
				(info->ps.colors_written >> (i * 4u)) & 0xfu;
			if (write_mask != 0u)
				metadata->color_export_count = i + 1u;
			metadata->color_exports[i].location = i;
			metadata->color_exports[i].format =
				(OpenAgcPsbcColorExportFormat)
				((info->ps.spi_shader_col_format >> (i * 4u)) & 0xfu);
			metadata->color_exports[i].component_class =
				metadata->color_exports[i].format ==
					OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR ?
					AGC_SHADER_COMPONENT_UINT :
				metadata->color_exports[i].format ==
					OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR ?
					AGC_SHADER_COMPONENT_SINT :
					color_component_classes[i];
			metadata->color_exports[i].write_mask = write_mask;
		}
	}
	if (nir->info.stage == MESA_SHADER_COMPUTE) {
		metadata->local_size_x = nir->info.workgroup_size[0];
		metadata->local_size_y = nir->info.workgroup_size[1];
		metadata->local_size_z = nir->info.workgroup_size[2];
	}
	if (nir->info.stage == MESA_SHADER_GEOMETRY) {
		metadata->geometry_input_primitive =
			reflection_primitive(nir->info.gs.input_primitive);
		metadata->geometry_output_primitive =
			reflection_primitive(nir->info.gs.output_primitive);
		metadata->geometry_vertices_in = nir->info.gs.vertices_in;
		metadata->geometry_vertices_out = nir->info.gs.vertices_out;
		metadata->geometry_invocations = nir->info.gs.invocations;
	}
	const struct radv_shader_info* vertex_info =
		nir->info.stage == MESA_SHADER_VERTEX ? info :
		(front_nir && front_nir->info.stage == MESA_SHADER_VERTEX ?
		 front_info : NULL);
	metadata->vertex_descriptors_per_attribute =
		vertex_info && vertex_info->vs.use_per_attribute_vb_descs;
	if (vertex_info && pipeline) {
		metadata->vertex_input_count = pipeline->vertex_attribute_count;
		for (uint32_t i = 0; i < pipeline->vertex_attribute_count; ++i) {
			metadata->vertex_inputs[i] = pipeline->vertex_attributes[i];
			metadata->vertex_inputs[i].component_mask =
				reflection_vertex_component_mask(
					pipeline->vertex_attributes[i].format);
		}
	}
	if (nir->info.stage == MESA_SHADER_TESS_CTRL) {
		metadata->tessellation_patch_count = tess_patches;
		metadata->tessellation_input_control_points = tess_control_points;
		metadata->tessellation_output_control_points =
			info->tcs.tcs_vertices_out;
		metadata->tessellation_vertex_output_count = front_info
			? front_info->vs.num_linked_outputs : 0u;
		metadata->tessellation_control_output_count =
			info->tcs.io_info.highest_remapped_vram_output;
		metadata->tessellation_lds_size = info->tcs.lds_size;
	} else if (nir->info.stage == MESA_SHADER_TESS_EVAL ||
	           (nir->info.stage == MESA_SHADER_GEOMETRY && front_nir &&
	            front_nir->info.stage == MESA_SHADER_TESS_EVAL)) {
		const struct radv_shader_info* tes_info =
			nir->info.stage == MESA_SHADER_TESS_EVAL ? info : front_info;
		metadata->tessellation_patch_count = tess_patches;
		metadata->tessellation_output_control_points =
			tes_info->tes.tcs_vertices_out;
		metadata->tessellation_primitive_mode =
			(uint32_t)tes_info->tes._primitive_mode;
		metadata->tessellation_reads_factors =
			tes_info->tes.reads_tess_factors;
		if (metadata->tessellation_reads_factors)
			metadata->flags |=
				AGC_SHADER_REFLECTION_READS_TESS_FACTORS_BIT;
	}
	if (output->shader.data) {
		const AgcShaderRecord* record = output->shader.data;
		metadata->shader_record_version = record->version;
		metadata->code_offset = (uint32_t)record->code;
		metadata->code_size = metadata->code_offset <= output->shader.size ?
			(uint32_t)(output->shader.size - metadata->code_offset) : 0;
	}
	metadata->code_hash = reflection_hash_bytes(
		UINT64_C(14695981039346656037), output->shader.data,
		output->shader.size);
	if (output->front_shader.data) {
		metadata->code_hash = reflection_hash_bytes(metadata->code_hash,
			output->front_shader.data, output->front_shader.size);
	}
	if (output->front_shader.data) {
		const AgcShaderRecord* record = output->front_shader.data;
		metadata->front_code_offset = (uint32_t)record->code;
		metadata->front_code_size =
			metadata->front_code_offset <= output->front_shader.size ?
			(uint32_t)(output->front_shader.size - metadata->front_code_offset) : 0;
	}

	if (pipeline) {
		for (uint32_t i = 0; i < pipeline->descriptor_binding_count; ++i) {
			if (metadata->descriptor_mapping_count >=
			    OPENAGC_PSBC_MAX_DESCRIPTOR_BINDINGS)
				break;
			const OpenAgcPsbcDescriptorBinding* source =
				&pipeline->descriptor_bindings[i];
			const struct radv_descriptor_set_binding_layout* binding =
				&layout_storage->sets[source->set].bindings[source->binding];
			OpenAgcPsbcDescriptorMapping* dest =
				&metadata->descriptor_mappings[metadata->descriptor_mapping_count++];
			dest->set = source->set;
			dest->binding = source->binding;
			dest->type = source->type;
			dest->array_size = source->array_size |
				reflection_descriptor_access(nir, source);
			dest->byte_offset = binding->offset;
			dest->byte_stride = binding->size;
		}
	}

	const uint32_t user_data_base =
		(info->user_data_0 - SI_SH_REG_OFFSET) >> 2;
	for (uint32_t set = 0; set < MAX_SETS; ++set) {
		if (!(args->user_sgprs_locs.descriptor_sets_enabled & (1u << set)))
			continue;
		const struct radv_userdata_info location =
			args->user_sgprs_locs.descriptor_sets[set];
		if (location.sgpr_idx >= 0)
			add_user_sgpr(metadata, OPENAGC_PSBC_USER_SGPR_DESCRIPTOR_SET,
			              set, user_data_base + (uint32_t)location.sgpr_idx,
			              location.num_sgprs);
	}
	struct radv_userdata_info location =
		args->user_sgprs_locs.shader_data[AC_UD_PUSH_CONSTANTS];
	if (location.sgpr_idx >= 0 && metadata->push_constant_size != 0u)
		add_user_sgpr(metadata, OPENAGC_PSBC_USER_SGPR_PUSH_CONSTANT_POINTER,
		              0, user_data_base + (uint32_t)location.sgpr_idx,
		              location.num_sgprs);
	location = args->user_sgprs_locs.shader_data[AC_UD_INDIRECT_DESCRIPTORS];
	if (location.sgpr_idx >= 0 &&
	    metadata->descriptor_mapping_count != 0u)
		add_user_sgpr(metadata,
		              OPENAGC_PSBC_USER_SGPR_INDIRECT_DESCRIPTOR_SETS, 0,
		              user_data_base + (uint32_t)location.sgpr_idx,
		              location.num_sgprs);
	else {
		uint32_t direct_set_mask = 0u;
		uint32_t write_index = 0u;
		for (uint32_t set = 0u; set < MAX_SETS; ++set) {
			const struct radv_userdata_info set_location =
				args->user_sgprs_locs.descriptor_sets[set];
			if ((args->user_sgprs_locs.descriptor_sets_enabled &
			     (1u << set)) != 0u && set_location.sgpr_idx >= 0)
				direct_set_mask |= 1u << set;
		}
		for (uint32_t read_index = 0u;
		     read_index < metadata->descriptor_mapping_count; ++read_index) {
			if ((direct_set_mask & (1u <<
			     metadata->descriptor_mappings[read_index].set)) == 0u)
				continue;
			if (write_index != read_index)
				metadata->descriptor_mappings[write_index] =
					metadata->descriptor_mappings[read_index];
			++write_index;
		}
		metadata->descriptor_mapping_count = write_index;
	}
	location = args->user_sgprs_locs.shader_data[AC_UD_INLINE_PUSH_CONSTANTS];
	if (location.sgpr_idx >= 0) {
		uint32_t dense_index = 0;
		for (uint32_t dword = 0; dword < 64; ++dword) {
			if (!(info->inline_push_constant_mask & (1ull << dword)))
				continue;
			add_user_sgpr(metadata, OPENAGC_PSBC_USER_SGPR_INLINE_PUSH_CONSTANT,
			              dword, user_data_base + (uint32_t)location.sgpr_idx +
			              dense_index++, 1);
		}
	}
	location = args->user_sgprs_locs.shader_data[AC_UD_VS_VERTEX_BUFFERS];
	if (location.sgpr_idx >= 0) {
		if (nir->info.stage == MESA_SHADER_COMPUTE)
			add_user_sgpr(metadata,
			              OPENAGC_PSBC_USER_SGPR_NUM_WORKGROUPS,
			              0, user_data_base + (uint32_t)location.sgpr_idx,
			              location.num_sgprs);
		else
			add_user_sgpr(metadata,
			              OPENAGC_PSBC_USER_SGPR_VERTEX_BUFFER_TABLE,
			              0, user_data_base + (uint32_t)location.sgpr_idx,
			              location.num_sgprs);
	}
	location = args->user_sgprs_locs.shader_data[
		AC_UD_VS_BASE_VERTEX_START_INSTANCE];
	if (location.sgpr_idx >= 0) {
		uint32_t register_offset = user_data_base + (uint32_t)location.sgpr_idx;
		if (args->ac.base_vertex.used)
			add_user_sgpr(metadata, OPENAGC_PSBC_USER_SGPR_BASE_VERTEX,
			              0, register_offset++, 1);
		if (args->ac.draw_id.used)
			add_user_sgpr(metadata, OPENAGC_PSBC_USER_SGPR_DRAW_INDEX,
			              0, register_offset++, 1);
		if (args->ac.start_instance.used)
			add_user_sgpr(metadata, OPENAGC_PSBC_USER_SGPR_START_INSTANCE,
			              0, register_offset, 1);
	}
	location = args->user_sgprs_locs.shader_data[AC_UD_VIEW_INDEX];
	if (location.sgpr_idx >= 0 &&
	    (info->uses_view_index ||
	     (front_info && front_info->uses_view_index)))
		add_user_sgpr(metadata, OPENAGC_PSBC_USER_SGPR_VIEW_INDEX, 0,
		              user_data_base + (uint32_t)location.sgpr_idx,
		              location.num_sgprs);
	for (uint32_t i = 0; i < metadata->user_sgpr_count; ++i) {
		switch (metadata->user_sgprs[i].kind) {
		case OPENAGC_PSBC_USER_SGPR_BASE_VERTEX:
			metadata->system_sgpr_mask |=
				AGC_SHADER_SYSTEM_SGPR_BASE_VERTEX_BIT;
			break;
		case OPENAGC_PSBC_USER_SGPR_START_INSTANCE:
			metadata->system_sgpr_mask |=
				AGC_SHADER_SYSTEM_SGPR_START_INSTANCE_BIT;
			break;
		case OPENAGC_PSBC_USER_SGPR_DRAW_INDEX:
			metadata->system_sgpr_mask |=
				AGC_SHADER_SYSTEM_SGPR_DRAW_INDEX_BIT;
			break;
		case OPENAGC_PSBC_USER_SGPR_VIEW_INDEX:
			metadata->system_sgpr_mask |=
				AGC_SHADER_SYSTEM_SGPR_VIEW_INDEX_BIT;
			break;
		default:
			break;
		}
	}
	if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_WORKGROUP_ID))
		metadata->system_sgpr_mask |=
			AGC_SHADER_SYSTEM_SGPR_WORKGROUP_ID_BIT;
	if (BITSET_TEST(nir->info.system_values_read, SYSTEM_VALUE_NUM_WORKGROUPS))
		metadata->system_sgpr_mask |=
			AGC_SHADER_SYSTEM_SGPR_NUM_WORKGROUPS_BIT;
	uint64_t linkage_hash = UINT64_C(14695981039346656037);
	linkage_hash = reflection_hash_bytes(linkage_hash,
		&metadata->stage_input_mask, sizeof(metadata->stage_input_mask));
	linkage_hash = reflection_hash_bytes(linkage_hash,
		&metadata->stage_output_mask, sizeof(metadata->stage_output_mask));
	linkage_hash = reflection_hash_bytes(linkage_hash,
		&metadata->patch_input_mask, sizeof(metadata->patch_input_mask));
	linkage_hash = reflection_hash_bytes(linkage_hash,
		&metadata->patch_output_mask, sizeof(metadata->patch_output_mask));
	metadata->stage_linkage_hash = reflection_hash_u32_le(linkage_hash,
		metadata->address32_hi);
}

static void mark_linked_tessellation_io(
    struct radv_shader_stage* tcs, struct radv_shader_stage* tes)
{
	const uint64_t per_vertex_mask =
		tes->nir->info.inputs_read &
		~(VARYING_BIT_TESS_LEVEL_OUTER | VARYING_BIT_TESS_LEVEL_INNER);
	const uint64_t tess_level_mask =
		tes->nir->info.inputs_read &
		(VARYING_BIT_TESS_LEVEL_OUTER | VARYING_BIT_TESS_LEVEL_INNER);
	tcs->info.outputs_linked = true;
	tes->info.tes.num_linked_inputs = util_bitcount64(per_vertex_mask);
	tes->info.tes.num_linked_patch_inputs =
		util_bitcount64(tess_level_mask) +
		util_bitcount64(tes->nir->info.patch_inputs_read);
	tes->info.inputs_linked = true;
}

static bool shader_has_intrinsic(
    const nir_shader* shader, nir_intrinsic_op intrinsic)
{
	nir_foreach_function_impl(impl, shader) {
		nir_foreach_block(block, impl) {
			nir_foreach_instr(instr, block) {
				if (instr->type == nir_instr_type_intrinsic &&
				    nir_instr_as_intrinsic(instr)->intrinsic == intrinsic)
					return true;
			}
		}
	}
	return false;
}

static OpenAgcPsbcResult compile_shader_internal(
    const CmdOptions opts, const void* input, size_t inputlen,
    const void* pre_input, size_t pre_inputlen,
    const void* interface_input, size_t interface_inputlen,
    OpenAgcPsbcOutput* output)
{
	if (!input || inputlen < 5 * sizeof(uint32_t) || (inputlen & 3u) ||
	    ((const uint32_t*)input)[0] != 0x07230203u || !output)
		return OPENAGC_PSBC_ERROR_INVALID_SPIRV;
	memset(output, 0, sizeof(*output));

	/* Oberon uses AMD's gfx1013 ISA target. Mesa models CHIP_GFX1013 as
	 * GFX10 with the console/BC-250 ray-tracing extensions. */
	const enum amd_gfx_level gfxlevel = GFX10;
	const enum radeon_family chipfamily = CHIP_GFX1013;

	glsl_type_singleton_init_or_ref();
	if (current_error_trap)
		current_error_trap->glsl_initialized = true;

	/* Construct ac_compiler_info for the PS5 gfx1013 target. */
	struct ac_compiler_info ac_info = {0};
	ac_info.gfx_level = gfxlevel;
	/* Match ac_fill_compiler_info() for GFX10. GFX10 allocates the full
	 * 108-SGPR file per wave and exposes 512 physical Wave64 VGPRs per SIMD. */
	ac_info.max_waves_per_simd = 20;
	ac_info.num_physical_sgprs_per_simd = 108 * 20;
	ac_info.num_physical_wave64_vgprs_per_simd = 512;
	ac_info.num_simd_per_compute_unit = 2;
	ac_info.lds_size_per_workgroup = 64 * 1024;
	ac_info.min_sgpr_alloc = 108;
	ac_info.max_sgpr_alloc = 108;
	ac_info.sgpr_alloc_granularity = 108;
	ac_info.min_wave64_vgpr_alloc = 4;
	ac_info.max_vgpr_alloc = 256;
	ac_info.wave64_vgpr_alloc_granularity = 4;
	ac_info.has_fast_fma32 = true;
	ac_info.has_packed_math_16bit = true;
	ac_info.has_fma_mix = true;
	ac_info.has_mad32 = true;

	/* Construct radv_compiler_info */
	struct radv_compiler_info compiler_info = {0};
	compiler_info.ac = &ac_info;
	/* RADV passes address32 ABI pointers as one low SGPR and reconstructs
	 * the pointer with the caller-qualified high dword. */
	compiler_info.hw.address32_hi = opts.api_info->address32_hi;
	compiler_info.key.ge_wave_size = opts.wave32 ? 32 : 64;
	compiler_info.key.ps_wave_size = 32;  /* PS5 PS uses wave32 */
	compiler_info.key.cs_wave_size = 32;  /* PS5 CS uses wave32 */
	compiler_info.key.rt_wave_size = 64;
	/* The pipeline context selects one fixed gfx1013 subgroup width.  The
	 * required-size stage key below is the authoritative constraint; these
	 * limits keep the API-visible NIR subgroup contract consistent with it. */
	const bool stage_wave32 = opts.wave32 ||
		opts.stage == MESA_SHADER_FRAGMENT || opts.stage == MESA_SHADER_COMPUTE;
	const uint32_t subgroup_size = stage_wave32 ? 32u : 64u;
	compiler_info.subgroup_size = subgroup_size;
	compiler_info.min_subgroup_size = subgroup_size;
	compiler_info.max_subgroup_size = subgroup_size;
	compiler_info.key.family = chipfamily;
	compiler_info.debug.family = chipfamily;
	if (opts.verbose) {
		compiler_info.debug.dump_shaders = VK_SHADER_STAGE_ALL;
		compiler_info.debug.dump_backend_ir = true;
		compiler_info.debug.dump_asm = true;
	}
	compiler_info.key.load_grid_size_from_user_sgpr = true;
	compiler_info.key.use_ngg = opts.ngg;
	/* OpenAGC does not expose RADV's GDS-backed NGG pipeline-statistics
	 * query ABI.  Enabling this without a configured GDS query buffer adds
	 * query atomics and an EXPCNT wait to every GFX10 geometry shader. */
	compiler_info.key.emulate_ngg_gs_query_pipeline_stat = false;

	/* Descriptor sizes for GFX10 — needed by radv_nir_lower_descriptors
	 * and spirv_to_nir (which uses them to compute descriptor sizes for
	 * OpTypeImage, OpTypeSampler, and OpTypeBuffer constants).
	 * Combined image+sampler layout: [0..31] image descriptor, [32..47] sampler
	 * descriptor, padded to 64-byte alignment. */
	compiler_info.sampled_image_desc_size = 32;
	compiler_info.combined_image_sampler_desc_size = 32;
	compiler_info.combined_image_sampler_offset = 32;
	compiler_info.sampler_descriptor_size = RADV_SAMPLER_DESC_SIZE;
	compiler_info.sampler_descriptor_alignment = RADV_SAMPLER_DESC_SIZE;
	compiler_info.image_descriptor_size = RADV_STORAGE_IMAGE_DESC_SIZE;
	compiler_info.image_descriptor_alignment = RADV_STORAGE_IMAGE_DESC_SIZE;
	compiler_info.buffer_descriptor_size = RADV_BUFFER_DESC_SIZE;
	compiler_info.buffer_descriptor_alignment = RADV_BUFFER_DESC_SIZE;

	/* Enable all implemented SPIR-V capabilities */
	extern const struct spirv_capabilities implemented_capabilities;
	compiler_info.spirv_caps = implemented_capabilities;

	/* Initialize NIR options for all stages */
	radv_get_nir_options(&compiler_info);

	/* Construct radv_shader_stage */
	VkSpecializationMapEntry specialization_entries[
		OPENAGC_PSBC_MAX_SPECIALIZATION_CONSTANTS];
	VkSpecializationInfo specialization_info = {0};
	if (opts.api_info && opts.api_info->specialization_constant_count) {
		const uint32_t count = opts.api_info->specialization_constant_count;
		for (uint32_t i = 0; i < count; ++i) {
			const OpenAgcPsbcSpecializationConstant* source =
				&opts.api_info->specialization_constants[i];
			specialization_entries[i].constantID = source->constant_id;
			specialization_entries[i].offset = source->offset;
			specialization_entries[i].size = source->size;
		}
		specialization_info.mapEntryCount = count;
		specialization_info.pMapEntries = specialization_entries;
		specialization_info.dataSize = opts.api_info->specialization_data_size;
		specialization_info.pData = opts.api_info->specialization_data;
	}
	struct radv_shader_stage stage = {0};
	stage.stage = opts.stage;
	stage.next_stage = opts.stage == MESA_SHADER_TESS_CTRL
	                       ? MESA_SHADER_TESS_EVAL
	                       : ((opts.stage == MESA_SHADER_VERTEX ||
	                           opts.stage == MESA_SHADER_TESS_EVAL ||
	                           opts.stage == MESA_SHADER_GEOMETRY)
	                              ? MESA_SHADER_FRAGMENT
	                              : MESA_SHADER_NONE);
	stage.spirv.data = (const char*)input;
	stage.spirv.size = inputlen;
	stage.entrypoint = opts.entrypoint;
	stage.spec_info = specialization_info.mapEntryCount ? &specialization_info : NULL;
	stage.key.optimisations_disabled = !opts.optimise;
	stage.key.subgroup_required_size = stage_wave32 ?
		RADV_REQUIRED_WAVE32 : RADV_REQUIRED_WAVE64;
	VkSpecializationMapEntry pre_specialization_entries[
		OPENAGC_PSBC_MAX_SPECIALIZATION_CONSTANTS];
	VkSpecializationInfo pre_specialization_info = {0};
	if (opts.api_info && opts.api_info->pre_specialization_constant_count) {
		const uint32_t count = opts.api_info->pre_specialization_constant_count;
		for (uint32_t i = 0; i < count; ++i) {
			const OpenAgcPsbcSpecializationConstant* source =
				&opts.api_info->pre_specialization_constants[i];
			pre_specialization_entries[i].constantID = source->constant_id;
			pre_specialization_entries[i].offset = source->offset;
			pre_specialization_entries[i].size = source->size;
		}
		pre_specialization_info.mapEntryCount = count;
		pre_specialization_info.pMapEntries = pre_specialization_entries;
		pre_specialization_info.dataSize =
			opts.api_info->pre_specialization_data_size;
		pre_specialization_info.pData = opts.api_info->pre_specialization_data;
	}
	struct radv_shader_stage pre_stage = {0};
	pre_stage.stage = opts.pre_stage;
	pre_stage.next_stage = opts.stage;
	pre_stage.spirv.data = (const char*)pre_input;
	pre_stage.spirv.size = pre_inputlen;
	pre_stage.entrypoint = opts.pre_entrypoint;
	pre_stage.spec_info = pre_specialization_info.mapEntryCount ?
		&pre_specialization_info : NULL;
	pre_stage.key.optimisations_disabled = !opts.optimise;
	pre_stage.key.subgroup_required_size =
		(opts.wave32 || pre_stage.stage == MESA_SHADER_FRAGMENT ||
		 pre_stage.stage == MESA_SHADER_COMPUTE) ?
		RADV_REQUIRED_WAVE32 : RADV_REQUIRED_WAVE64;
	VkSpecializationMapEntry interface_specialization_entries[
		OPENAGC_PSBC_MAX_SPECIALIZATION_CONSTANTS];
	VkSpecializationInfo interface_specialization_info = {0};
	if (opts.api_info &&
	    opts.api_info->interface_specialization_constant_count) {
		const uint32_t count =
			opts.api_info->interface_specialization_constant_count;
		for (uint32_t i = 0; i < count; ++i) {
			const OpenAgcPsbcSpecializationConstant* source =
				&opts.api_info->interface_specialization_constants[i];
			interface_specialization_entries[i].constantID =
				source->constant_id;
			interface_specialization_entries[i].offset = source->offset;
			interface_specialization_entries[i].size = source->size;
		}
		interface_specialization_info.mapEntryCount = count;
		interface_specialization_info.pMapEntries =
			interface_specialization_entries;
		interface_specialization_info.dataSize =
			opts.api_info->interface_specialization_data_size;
		interface_specialization_info.pData =
			opts.api_info->interface_specialization_data;
	}
	struct radv_shader_stage interface_stage = {0};
	interface_stage.stage = opts.interface_stage;
	interface_stage.next_stage = opts.interface_stage == MESA_SHADER_TESS_CTRL ?
		MESA_SHADER_TESS_EVAL :
		(opts.stage == MESA_SHADER_GEOMETRY ? MESA_SHADER_GEOMETRY :
		 MESA_SHADER_FRAGMENT);
	interface_stage.spirv.data = (const char*)interface_input;
	interface_stage.spirv.size = interface_inputlen;
	interface_stage.entrypoint = opts.interface_entrypoint;
	interface_stage.spec_info = interface_specialization_info.mapEntryCount ?
		&interface_specialization_info : NULL;
	interface_stage.key.optimisations_disabled = !opts.optimise;
	interface_stage.key.subgroup_required_size =
		(opts.wave32 || interface_stage.stage == MESA_SHADER_FRAGMENT ||
		 interface_stage.stage == MESA_SHADER_COMPUTE) ?
		RADV_REQUIRED_WAVE32 : RADV_REQUIRED_WAVE64;

	/* SPIR-V to NIR */
	const bool multiview = opts.api_info && opts.api_info->pipeline &&
		opts.api_info->pipeline->multiview;
	const struct radv_spirv_to_nir_options spirv_options = {
	    .lower_view_index_to_zero = !multiview,
	    .lower_view_index_to_device_index = false,
	};

	fprintf(stderr, "[psbc] SPIRV to NIR begin\n");
	nir_shader* nir = radv_shader_spirv_to_nir(
	    &compiler_info, &stage, &spirv_options, false
	);
	fprintf(stderr, "[psbc] SPIRV to NIR done: %p\n", (void*)nir);

	if (!nir) {
		compiler_fatal(OPENAGC_PSBC_ERROR_NIR,
		               "SPIRV to NIR compilation failed");
	}
	if (multiview) {
		if (nir->info.stage == MESA_SHADER_VERTEX)
			NIR_PASS(_, nir, radv_nir_export_multiview);
		else if (nir->info.stage == MESA_SHADER_FRAGMENT)
			NIR_PASS(_, nir, radv_nir_lower_view_index);
	}
	AgcShaderComponentClass
		color_component_classes[AGC_SHADER_MAX_COLOR_EXPORTS] = {0};
	if (opts.stage == MESA_SHADER_FRAGMENT) {
		/* Preserve the source output type before RADV's late export lowering
		 * rewrites the transport variables to floating-point payloads. The
		 * 32_R/GR/ABGR export encodings are shared by float and integer targets,
		 * so their component class cannot be reconstructed from the final SPI
		 * format alone. */
		for (uint32_t i = 0u; i < AGC_SHADER_MAX_COLOR_EXPORTS; ++i)
			color_component_classes[i] = reflection_component_class(
				nir, i, OPENAGC_PSBC_COLOR_EXPORT_DEFAULT);
	}
	const uint32_t gs_output_prim = opts.stage == MESA_SHADER_GEOMETRY
	    ? nir->info.gs.output_primitive
	    : MESA_PRIM_POINTS;
	if (opts.stage == MESA_SHADER_GEOMETRY)
		nir->info.max_subgroup_size = opts.wave32 ? 32 : 64;
	nir_shader* pre_nir = NULL;
	if (pre_input) {
		fprintf(stderr, "[psbc] pre-stage SPIRV to NIR begin\n");
		pre_nir = radv_shader_spirv_to_nir(
		    &compiler_info, &pre_stage, &spirv_options, false);
		if (!pre_nir)
			compiler_fatal(OPENAGC_PSBC_ERROR_NIR,
			               "pre-stage SPIRV to NIR compilation failed");
	}
	nir_shader* interface_nir = NULL;
	if (interface_input) {
		fprintf(stderr, "[psbc] interface-stage SPIRV to NIR begin\n");
		interface_nir = radv_shader_spirv_to_nir(
		    &compiler_info, &interface_stage, &spirv_options, false);
		if (!interface_nir)
			compiler_fatal(OPENAGC_PSBC_ERROR_NIR,
			               "interface-stage SPIRV to NIR compilation failed");
	}

	fprintf(stderr, "[psbc] optimize NIR\n");
	if (opts.verbose) {
		puts("========================");
		puts("BEFORE NIR OPTIMISATIONS");
		puts("========================");
		nir_print_shader(nir, stdout);
	}

	/* Optimize NIR */
	radv_optimize_nir(nir, !opts.optimise);
	if (pre_nir)
		radv_optimize_nir(pre_nir, !opts.optimise);
	if (interface_nir)
		radv_optimize_nir(interface_nir, !opts.optimise);

	fprintf(stderr, "[psbc] gather info + lower io\n");
	/* Gather info again — outputs_read can be out-of-date */
	nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
	/* radv_nir_lower_view_index maps fragment ViewIndex reads onto the
	 * hardware Layer value carried in the ancillary VGPR.  The standalone
	 * compiler has no later whole-pipeline link pass to preserve that input,
	 * so keep the lowered system value explicit before shader-info computes
	 * SPI_PS_INPUT_ENA and compacts unused pixel-shader arguments. */
	if (multiview && nir->info.stage == MESA_SHADER_FRAGMENT)
		BITSET_SET(nir->info.system_values_read, SYSTEM_VALUE_LAYER_ID);
	radv_nir_lower_io(nir);
	if (opts.optimise) {
		NIR_PASS(_, nir, nir_lower_io_to_scalar,
		         nir_var_shader_in | nir_var_shader_out, NULL, NULL);
		NIR_PASS(_, nir, nir_opt_copy_prop);
		NIR_PASS(_, nir, nir_opt_constant_folding);
	}
	NIR_PASS(_, nir, nir_lower_vars_to_ssa);
	NIR_PASS(_, nir, nir_opt_dce);
	if (pre_nir) {
		nir_shader_gather_info(pre_nir, nir_shader_get_entrypoint(pre_nir));
		radv_nir_lower_io(pre_nir);
		if (opts.optimise) {
			NIR_PASS(_, pre_nir, nir_lower_io_to_scalar,
			         nir_var_shader_in | nir_var_shader_out, NULL, NULL);
			NIR_PASS(_, pre_nir, nir_opt_copy_prop);
			NIR_PASS(_, pre_nir, nir_opt_constant_folding);
		}
		(void)nir_lower_vars_to_ssa(pre_nir);
		(void)nir_opt_dce(pre_nir);
	}
	if (interface_nir) {
		nir_shader_gather_info(
			interface_nir, nir_shader_get_entrypoint(interface_nir));
		radv_nir_lower_io(interface_nir);
		if (opts.optimise) {
			NIR_PASS(_, interface_nir, nir_lower_io_to_scalar,
			         nir_var_shader_in | nir_var_shader_out, NULL, NULL);
			NIR_PASS(_, interface_nir, nir_opt_copy_prop);
			NIR_PASS(_, interface_nir, nir_opt_constant_folding);
		}
		(void)nir_lower_vars_to_ssa(interface_nir);
		(void)nir_opt_dce(interface_nir);
	}

	/* Match RADV's final pre-info lowering order. Indirect function-local
	 * derefs cannot be promoted by nir_lower_vars_to_ssa until they have
	 * been lowered to the target memory form; leaving them here makes ACO
	 * encounter load/store_deref intrinsics that are not legal input. */
	bool indirect_derefs_lowered = false;
	NIR_PASS(indirect_derefs_lowered, nir,
	         ac_nir_lower_indirect_derefs);
	NIR_PASS(_, nir, nir_lower_vars_to_ssa);
	if (indirect_derefs_lowered && opts.optimise)
		radv_optimize_nir(nir, false);
	if (pre_nir) {
		indirect_derefs_lowered = false;
		NIR_PASS(indirect_derefs_lowered, pre_nir,
		         ac_nir_lower_indirect_derefs);
		NIR_PASS(_, pre_nir, nir_lower_vars_to_ssa);
		if (indirect_derefs_lowered && opts.optimise)
			radv_optimize_nir(pre_nir, false);
	}
	if (interface_nir) {
		indirect_derefs_lowered = false;
		NIR_PASS(indirect_derefs_lowered, interface_nir,
		         ac_nir_lower_indirect_derefs);
		NIR_PASS(_, interface_nir, nir_lower_vars_to_ssa);
		if (indirect_derefs_lowered && opts.optimise)
			radv_optimize_nir(interface_nir, false);
	}

	if (opts.verbose) {
		puts("=======================");
		puts("AFTER NIR OPTIMISATIONS");
		puts("=======================");
		nir_print_shader(nir, stdout);
	}

	fprintf(stderr, "[psbc] shader info init\n");
	/* Shader info + args + postprocess */
	radv_nir_shader_info_init(stage.stage, stage.next_stage, &stage.info);
	stage.info.is_ngg = opts.ngg;
	if (opts.stage == MESA_SHADER_GEOMETRY) {
		const unsigned gs_flags =
			nir_lower_gs_intrinsics_per_stream |
			nir_lower_gs_intrinsics_count_primitives |
			nir_lower_gs_intrinsics_count_vertices_per_primitive |
			nir_lower_gs_intrinsics_overwrite_incomplete;
		(void)nir_lower_gs_intrinsics(nir, gs_flags);
		(void)nir_lower_vars_to_ssa(nir);
	}

	/* PS5 AGC GsFront/GsBack records are separately executable programs.
	 * Keep the interface unlinked so RADV/ACO selects its separate-merged-stage
	 * ABI: the ES front jumps through NEXT_STAGE_PC to the GS back while both
	 * programs use the same dynamic ESGS LDS layout. */
	if (pre_nir) {
		nir_shader_gather_info(pre_nir,
		                       nir_shader_get_entrypoint(pre_nir));
		nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
	}
	if (pre_nir)
	{
		radv_nir_shader_info_init(
		    pre_stage.stage, pre_stage.next_stage, &pre_stage.info);
		/* GFX10/10.3 merged NGG GS requires both the ES and GS shader-info
		 * records to select NGG before args and postprocess lowering. */
		pre_stage.info.is_ngg = opts.ngg;
		pre_stage.info.outputs_linked = false;
		stage.info.inputs_linked = false;
	}
	if (interface_nir) {
		nir_shader_gather_info(interface_nir,
		                       nir_shader_get_entrypoint(interface_nir));
		radv_nir_shader_info_init(interface_stage.stage,
		                          interface_stage.next_stage,
		                          &interface_stage.info);
		interface_stage.info.is_ngg =
			interface_stage.stage == MESA_SHADER_TESS_EVAL && opts.ngg;
	}
	stage.nir = nir;
	pre_stage.nir = pre_nir;
	interface_stage.nir = interface_nir;
	if (interface_nir) {
		struct radv_shader_stage* tcs = opts.stage == MESA_SHADER_TESS_CTRL ?
			&stage : &interface_stage;
		struct radv_shader_stage* tes;
		if (opts.stage == MESA_SHADER_TESS_EVAL)
			tes = &stage;
		else if (opts.pre_stage == MESA_SHADER_TESS_EVAL)
			tes = &pre_stage;
		else
			tes = &interface_stage;
		mark_linked_tessellation_io(tcs, tes);
	}

	fprintf(stderr, "[psbc] build shader layout\n");
	/* Build descriptor layout from NIR reflection into stage.layout */
	PsbcLayoutStorage *layout_storage = rzalloc(nir, PsbcLayoutStorage);
	PsbcLayoutStorage *pre_layout_storage = pre_nir ?
		rzalloc(nir, PsbcLayoutStorage) : NULL;
	PsbcLayoutStorage *interface_layout_storage = interface_nir ?
		rzalloc(nir, PsbcLayoutStorage) : NULL;
	const OpenAgcPsbcPipelineContext* pipeline =
		opts.api_info ? opts.api_info->pipeline : NULL;
	if (pipeline && pipeline->robust_buffer_access) {
		stage.key.vertex_robustness1 = stage.stage == MESA_SHADER_VERTEX;
		pre_stage.key.vertex_robustness1 =
			pre_stage.stage == MESA_SHADER_VERTEX;
		interface_stage.key.vertex_robustness1 =
			interface_stage.stage == MESA_SHADER_VERTEX;
	}
	if (!layout_storage || (pre_nir && !pre_layout_storage) ||
	    (interface_nir && !interface_layout_storage) ||
	    !build_shader_layout_from_nir(
	        nir, &stage.layout, pipeline, layout_storage) ||
	    (pre_nir && !build_shader_layout_from_nir(
	        pre_nir, &pre_stage.layout, pipeline, pre_layout_storage)) ||
	    (interface_nir && !build_shader_layout_from_nir(
	        interface_nir, &interface_stage.layout, pipeline,
	        interface_layout_storage))) {
		ralloc_free(interface_nir);
		ralloc_free(pre_nir);
		ralloc_free(nir);
		glsl_type_singleton_decref();
		return OPENAGC_PSBC_ERROR_LAYOUT_MISMATCH;
	}

	fprintf(stderr, "[psbc] gfx_state setup\n");
	struct radv_graphics_state_key gfx_state = {0};
	gfx_state.has_multiview_view_index = pipeline && pipeline->multiview;
	gfx_state.ts.patch_control_points = opts.tess_control_points;
	const uint32_t rasterization_samples = pipeline &&
		pipeline->rasterization_samples ? pipeline->rasterization_samples : 1u;
	const uint32_t pixel_shader_sample_count = pipeline &&
		pipeline->pixel_shader_sample_count ?
		pipeline->pixel_shader_sample_count : 1u;
	gfx_state.ms.rasterization_samples = rasterization_samples;
	gfx_state.ms.ps_iter_samples = pixel_shader_sample_count;
	gfx_state.ms.sample_shading_enable = pixel_shader_sample_count > 1u;
	gfx_state.ms.max_sample_shading_enable =
		pixel_shader_sample_count == rasterization_samples &&
		rasterization_samples > 1u;
	for (uint32_t i = 0; i < opts.num_vertex_attributes; i++) {
		const VertexAttributeOption* attr = &opts.vertex_attributes[i];
		gfx_state.vi.attributes_valid |= 1u << attr->location;
		gfx_state.vi.vertex_attribute_bindings[attr->location] =
			attr->binding;
		gfx_state.vi.vertex_attribute_offsets[attr->location] =
			pipeline && pipeline->robust_buffer_access ? 0u : attr->offset;
		gfx_state.vi.vertex_attribute_strides[attr->location] =
			attr->stride;
		gfx_state.vi.vertex_attribute_formats[attr->location] =
			(uint8_t)attr->format;
		gfx_state.vi.vertex_binding_align[attr->binding] = 4;
		if (attr->input_rate == OPENAGC_PSBC_VERTEX_INPUT_RATE_INSTANCE) {
			gfx_state.vi.instance_rate_inputs |= 1u << attr->location;
			gfx_state.vi.instance_rate_divisors[attr->location] =
				attr->divisor;
		}
	}
	const uint32_t color_attachment_count = pipeline &&
		pipeline->color_attachment_count ? pipeline->color_attachment_count : 1;
	for (uint32_t i = 0; i < color_attachment_count; ++i) {
		const uint32_t color_export = pipeline &&
			pipeline->color_export_formats[i] ?
			pipeline->color_export_formats[i] :
			V_028714_SPI_SHADER_FP16_ABGR;
		gfx_state.ps.epilog.spi_shader_col_format |=
			color_export << (4u * i);
		gfx_state.ps.epilog.color_map[i] = i;
		gfx_state.ps.epilog.colors_needed |= 0xfu << (4u * i);
	}
	gfx_state.ps.epilog.mrt0_is_dual_src =
		pipeline && pipeline->dual_source_blend;
	if (gfx_state.ps.epilog.mrt0_is_dual_src) {
		gfx_state.ps.epilog.spi_shader_col_format &= ~0xffu;
		gfx_state.ps.epilog.spi_shader_col_format |=
			V_028714_SPI_SHADER_32_ABGR |
			(V_028714_SPI_SHADER_32_ABGR << 4u);
		gfx_state.ps.epilog.color_map[1] = 1u;
		gfx_state.ps.epilog.colors_needed |=
			(gfx_state.ps.epilog.colors_needed & 0xfu) << 4u;
	}
	gfx_state.ps.epilog.color_is_int8 = 0xff;
	gfx_state.ps.epilog.alpha_to_one =
		pipeline && pipeline->alpha_to_one;
	for (uint32_t i = 0; i < color_attachment_count; ++i) {
		const uint32_t color_export = pipeline ?
			pipeline->color_export_formats[i] :
			OPENAGC_PSBC_COLOR_EXPORT_DEFAULT;
		if (color_export == OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR ||
		    color_export == OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR)
			gfx_state.ps.epilog.color_is_int8 &= ~(1u << i);
	}
	gfx_state.ps.has_epilog = false;

	enum radv_pipeline_type pipeline_type =
	    (opts.stage == MESA_SHADER_COMPUTE) ? RADV_PIPELINE_COMPUTE : RADV_PIPELINE_GRAPHICS;

	fprintf(stderr, "[psbc] shader info pass\n");
	radv_nir_shader_info_pass(
	    &compiler_info, nir, &stage.layout, &stage.key, &gfx_state,
	    pipeline_type, false, &stage.info
	);
	if (pipeline && stage.info.push_constant_size > pipeline->push_constant_size) {
		ralloc_free(interface_nir);
		ralloc_free(pre_nir);
		ralloc_free(nir);
		glsl_type_singleton_decref();
		return OPENAGC_PSBC_ERROR_LAYOUT_MISMATCH;
	}
	if (interface_nir) {
		radv_nir_shader_info_pass(
		    &compiler_info, interface_nir, &interface_stage.layout,
		    &interface_stage.key, &gfx_state, RADV_PIPELINE_GRAPHICS,
		    false, &interface_stage.info);
		if (pipeline && interface_stage.info.push_constant_size >
		                pipeline->push_constant_size) {
			ralloc_free(interface_nir);
			ralloc_free(pre_nir);
			ralloc_free(nir);
			glsl_type_singleton_decref();
			return OPENAGC_PSBC_ERROR_LAYOUT_MISMATCH;
		}
	}
	if (pre_nir || interface_nir) {
		if (pre_nir) {
			radv_nir_shader_info_pass(
			    &compiler_info, pre_nir, &pre_stage.layout, &pre_stage.key,
			    &gfx_state, RADV_PIPELINE_GRAPHICS, false, &pre_stage.info);
			if (pipeline && pre_stage.info.push_constant_size >
			                pipeline->push_constant_size) {
				ralloc_free(interface_nir);
				ralloc_free(pre_nir);
				ralloc_free(nir);
				glsl_type_singleton_decref();
				return OPENAGC_PSBC_ERROR_LAYOUT_MISMATCH;
			}
		}
		stage.nir = nir;
		struct radv_shader_stage linked[MESA_VULKAN_SHADER_STAGES] = {0};
		if (pre_nir) {
			pre_stage.nir = pre_nir;
			linked[pre_stage.stage] = pre_stage;
		}
		if (interface_nir) {
			interface_stage.nir = interface_nir;
			linked[interface_stage.stage] = interface_stage;
		}
		linked[opts.stage] = stage;
		radv_nir_shader_info_link(&compiler_info, &gfx_state, linked);
		if (pre_nir)
			pre_stage = linked[pre_stage.stage];
		if (interface_nir)
			interface_stage = linked[interface_stage.stage];
		stage = linked[opts.stage];
		if (pre_nir && opts.stage == MESA_SHADER_TESS_CTRL) {
			pre_stage.info.vs.as_ls = true;
			/* RADV normally compiles an LS+HS pair monolithically and can pass
			 * same-invocation varyings between the halves in temporary VGPRs.
			 * AGC stores HsFront and HsBack as independently compiled programs,
			 * so that optimization would leave store_output intrinsics in the LS
			 * which standalone ACO cannot consume.  Force every TCS input through
			 * LDS; radv_postprocess_nir then lowers the LS stores and HS loads to
			 * the separate-stage memory ABI shared by both records. */
			pre_stage.info.vs.tcs_in_out_eq = false;
			pre_stage.info.vs.tcs_inputs_via_temp = 0;
			pre_stage.info.vs.tcs_inputs_via_lds =
				stage.nir->info.inputs_read;
			/* radv_nir_shader_info_merge() copied the VS tessellation
			 * routing into the TCS info before the two AGC halves were
			 * separated.  Override the back half too: leaving tcs_in_out_eq
			 * set lets same-invocation TCS loads survive as temporary VGPR
			 * inputs, but independently launched HsFront/HsBack programs do
			 * not share those VGPRs. */
			stage.info.vs.tcs_in_out_eq = false;
			stage.info.vs.tcs_inputs_via_temp = 0;
			stage.info.vs.tcs_inputs_via_lds =
				stage.nir->info.inputs_read;
		}
		if (pre_nir && opts.stage == MESA_SHADER_GEOMETRY &&
		    (!pre_stage.info.is_ngg || !stage.info.is_ngg))
			fatal("merged NGG pipeline lost ES/GS NGG shader-info state");
		if (pre_nir) {
			if (!pre_stage.info.merged_shader_compiled_separately ||
			    !stage.info.merged_shader_compiled_separately)
				fatal("PS5 merged halves did not select the separate-stage ABI");
			fprintf(stderr, opts.stage == MESA_SHADER_TESS_CTRL
			    ? "[psbc] separate HS halves: LS-front + HS-back\n"
			    : "[psbc] separate NGG halves: ES-front + GS-back\n");
		}
	}
	/* RADV normally assigns parameter-export slots while linking the
	 * pre-raster stages with the fragment shader. psbc compiles each stage
	 * independently, so perform the user-varying subset of that link step
	 * here. Without it, param_exports remains zero and NGG emits only the
	 * hardware-required dummy parameter, which the PS reads as constant 1. */
	if (opts.stage == MESA_SHADER_VERTEX ||
	    opts.stage == MESA_SHADER_TESS_EVAL ||
	    opts.stage == MESA_SHADER_GEOMETRY) {
		memset(stage.info.outinfo.vs_output_param_offset,
		       AC_EXP_PARAM_UNDEFINED,
		       sizeof(stage.info.outinfo.vs_output_param_offset));
		uint32_t param_exports = 0;
		for (uint32_t slot = VARYING_SLOT_VAR0; slot < 64; slot++) {
			if (nir->info.outputs_written & (1ull << slot))
				stage.info.outinfo.vs_output_param_offset[slot] =
					(uint8_t)param_exports++;
		}
		stage.info.outinfo.param_exports = (uint8_t)param_exports;
		if (param_exports != 0u)
			fprintf(stderr, "[psbc] Parameter exports: stage=%u count=%u\n",
				(unsigned)opts.stage, param_exports);
	}
	if (opts.ngg && opts.stage == MESA_SHADER_VERTEX) {
		stage.info.has_ngg_culling = false;
		stage.info.is_ngg_passthrough =
			!stage.info.outinfo.export_prim_id;
	}

	fprintf(stderr, "[psbc] declare shader args\n");
	radv_declare_shader_args(
	    &compiler_info, &gfx_state, &stage,
	    pre_nir ? pre_stage.stage : MESA_SHADER_NONE, NULL);

	stage.nir = nir;
	if (opts.stage == MESA_SHADER_TESS_CTRL)
		stage.info.num_tess_patches = opts.tess_patches;
	if (opts.stage == MESA_SHADER_TESS_EVAL) {
		stage.info.num_tess_patches = opts.tess_patches;
		stage.info.tes.tcs_vertices_out = opts.tess_control_points;
	}
	if (pre_nir && pre_stage.stage == MESA_SHADER_TESS_EVAL) {
		pre_stage.info.num_tess_patches = opts.tess_patches;
		pre_stage.info.tes.tcs_vertices_out = opts.tess_control_points;
	}
	stage.info.user_sgprs_locs = stage.args.user_sgprs_locs;
	stage.info.inline_push_constant_mask = stage.args.ac.inline_push_const_mask;
	if (pre_nir) {
		pre_stage.args = stage.args;
		pre_stage.info.user_sgprs_locs = stage.info.user_sgprs_locs;
		pre_stage.info.inline_push_constant_mask =
			stage.info.inline_push_constant_mask;
		pre_stage.nir = pre_nir;
	}

	fprintf(stderr, "[psbc] postprocess NIR\n");
	if (pre_nir)
		radv_postprocess_nir(&compiler_info, &gfx_state, &pre_stage);
	radv_postprocess_nir(&compiler_info, &gfx_state, &stage);
	if (pre_nir && opts.stage == MESA_SHADER_TESS_CTRL &&
	    shader_has_intrinsic(nir, nir_intrinsic_load_per_vertex_input))
		fatal("separate HS back retained a temporary per-vertex input");
	fprintf(stderr, "[psbc] postprocess NIR done\n");
	if (opts.ngg) {
		gfx10_get_ngg_info(
		    &compiler_info,
		    pre_nir ? &pre_stage.info : &stage.info,
		    pre_nir ? &stage.info : NULL,
		    &stage.info.ngg_info);
		stage.info.nir_shared_size =
			stage.info.ngg_info.lds_size;
	}

	if (opts.verbose) {
		puts("==========================");
		puts("AFTER RADV POSTPROCESS NIR");
		puts("==========================");
		if (pre_nir) {
			puts("--- MERGED PRE-STAGE ---");
			nir_print_shader(pre_nir, stdout);
			puts("--- MERGED FINAL STAGE ---");
		}
		nir_print_shader(nir, stdout);
	}

	fprintf(stderr, "[psbc] ACO compile\n");
	/* Compile NIR to GCN ISA via ACO. PS5 API-GS records are two real
	 * separately compiled programs; other stages remain single binaries. */
	nir_shader* nir_shaders[1] = {nir};
	struct radv_shader_binary* binary = radv_shader_nir_to_asm(
	    &compiler_info, &stage, nir_shaders, 1, &gfx_state);
	if (opts.ngg && opts.stage == MESA_SHADER_GEOMETRY)
		binary->config.rsrc1 |= S_00B228_WGP_MODE(1);

	if (!binary) {
		compiler_fatal(OPENAGC_PSBC_ERROR_ACO,
		               "ACO shader compilation failed");
	}

	/* Extract code from radv_shader_binary_legacy */
	struct radv_shader_binary_legacy* legacy =
	    (struct radv_shader_binary_legacy*)binary;

	const uint32_t* code = (const uint32_t*)(legacy->data + legacy->stats_size);
	uint32_t code_dw = legacy->code_size / sizeof(uint32_t);
	struct radv_shader_binary* front_binary = NULL;
	const uint32_t* front_code = NULL;
	uint32_t front_code_dw = 0;
	if (pre_nir) {
		nir_shader* front_shaders[1] = {pre_nir};
		front_binary = radv_shader_nir_to_asm(
		    &compiler_info, &pre_stage, front_shaders, 1, &gfx_state);
		if (!front_binary)
			compiler_fatal(OPENAGC_PSBC_ERROR_ACO,
			               "ACO front-stage compilation failed");
		struct radv_shader_binary_legacy* front_legacy =
			(struct radv_shader_binary_legacy*)front_binary;
		front_code = (const uint32_t*)(front_legacy->data +
		                                  front_legacy->stats_size);
		front_code_dw = front_legacy->code_size / sizeof(uint32_t);
	}

	/* Build the PS5 AGC shader binary file */
	const BuildContext buildctx = {
	    .output = &output->shader,
	    .front_output = &output->front_shader,
	    .rinfo = &binary->info,
	    .front_rinfo = front_binary ? &front_binary->info : NULL,
	    .rargs = &stage.args,
	    .config = &binary->config,
	    .front_config = front_binary ? &front_binary->config : NULL,
	    .nir = nir,
	    .front_nir = pre_nir,
	    .gfx_level = gfxlevel,
	    .family = chipfamily,
	    .stage = opts.stage,
	    .gs_output_prim = gs_output_prim,
	    .tess_control_points = opts.tess_control_points,
	    .tess_output_points = opts.stage == MESA_SHADER_TESS_CTRL
	        ? nir->info.tess.tcs_vertices_out : opts.tess_control_points,
	    .tess_patches = opts.tess_patches,
	    .ngg = opts.ngg,
	};
	buildshaderbinary(&buildctx, code, code_dw, front_code, front_code_dw);
	fill_output_metadata(pipeline, layout_storage, &binary->info,
	                     front_binary ? &front_binary->info : NULL,
	                     &binary->config, &stage.args, nir, pre_nir,
	                     color_component_classes, &opts,
	                     output,
	                     opts.tess_control_points,
	                     opts.tess_patches);
	free(front_binary);
	free(binary);
	ralloc_free(interface_nir);
	ralloc_free(pre_nir);
	ralloc_free(nir);
	glsl_type_singleton_decref();
	if (current_error_trap)
		current_error_trap->glsl_initialized = false;

	return OPENAGC_PSBC_SUCCESS;
}

static mesa_shader_stage api_stage_to_mesa(OpenAgcPsbcStage stage)
{
	switch (stage) {
	case OPENAGC_PSBC_STAGE_VERTEX: return MESA_SHADER_VERTEX;
	case OPENAGC_PSBC_STAGE_TESS_CONTROL: return MESA_SHADER_TESS_CTRL;
	case OPENAGC_PSBC_STAGE_TESS_EVALUATION: return MESA_SHADER_TESS_EVAL;
	case OPENAGC_PSBC_STAGE_GEOMETRY: return MESA_SHADER_GEOMETRY;
	case OPENAGC_PSBC_STAGE_FRAGMENT: return MESA_SHADER_FRAGMENT;
	case OPENAGC_PSBC_STAGE_COMPUTE: return MESA_SHADER_COMPUTE;
	default: return MESA_SHADER_NONE;
	}
}

static enum pipe_format api_vertex_format(OpenAgcPsbcVertexFormat format)
{
	switch (format) {
	case OPENAGC_PSBC_VERTEX_FORMAT_R32_SFLOAT:
		return PIPE_FORMAT_R32_FLOAT;
	case OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT:
		return PIPE_FORMAT_R32G32_FLOAT;
	case OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT:
		return PIPE_FORMAT_R32G32B32_FLOAT;
	case OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32A32_SFLOAT:
		return PIPE_FORMAT_R32G32B32A32_FLOAT;
	case OPENAGC_PSBC_VERTEX_FORMAT_R8G8B8A8_UNORM:
		return PIPE_FORMAT_R8G8B8A8_UNORM;
	case OPENAGC_PSBC_VERTEX_FORMAT_R16G16_SFLOAT:
		return PIPE_FORMAT_R16G16_FLOAT;
	case OPENAGC_PSBC_VERTEX_FORMAT_R16G16B16A16_SFLOAT:
		return PIPE_FORMAT_R16G16B16A16_FLOAT;
	default:
		return PIPE_FORMAT_NONE;
	}
}

static bool valid_specialization_constants(
    const OpenAgcPsbcSpecializationConstant* constants, uint32_t count,
    const void* data, size_t data_size)
{
	if (count > OPENAGC_PSBC_MAX_SPECIALIZATION_CONSTANTS ||
	    (count && (!constants || !data)))
		return false;
	for (uint32_t i = 0; i < count; ++i) {
		if (!constants[i].size || constants[i].offset > data_size ||
		    constants[i].size > data_size - constants[i].offset)
			return false;
	}
	return true;
}

OpenAgcPsbcResult PS5_SYSV_ABI openagcPsbcCompile(
    const OpenAgcPsbcCompileInfo* compile_info, OpenAgcPsbcOutput* output)
{
	if (!output)
		return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;
	memset(output, 0, sizeof(*output));
	if (!compile_info ||
	    compile_info->api_version != OPENAGC_PSBC_API_VERSION ||
	    compile_info->address32_hi == 0u ||
	    !compile_info->spirv || !compile_info->entry_point ||
	    strlen(compile_info->entry_point) >= AGC_SHADER_ENTRY_POINT_SIZE ||
	    !compile_info->pipeline)
		return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;
	if ((compile_info->pre_spirv == NULL) != (compile_info->pre_spirv_size == 0))
		return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;
	if ((compile_info->interface_spirv == NULL) !=
	    (compile_info->interface_spirv_size == 0))
		return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;

	const OpenAgcPsbcPipelineContext* pipeline = compile_info->pipeline;
	bool valid_color_exports = true;
	for (uint32_t i = 0; i < 8u; ++i) {
		const uint32_t format = pipeline->color_export_formats[i];
		const bool active = i < (pipeline->color_attachment_count ?
			pipeline->color_attachment_count : 1u);
		if ((!active && format != OPENAGC_PSBC_COLOR_EXPORT_DEFAULT) ||
		    (active && format != OPENAGC_PSBC_COLOR_EXPORT_DEFAULT &&
		     format != OPENAGC_PSBC_COLOR_EXPORT_32_R &&
		     format != OPENAGC_PSBC_COLOR_EXPORT_32_GR &&
		     format != OPENAGC_PSBC_COLOR_EXPORT_FP16_ABGR &&
		     format != OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR &&
		     format != OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR &&
		     format != OPENAGC_PSBC_COLOR_EXPORT_32_ABGR))
			valid_color_exports = false;
	}
	if (pipeline->vertex_attribute_count > OPENAGC_PSBC_MAX_VERTEX_ATTRIBUTES ||
	    pipeline->descriptor_binding_count > OPENAGC_PSBC_MAX_DESCRIPTOR_BINDINGS ||
	    (pipeline->vertex_attribute_count && !pipeline->vertex_attributes) ||
	    (pipeline->descriptor_binding_count && !pipeline->descriptor_bindings) ||
	    pipeline->push_constant_size > 256u ||
	    pipeline->color_attachment_count > 8u || !valid_color_exports ||
	    (pipeline->rasterization_samples != 0u &&
	     pipeline->rasterization_samples != 1u &&
	     pipeline->rasterization_samples != 2u &&
	     pipeline->rasterization_samples != 4u &&
	     pipeline->rasterization_samples != 8u) ||
	    (pipeline->pixel_shader_sample_count != 0u &&
	     pipeline->pixel_shader_sample_count != 1u &&
	     pipeline->pixel_shader_sample_count != 2u &&
	     pipeline->pixel_shader_sample_count != 4u &&
	     pipeline->pixel_shader_sample_count != 8u) ||
	    (pipeline->pixel_shader_sample_count >
	     (pipeline->rasterization_samples ?
	      pipeline->rasterization_samples : 1u)) ||
	    !valid_specialization_constants(
	        compile_info->specialization_constants,
	        compile_info->specialization_constant_count,
	        compile_info->specialization_data,
	        compile_info->specialization_data_size) ||
	    !valid_specialization_constants(
	        compile_info->pre_specialization_constants,
	        compile_info->pre_specialization_constant_count,
	        compile_info->pre_specialization_data,
	        compile_info->pre_specialization_data_size) ||
	    !valid_specialization_constants(
	        compile_info->interface_specialization_constants,
	        compile_info->interface_specialization_constant_count,
	        compile_info->interface_specialization_data,
	        compile_info->interface_specialization_data_size))
		return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;
	if (compile_info->pre_specialization_constant_count && !compile_info->pre_spirv)
		return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;
	if (compile_info->interface_specialization_constant_count &&
	    !compile_info->interface_spirv)
		return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;

	CmdOptions opts = {
		.entrypoint = compile_info->entry_point,
		.pre_entrypoint = compile_info->pre_entry_point ?
			compile_info->pre_entry_point : compile_info->entry_point,
		.interface_entrypoint = compile_info->interface_entry_point ?
			compile_info->interface_entry_point : compile_info->entry_point,
		.stage = api_stage_to_mesa(compile_info->stage),
		.pre_stage = MESA_SHADER_NONE,
		.interface_stage = MESA_SHADER_NONE,
		.optimise = compile_info->optimize,
		.verbose = compile_info->verbose,
		.ngg = pipeline->enable_ngg,
		.wave32 = pipeline->wave32,
		.tess_control_points = pipeline->tessellation_control_points ?
			pipeline->tessellation_control_points : 3,
		.tess_patches = pipeline->tessellation_patches ?
			pipeline->tessellation_patches : 8,
		.api_info = compile_info,
	};
	if (compile_info->pre_spirv) {
		opts.pre_stage = api_stage_to_mesa(compile_info->pre_stage);
		if (opts.pre_stage == MESA_SHADER_NONE)
			return OPENAGC_PSBC_ERROR_UNSUPPORTED_STAGE;
	}
	if (compile_info->interface_spirv) {
		opts.interface_stage =
			api_stage_to_mesa(compile_info->interface_stage);
		if (opts.interface_stage == MESA_SHADER_NONE ||
		    opts.interface_stage == opts.stage ||
		    opts.interface_stage == opts.pre_stage)
			return OPENAGC_PSBC_ERROR_UNSUPPORTED_STAGE;
	}
	if (opts.stage == MESA_SHADER_NONE)
		return OPENAGC_PSBC_ERROR_UNSUPPORTED_STAGE;
	if (opts.stage == MESA_SHADER_GEOMETRY &&
	    (!compile_info->pre_spirv || !opts.ngg ||
	     (opts.pre_stage != MESA_SHADER_VERTEX &&
	      opts.pre_stage != MESA_SHADER_TESS_EVAL)))
		return OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE;
	if (opts.stage == MESA_SHADER_TESS_CTRL &&
	    (!compile_info->pre_spirv || opts.pre_stage != MESA_SHADER_VERTEX || opts.ngg))
		return OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE;
	if (opts.stage == MESA_SHADER_TESS_EVAL && !opts.ngg)
		return OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE;
	if (opts.interface_stage != MESA_SHADER_NONE &&
	    !((opts.stage == MESA_SHADER_TESS_CTRL &&
	       opts.interface_stage == MESA_SHADER_TESS_EVAL) ||
	      (opts.stage == MESA_SHADER_TESS_EVAL &&
	       opts.interface_stage == MESA_SHADER_TESS_CTRL) ||
	      (opts.stage == MESA_SHADER_GEOMETRY &&
	       opts.pre_stage == MESA_SHADER_TESS_EVAL &&
	       opts.interface_stage == MESA_SHADER_TESS_CTRL)))
		return OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE;
	if (opts.ngg && opts.stage != MESA_SHADER_VERTEX &&
	    opts.stage != MESA_SHADER_TESS_EVAL && opts.stage != MESA_SHADER_GEOMETRY)
		return OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE;

	for (uint32_t i = 0; i < pipeline->vertex_attribute_count; ++i) {
		const OpenAgcPsbcVertexAttribute* source = &pipeline->vertex_attributes[i];
		VertexAttributeOption* dest = &opts.vertex_attributes[i];
		dest->location = source->location;
		dest->binding = source->binding;
		dest->offset = source->offset;
		dest->stride = source->stride;
		dest->format = api_vertex_format(source->format);
		if (dest->format == PIPE_FORMAT_NONE || dest->location >= MAX_VERTEX_ATTRIBS ||
		    dest->binding >= MAX_VBS || dest->stride > 0x3fffu ||
		    source->input_rate > OPENAGC_PSBC_VERTEX_INPUT_RATE_INSTANCE ||
		    (source->input_rate == OPENAGC_PSBC_VERTEX_INPUT_RATE_VERTEX &&
		     source->divisor != 0u))
			return OPENAGC_PSBC_ERROR_INVALID_ARGUMENT;
		dest->input_rate = source->input_rate;
		dest->divisor = source->divisor;
	}
	opts.num_vertex_attributes = pipeline->vertex_attribute_count;

	CompilerErrorTrap trap = {.result = OPENAGC_PSBC_ERROR_INTERNAL};
#if OPENAGC_PSBC_SERIALIZE_COMPILE
	pthread_mutex_lock(&compiler_mutex);
#endif
	compiler_compile_begin();
	current_error_trap = &trap;
	OpenAgcPsbcResult result;
	if (setjmp(trap.jump) == 0) {
		result = compile_shader_internal(opts, compile_info->spirv,
		                                 compile_info->spirv_size,
		                                 compile_info->pre_spirv,
		                                 compile_info->pre_spirv_size,
		                                 compile_info->interface_spirv,
		                                 compile_info->interface_spirv_size,
		                                 output);
	} else {
		if (trap.glsl_initialized)
			glsl_type_singleton_decref();
		openagcPsbcFreeOutput(output);
		result = trap.result;
	}
	current_error_trap = NULL;
	compiler_compile_end();
#if OPENAGC_PSBC_SERIALIZE_COMPILE
	pthread_mutex_unlock(&compiler_mutex);
#endif
	return result;
}

uint32_t PS5_SYSV_ABI openagcPsbcGetApiVersion(void)
{
	return OPENAGC_PSBC_API_VERSION;
}

uint32_t PS5_SYSV_ABI openagcPsbcGetCapabilities(void)
{
#if OPENAGC_PSBC_SERIALIZE_COMPILE
	return 0u;
#else
	return OPENAGC_PSBC_CAPABILITY_PARALLEL_COMPILE;
#endif
}

void PS5_SYSV_ABI openagcPsbcGetCompileTelemetry(
	OpenAgcPsbcCompileTelemetry *telemetry)
{
	if (!telemetry)
		return;
	telemetry->compile_calls = atomic_load_explicit(&compiler_compile_calls,
		memory_order_relaxed);
	telemetry->active_compiles = (uint32_t)atomic_load_explicit(
		&compiler_active_compiles, memory_order_relaxed);
	telemetry->max_active_compiles = (uint32_t)atomic_load_explicit(
		&compiler_max_active_compiles, memory_order_relaxed);
}

void PS5_SYSV_ABI openagcPsbcFreeOutput(OpenAgcPsbcOutput* output)
{
	if (!output)
		return;
	free(output->front_shader.data);
	free(output->shader.data);
	memset(output, 0, sizeof(*output));
}

const char* PS5_SYSV_ABI openagcPsbcResultString(OpenAgcPsbcResult result)
{
	switch (result) {
	case OPENAGC_PSBC_SUCCESS: return "success";
	case OPENAGC_PSBC_ERROR_INVALID_ARGUMENT: return "invalid argument";
	case OPENAGC_PSBC_ERROR_INVALID_SPIRV: return "invalid SPIR-V";
	case OPENAGC_PSBC_ERROR_UNSUPPORTED_STAGE: return "unsupported stage";
	case OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE: return "unsupported pipeline";
	case OPENAGC_PSBC_ERROR_LAYOUT_MISMATCH: return "pipeline layout mismatch";
	case OPENAGC_PSBC_ERROR_NIR: return "SPIR-V to NIR compilation failed";
	case OPENAGC_PSBC_ERROR_ACO: return "ACO compilation failed";
	case OPENAGC_PSBC_ERROR_OUT_OF_MEMORY: return "out of memory";
	case OPENAGC_PSBC_ERROR_INTERNAL: return "internal compiler error";
	default: return "unknown compiler result";
	}
}

#ifndef OPENAGC_PSBC_LIBRARY
static void* read_binary_file(const char* path, size_t* size)
{
	FILE* file = fopen(path, "rb");
	if (!file)
		fatalf("Failed to open input file with %s", strerror(errno));
	if (fseek(file, 0, SEEK_END) != 0)
		fatalf("Failed to seek input file with %s", strerror(errno));
	long length = ftell(file);
	if (length <= 0 || fseek(file, 0, SEEK_SET) != 0)
		fatal("Input file is empty or not seekable");
	void* data = malloc((size_t)length);
	if (!data)
		fatal("Failed to allocate input buffer");
	if (fread(data, 1, (size_t)length, file) != (size_t)length) {
		free(data);
		fatalf("Failed to read input file with %s", strerror(errno));
	}
	fclose(file);
	*size = (size_t)length;
	return data;
}

int main(int argc, char** argv)
{
	const CmdOptions opts = parsecmdoptions(argc, argv);
	if (opts.showhelp) {
		showhelp();
		return EXIT_SUCCESS;
	}
	if (!opts.inputfile || !opts.outputfile || opts.stage == MESA_SHADER_NONE)
		fatal("Input, output, and a valid shader stage are required");
	if (opts.ngg && opts.stage != MESA_SHADER_VERTEX &&
	    opts.stage != MESA_SHADER_TESS_EVAL && opts.stage != MESA_SHADER_GEOMETRY)
		fatal("--ngg-front is invalid for this shader stage");
	if (opts.stage == MESA_SHADER_GEOMETRY &&
	    (!opts.ngg || !opts.prevertexfile || !opts.nggfrontfile))
		fatal("geometry requires a pre-stage and --ngg-front");
	if (opts.stage == MESA_SHADER_TESS_CTRL &&
	    (!opts.prevertexfile || !opts.nggfrontfile || opts.ngg))
		fatal("tess-ctrl requires --pre-vertex and --merged-front");
	if (opts.stage == MESA_SHADER_TESS_EVAL && !opts.ngg)
		fatal("tess-eval requires --ngg-front");

	size_t input_size = 0;
	void* input = read_binary_file(opts.inputfile, &input_size);
	size_t pre_input_size = 0;
	void* pre_input = opts.prevertexfile ?
		read_binary_file(opts.prevertexfile, &pre_input_size) : NULL;
	OpenAgcPsbcOutput output = {0};
	OpenAgcPsbcResult result = compile_shader_internal(
		opts, input, input_size, pre_input, pre_input_size,
		NULL, 0, &output);
	free(pre_input);
	free(input);
	if (result != OPENAGC_PSBC_SUCCESS)
		fatalf("Shader compilation failed: %s", openagcPsbcResultString(result));
	write_binary_file(opts.outputfile, &output.shader);
	if (opts.nggfrontfile && output.front_shader.data)
		write_binary_file(opts.nggfrontfile, &output.front_shader);
	openagcPsbcFreeOutput(&output);
	return EXIT_SUCCESS;
}
#endif
