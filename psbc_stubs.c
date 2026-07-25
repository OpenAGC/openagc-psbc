/* PSBC: stubs for functions from files with too many driver dependencies */

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include "nir.h"
#include "nir/radv_nir_rt_stage_functions.h"

/* psbc_log — patched into Mesa's spirv_to_nir.c for debugging */
void psbc_log(const char* msg)
{
   fprintf(stderr, "[psbc] %s\n", msg);
}

/* From vk_nir.c */
bool nir_vk_is_not_xfb_output(const nir_variable *var)
{
   (void)var;
   return false;
}

/* From radv_debug_nir.c - minimal stub */
struct radv_debug_nir;
struct nir_builder;
void radv_build_printf_args(struct radv_debug_nir *debug_nir, struct nir_builder *b,
                            const char *format, uint32_t argc, const uint32_t *args)
{
   (void)debug_nir; (void)b; (void)format; (void)argc; (void)args;
}

/* From radv_nir_lower_ray_queries.c - stub */
struct nir_shader;
void radv_nir_lower_ray_queries(struct nir_shader *shader)
{
   (void)shader;
}

/* From radv_sampler.c - stub */
void radv_make_sampler_descriptor(void) {}

/* From vk_debug_report.c - stub */
void vk_debug_report(void) {}

/* From vk_sampler.c - stub */
void vk_sampler_state_init(void) {}

/* radv_get_rt_shader_entrypoint - from radv_nir_rt_stage_functions.c */
nir_function_impl *
radv_get_rt_shader_entrypoint(nir_shader *shader)
{
   nir_foreach_function_impl(impl, shader)
      if (impl->function->is_entrypoint || impl->function->is_exported)
         return impl;
   return NULL;
}

/* radv_parse_binary_debug_info */
void radv_parse_binary_debug_info(void) {}

/* vk_spirv_version - from vk_shader_module.c */
uint32_t vk_spirv_version(void) { return 0; }

/* vk_format stubs */
#include "util/format/u_formats.h"
enum pipe_format vk_format_to_pipe_format(int format) { return PIPE_FORMAT_NONE; }
void *vk_format_get_ycbcr_info(int format) { return NULL; }
