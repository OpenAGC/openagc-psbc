#include "openagc_psbc.h"

#include <agc_shader.h>
#include <agc_graphics.h>
#include <agc_registers.h>

#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t *read_spirv(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    assert(fseek(file, 0, SEEK_END) == 0);
    long length = ftell(file);
    assert(length > 0 && (length & 3) == 0);
    assert(fseek(file, 0, SEEK_SET) == 0);
    uint32_t *data = malloc((size_t)length);
    assert(data);
    assert(fread(data, 1, (size_t)length, file) == (size_t)length);
    fclose(file);
    *size = (size_t)length;
    return data;
}

static void validate_record(const OpenAgcPsbcOutput *output)
{
    assert(output->shader.data);
    assert(output->shader.size > sizeof(AgcShaderRecord));
    const AgcShaderRecord *record = output->shader.data;
    assert(record->magic == AGC_SHADER_RECORD_MAGIC);
    assert(record->version == AGC_SHADER_RECORD_VERSION_GEN5);
    assert(record->code >= sizeof(*record));
    assert(record->code < output->shader.size);
    assert((record->code & 255u) == 0u);
    assert(output->metadata.code_offset == record->code);
    assert(output->metadata.code_size == output->shader.size - record->code);
    assert(output->metadata.struct_size == sizeof(output->metadata));
    assert(output->metadata.version == AGC_SHADER_REFLECTION_VERSION);
    assert(output->metadata.compiler_api_version ==
           AGC_SHADER_COMPILER_API_VERSION);
    assert(output->metadata.address32_hi == AGC_GFX1013_ADDRESS32_HIGH);
    assert(output->metadata.shader_record_version == record->version);
    assert(output->metadata.stage < kAgcShaderStageCount);
    assert(output->metadata.wave_size == 32 ||
           output->metadata.wave_size == 64);
    assert(output->metadata.hash_algorithm == AGC_SHADER_HASH_FNV1A64);
    assert(output->metadata.code_hash != 0);
    assert(strcmp(output->metadata.entry_point, "main") == 0);
}

static void test_vertex(const uint32_t *spirv, size_t size)
{
    const OpenAgcPsbcVertexAttribute attributes[] = {
        {
            .location = 0,
            .binding = 2,
            .offset = 0,
            .stride = 8,
            .format = OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT,
        },
        {
            .location = 1,
            .binding = 0,
            .offset = 8,
            .stride = 20,
            .format = OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT,
            .input_rate = OPENAGC_PSBC_VERTEX_INPUT_RATE_INSTANCE,
            .divisor = 2,
        },
    };
    OpenAgcPsbcPipelineContext pipeline = {
        .vertex_attributes = attributes,
        .vertex_attribute_count = 2,
        .color_attachment_count = 1,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_VERTEX,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    OpenAgcPsbcOutput robust_output = {0};
    assert(openagcPsbcGetApiVersion() == OPENAGC_PSBC_API_VERSION);
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    OpenAgcPsbcCompileInfo alternate_address32 = info;
    alternate_address32.address32_hi = 3u;
    OpenAgcPsbcOutput alternate_address32_output = {0};
    assert(openagcPsbcCompile(&alternate_address32,
                              &alternate_address32_output) ==
           OPENAGC_PSBC_SUCCESS);
    assert(alternate_address32_output.metadata.address32_hi == 3u);
    assert(alternate_address32_output.metadata.stage_linkage_hash !=
           output.metadata.stage_linkage_hash);
    OpenAgcPsbcCompileInfo missing_address32 = info;
    missing_address32.address32_hi = 0u;
    OpenAgcPsbcOutput missing_address32_output = {0};
    assert(openagcPsbcCompile(&missing_address32,
                              &missing_address32_output) ==
           OPENAGC_PSBC_ERROR_INVALID_ARGUMENT);
    openagcPsbcFreeOutput(&alternate_address32_output);
    validate_record(&output);
    assert(output.metadata.vertex_descriptors_per_attribute == 0);
    assert(output.metadata.stage == kAgcShaderStageVs);
    assert(output.metadata.vertex_input_count == 2);
    assert(output.metadata.vertex_inputs[0].location == 0);
    assert(output.metadata.vertex_inputs[0].component_mask == 0x3);
    assert(output.metadata.vertex_inputs[1].location == 1);
    assert(output.metadata.vertex_inputs[1].component_mask == 0x7);
    bool found_vertex_table = false, found_start_instance = false;
    for (uint32_t i = 0; i < output.metadata.user_sgpr_count; ++i)
        if (output.metadata.user_sgprs[i].kind ==
            OPENAGC_PSBC_USER_SGPR_VERTEX_BUFFER_TABLE)
            found_vertex_table = true;
        else if (output.metadata.user_sgprs[i].kind ==
                 OPENAGC_PSBC_USER_SGPR_START_INSTANCE)
            found_start_instance = true;
    assert(found_vertex_table);
    assert(found_start_instance);
    pipeline.robust_buffer_access = true;
    assert(openagcPsbcCompile(&info, &robust_output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&robust_output);
    assert(robust_output.metadata.vertex_descriptors_per_attribute == 1);
    assert(output.shader.size != robust_output.shader.size ||
           memcmp(output.shader.data, robust_output.shader.data,
                  output.shader.size) != 0);
    openagcPsbcFreeOutput(&output);
    openagcPsbcFreeOutput(&robust_output);
    assert(!output.shader.data && output.shader.size == 0);
}

static void test_specialization(const uint32_t *spirv, size_t size)
{
    const OpenAgcPsbcPipelineContext pipeline = {.color_attachment_count = 1};
    const OpenAgcPsbcSpecializationConstant constant = {0, 0, sizeof(float)};
    float values[] = {1.0f, 2.0f};
    OpenAgcPsbcOutput outputs[2] = {0};
    for (uint32_t i = 0; i < 2; ++i) {
        OpenAgcPsbcCompileInfo info = {
            .api_version = OPENAGC_PSBC_API_VERSION,
            .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
            .stage = OPENAGC_PSBC_STAGE_FRAGMENT,
            .spirv = spirv,
            .spirv_size = size,
            .entry_point = "main",
            .specialization_constants = &constant,
            .specialization_constant_count = 1,
            .specialization_data = &values[i],
            .specialization_data_size = sizeof(float),
            .pipeline = &pipeline,
            .optimize = true,
        };
        assert(openagcPsbcCompile(&info, &outputs[i]) == OPENAGC_PSBC_SUCCESS);
        validate_record(&outputs[i]);
    }
    assert(outputs[0].shader.size == outputs[1].shader.size);
    assert(memcmp(outputs[0].shader.data, outputs[1].shader.data,
                  outputs[0].shader.size) != 0);
    openagcPsbcFreeOutput(&outputs[0]);
    openagcPsbcFreeOutput(&outputs[1]);
}

static void test_dual_source_blend(const uint32_t *spirv, size_t size,
                                   const uint32_t *vertex_spirv,
                                   size_t vertex_size)
{
    const OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
        .color_export_formats = {OPENAGC_PSBC_COLOR_EXPORT_FP16_ABGR},
        .rasterization_samples = 2,
        .pixel_shader_sample_count = 1,
        .dual_source_blend = true,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_FRAGMENT,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);

    const AgcShaderRecord *record = output.shader.data;
    const uint32_t *cx = (const uint32_t *)((const uint8_t *)record +
                                            record->cx_registers);
    bool found_dual_export = false;
    bool found_dual_format = false;
    for (uint32_t i = 0; i < record->num_cx_registers; ++i) {
        const uint32_t reg = cx[i * 2];
        const uint32_t value = cx[i * 2 + 1];
        if (reg == AGC_REG_DB_SHADER_CONTROL)
            found_dual_export =
                ((value >> AGC_REG_DB_SHADER_CONTROL_DUAL_EXPORT_ENABLE_SHIFT) &
                 AGC_REG_DB_SHADER_CONTROL_DUAL_EXPORT_ENABLE_MASK) != 0;
        else if (reg == AGC_REG_SPI_SHADER_COL_FORMAT)
            found_dual_format = (value & 0xffu) != 0 &&
                                (value & 0x0fu) == ((value >> 4) & 0x0fu);
    }
    assert(found_dual_export);
    assert(found_dual_format);
    openagcPsbcFreeOutput(&output);

    const OpenAgcPsbcCompileInfo vertex_info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_VERTEX,
        .spirv = vertex_spirv,
        .spirv_size = vertex_size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    assert(openagcPsbcCompile(&vertex_info, &output) ==
           OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert((output.metadata.flags &
            AGC_SHADER_REFLECTION_DUAL_SOURCE_EXPORT_BIT) == 0u);
    openagcPsbcFreeOutput(&output);
}

static void test_integer_color_export(const uint32_t *spirv, size_t size)
{
    OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
        .color_export_formats = {OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR},
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_FRAGMENT,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    const AgcShaderRecord *record = output.shader.data;
    const uint32_t *cx = (const uint32_t *)((const uint8_t *)record +
                                            record->cx_registers);
    bool found_format = false;
    for (uint32_t i = 0; i < record->num_cx_registers; ++i)
        if (cx[i * 2] == AGC_REG_SPI_SHADER_COL_FORMAT)
            found_format = cx[i * 2 + 1] ==
                OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR;
    assert(found_format);
    assert(output.metadata.stage == kAgcShaderStagePs);
    assert(output.metadata.color_export_count == 1);
    assert(output.metadata.color_exports[0].format ==
           AGC_SHADER_COLOR_EXPORT_UINT16_ABGR);
    assert(output.metadata.color_exports[0].component_class ==
           AGC_SHADER_COMPONENT_UINT);
    assert(output.metadata.color_exports[0].write_mask != 0);
    openagcPsbcFreeOutput(&output);

    pipeline.color_export_formats[0] =
        (OpenAgcPsbcColorExportFormat)6;
    assert(openagcPsbcCompile(&info, &output) ==
           OPENAGC_PSBC_ERROR_INVALID_ARGUMENT);
    assert(!output.shader.data);
}

static void test_typed_integer_color_export(const uint32_t *spirv, size_t size,
                                            OpenAgcPsbcColorExportFormat format,
                                            AgcShaderComponentClass class)
{
    OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
        .color_export_formats = {format},
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_FRAGMENT,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert(output.metadata.color_export_count == 1);
    assert(output.metadata.color_exports[0].format == format);
    assert(output.metadata.color_exports[0].component_class == class);
    assert(output.metadata.color_exports[0].write_mask == 0xfu);
    openagcPsbcFreeOutput(&output);
}

static void test_sample_shading(const uint32_t *spirv, size_t size,
                                const uint32_t *ordinary_spirv,
                                size_t ordinary_size)
{
    OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
        .rasterization_samples = 4,
        .pixel_shader_sample_count = 1,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_FRAGMENT,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert(output.metadata.pixel_shader_sample_count == 4);
    assert(output.metadata.flags &
           AGC_SHADER_REFLECTION_USES_SAMPLE_SHADING_BIT);
    openagcPsbcFreeOutput(&output);

    pipeline.pixel_shader_sample_count = 2;
    OpenAgcPsbcCompileInfo ordinary_info = info;
    ordinary_info.spirv = ordinary_spirv;
    ordinary_info.spirv_size = ordinary_size;
    assert(openagcPsbcCompile(&ordinary_info, &output) ==
           OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert(output.metadata.pixel_shader_sample_count == 2);
    assert(output.metadata.flags &
           AGC_SHADER_REFLECTION_USES_SAMPLE_SHADING_BIT);
    openagcPsbcFreeOutput(&output);

    pipeline.rasterization_samples = 8;
    pipeline.pixel_shader_sample_count = 1;
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert(output.metadata.pixel_shader_sample_count == 8);
    assert(output.metadata.flags &
           AGC_SHADER_REFLECTION_USES_SAMPLE_SHADING_BIT);
    openagcPsbcFreeOutput(&output);

    pipeline.rasterization_samples = 2;
    pipeline.pixel_shader_sample_count = 1;
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert(output.metadata.pixel_shader_sample_count == 2);
    assert(output.metadata.flags &
           AGC_SHADER_REFLECTION_USES_SAMPLE_SHADING_BIT);
    openagcPsbcFreeOutput(&output);

    pipeline.rasterization_samples = 1;
    pipeline.pixel_shader_sample_count = 4;
    assert(openagcPsbcCompile(&info, &output) ==
           OPENAGC_PSBC_ERROR_INVALID_ARGUMENT);
}

static void test_alpha_to_one(const uint32_t *spirv, size_t size)
{
    OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_FRAGMENT,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput ordinary = {0};
    OpenAgcPsbcOutput forced = {0};
    assert(openagcPsbcCompile(&info, &ordinary) == OPENAGC_PSBC_SUCCESS);
    pipeline.alpha_to_one = true;
    assert(openagcPsbcCompile(&info, &forced) == OPENAGC_PSBC_SUCCESS);
    validate_record(&ordinary);
    validate_record(&forced);
    assert((ordinary.metadata.flags &
            AGC_SHADER_REFLECTION_ALPHA_TO_ONE_BIT) == 0u);
    assert((forced.metadata.flags &
            AGC_SHADER_REFLECTION_ALPHA_TO_ONE_BIT) != 0u);
    assert(ordinary.shader.size != forced.shader.size ||
           memcmp(ordinary.shader.data, forced.shader.data,
                  ordinary.shader.size) != 0);
    openagcPsbcFreeOutput(&ordinary);
    openagcPsbcFreeOutput(&forced);
}

static void test_resources(const uint32_t *spirv, size_t size)
{
    const OpenAgcPsbcDescriptorBinding bindings[] = {
        {
            .set = 1,
            .binding = 3,
            .type = OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER,
            .array_size = 1,
        },
        {
            .set = 2,
            .binding = 0,
            .type = OPENAGC_PSBC_DESCRIPTOR_COMBINED_IMAGE_SAMPLER,
            .array_size = 1,
        },
        {
            .set = 2,
            .binding = 128,
            .type = OPENAGC_PSBC_DESCRIPTOR_SAMPLER,
            .array_size = 1,
        },
    };
    const OpenAgcPsbcPipelineContext pipeline = {
        .descriptor_bindings = bindings,
        .descriptor_binding_count = 3,
        .push_constant_size = 4,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_COMPUTE,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert(output.metadata.descriptor_mapping_count == 1);
    assert(output.metadata.descriptor_mappings[0].set == 1);
    assert(output.metadata.descriptor_mappings[0].binding == 3);
    assert(output.metadata.descriptor_mappings[0].byte_stride == 16);
    assert(output.metadata.push_constant_size == 4);
    assert(output.metadata.push_constant_range_count == 1);
    assert(output.metadata.push_constant_ranges[0].offset == 0);
    assert(output.metadata.push_constant_ranges[0].size == 4);
    assert(output.metadata.push_constant_ranges[0].alignment == 4);
    assert(output.metadata.local_size_x == 1);
    assert(output.metadata.local_size_y == 1);
    assert(output.metadata.local_size_z == 1);
    bool found_set = false, found_push = false;
    for (uint32_t i = 0; i < output.metadata.user_sgpr_count; ++i) {
        found_set |= output.metadata.user_sgprs[i].kind ==
            OPENAGC_PSBC_USER_SGPR_DESCRIPTOR_SET;
        found_push |= output.metadata.user_sgprs[i].kind ==
            OPENAGC_PSBC_USER_SGPR_PUSH_CONSTANT_POINTER ||
            output.metadata.user_sgprs[i].kind ==
            OPENAGC_PSBC_USER_SGPR_INLINE_PUSH_CONSTANT;
    }
    assert(found_set && found_push);
    assert(output.metadata.stage == kAgcShaderStageCs);
    openagcPsbcFreeOutput(&output);
}

static void test_draw_parameters(const uint32_t *spirv, size_t size)
{
    const OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_VERTEX,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    uint32_t base_vertex = UINT32_MAX;
    uint32_t start_instance = UINT32_MAX;
    uint32_t draw_index = UINT32_MAX;

    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    for (uint32_t i = 0; i < output.metadata.user_sgpr_count; ++i) {
        const OpenAgcPsbcUserSgpr *sgpr = &output.metadata.user_sgprs[i];
        if (sgpr->kind == OPENAGC_PSBC_USER_SGPR_BASE_VERTEX) {
            assert(sgpr->dword_count == 1);
            base_vertex = sgpr->register_offset;
        } else if (sgpr->kind == OPENAGC_PSBC_USER_SGPR_START_INSTANCE) {
            assert(sgpr->dword_count == 1);
            start_instance = sgpr->register_offset;
        } else if (sgpr->kind == OPENAGC_PSBC_USER_SGPR_DRAW_INDEX) {
            assert(sgpr->dword_count == 1);
            draw_index = sgpr->register_offset;
        }
    }
    assert(base_vertex != UINT32_MAX);
    assert(draw_index == base_vertex + 1);
    assert(start_instance == draw_index + 1);
    assert(output.metadata.system_sgpr_mask &
           AGC_SHADER_SYSTEM_SGPR_BASE_VERTEX_BIT);
    assert(output.metadata.system_sgpr_mask &
           AGC_SHADER_SYSTEM_SGPR_DRAW_INDEX_BIT);
    assert(output.metadata.system_sgpr_mask &
           AGC_SHADER_SYSTEM_SGPR_START_INSTANCE_BIT);
    openagcPsbcFreeOutput(&output);
}

static void test_multiview(const uint32_t *vertex_spirv, size_t vertex_size,
                           const uint32_t *fragment_spirv,
                           size_t fragment_size)
{
    const OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
        .multiview = true,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_VERTEX,
        .spirv = vertex_spirv,
        .spirv_size = vertex_size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    bool found_view_index = false;

    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    for (uint32_t i = 0; i < output.metadata.user_sgpr_count; ++i) {
        const OpenAgcPsbcUserSgpr *sgpr = &output.metadata.user_sgprs[i];
        if (sgpr->kind != OPENAGC_PSBC_USER_SGPR_VIEW_INDEX)
            continue;
        assert(sgpr->index == 0);
        assert(sgpr->dword_count == 1);
        found_view_index = true;
    }
    assert(found_view_index);
    assert(output.metadata.system_sgpr_mask &
           AGC_SHADER_SYSTEM_SGPR_VIEW_INDEX_BIT);
    openagcPsbcFreeOutput(&output);

    OpenAgcPsbcCompileInfo fragment_info = info;
    fragment_info.stage = OPENAGC_PSBC_STAGE_FRAGMENT;
    fragment_info.spirv = fragment_spirv;
    fragment_info.spirv_size = fragment_size;
    memset(&output, 0, sizeof(output));
    assert(openagcPsbcCompile(&fragment_info, &output) ==
           OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    openagcPsbcFreeOutput(&output);
}

typedef struct CompileThread {
    const uint32_t *spirv;
    size_t size;
    OpenAgcPsbcResult result;
    uint64_t code_hash;
    uint64_t linkage_hash;
} CompileThread;

static void *compile_thread(void *data)
{
    CompileThread *thread = data;
    const OpenAgcPsbcDescriptorBinding binding = {
        .set = 1,
        .binding = 3,
        .type = OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER,
        .array_size = 1,
    };
    const OpenAgcPsbcPipelineContext pipeline = {
        .descriptor_bindings = &binding,
        .descriptor_binding_count = 1,
        .push_constant_size = 4,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_COMPUTE,
        .spirv = thread->spirv,
        .spirv_size = thread->size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    thread->result = openagcPsbcCompile(&info, &output);
    if (thread->result == OPENAGC_PSBC_SUCCESS) {
        validate_record(&output);
        thread->code_hash = output.metadata.code_hash;
        thread->linkage_hash = output.metadata.stage_linkage_hash;
    }
    openagcPsbcFreeOutput(&output);
    return NULL;
}

static void test_concurrent_compile(const uint32_t *spirv, size_t size)
{
    enum { THREAD_COUNT = 8, ROUND_COUNT = 4 };
    OpenAgcPsbcCompileTelemetry before = {0};
    OpenAgcPsbcCompileTelemetry after = {0};
    openagcPsbcGetCompileTelemetry(&before);
    pthread_t threads[THREAD_COUNT];
    uint64_t expected_code_hash = 0;
    uint64_t expected_linkage_hash = 0;
    for (uint32_t round = 0; round < ROUND_COUNT; ++round) {
        CompileThread inputs[THREAD_COUNT] = {0};
        for (uint32_t i = 0; i < THREAD_COUNT; ++i) {
            inputs[i].spirv = spirv;
            inputs[i].size = size;
            assert(pthread_create(&threads[i], NULL, compile_thread,
                                  &inputs[i]) == 0);
        }
        for (uint32_t i = 0; i < THREAD_COUNT; ++i) {
            assert(pthread_join(threads[i], NULL) == 0);
            assert(inputs[i].result == OPENAGC_PSBC_SUCCESS);
            if (!expected_code_hash) {
                expected_code_hash = inputs[i].code_hash;
                expected_linkage_hash = inputs[i].linkage_hash;
            }
            assert(inputs[i].code_hash == expected_code_hash);
            assert(inputs[i].linkage_hash == expected_linkage_hash);
        }
    }
    openagcPsbcGetCompileTelemetry(&after);
    assert(after.active_compiles == 0u);
    assert(after.compile_calls >= before.compile_calls +
           THREAD_COUNT * ROUND_COUNT);
    if (openagcPsbcGetCapabilities() &
        OPENAGC_PSBC_CAPABILITY_PARALLEL_COMPILE)
        assert(after.max_active_compiles >= 2u);
    else
        assert(after.max_active_compiles <= 1u);
}

static void test_pre_stage_specialization(const uint32_t *vertex,
                                          size_t vertex_size,
                                          const uint32_t *geometry,
                                          size_t geometry_size)
{
    const OpenAgcPsbcPipelineContext pipeline = {
        .color_attachment_count = 1,
        .enable_ngg = true,
        .wave32 = true,
    };
    const OpenAgcPsbcSpecializationConstant constant = {7, 0, sizeof(float)};
    float values[] = {0.5f, 0.75f};
    OpenAgcPsbcOutput outputs[2] = {0};
    for (uint32_t i = 0; i < 2; ++i) {
        const OpenAgcPsbcCompileInfo info = {
            .api_version = OPENAGC_PSBC_API_VERSION,
            .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
            .stage = OPENAGC_PSBC_STAGE_GEOMETRY,
            .spirv = geometry,
            .spirv_size = geometry_size,
            .entry_point = "main",
            .pre_stage = OPENAGC_PSBC_STAGE_VERTEX,
            .pre_spirv = vertex,
            .pre_spirv_size = vertex_size,
            .pre_entry_point = "main",
            .pre_specialization_constants = &constant,
            .pre_specialization_constant_count = 1,
            .pre_specialization_data = &values[i],
            .pre_specialization_data_size = sizeof(values[i]),
            .pipeline = &pipeline,
            .optimize = true,
        };
        assert(openagcPsbcCompile(&info, &outputs[i]) == OPENAGC_PSBC_SUCCESS);
        validate_record(&outputs[i]);
        assert(outputs[i].front_shader.data && outputs[i].front_shader.size);
        assert(outputs[i].metadata.front_stage == kAgcShaderStageVs);
        assert(outputs[i].metadata.geometry_input_primitive ==
               AGC_SHADER_PRIMITIVE_TRIANGLES);
        assert(outputs[i].metadata.geometry_output_primitive ==
               AGC_SHADER_PRIMITIVE_TRIANGLE_STRIP);
        assert(outputs[i].metadata.geometry_vertices_in == 3);
        assert(outputs[i].metadata.geometry_vertices_out == 3);
        assert(outputs[i].metadata.geometry_invocations == 1);
        assert(outputs[i].metadata.push_constant_size == 0u);
        assert(outputs[i].metadata.descriptor_mapping_count == 0u);
        for (uint32_t user = 0u;
             user < outputs[i].metadata.user_sgpr_count; ++user) {
            assert(outputs[i].metadata.user_sgprs[user].kind !=
                   OPENAGC_PSBC_USER_SGPR_PUSH_CONSTANT_POINTER);
            assert(outputs[i].metadata.user_sgprs[user].kind !=
                   OPENAGC_PSBC_USER_SGPR_INDIRECT_DESCRIPTOR_SETS);
        }
    }
    assert(outputs[0].front_shader.size != outputs[1].front_shader.size ||
           memcmp(outputs[0].front_shader.data, outputs[1].front_shader.data,
                  outputs[0].front_shader.size) != 0);
    openagcPsbcFreeOutput(&outputs[0]);
    openagcPsbcFreeOutput(&outputs[1]);
}

static void test_tessellation_metadata(const uint32_t *vertex,
                                       size_t vertex_size,
                                       const uint32_t *tess_control,
                                       size_t tess_control_size,
                                       const uint32_t *tess_evaluation,
                                       size_t tess_evaluation_size,
                                       const uint32_t *geometry,
                                       size_t geometry_size)
{
    const OpenAgcPsbcDescriptorBinding hull_probe_binding = {
        .set = 0,
        .binding = 0,
        .type = OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER,
        .array_size = 1,
    };
    const OpenAgcPsbcPipelineContext control_pipeline = {
        .descriptor_bindings = &hull_probe_binding,
        .descriptor_binding_count = 1,
        .color_attachment_count = 1,
        .tessellation_control_points = 3,
        .tessellation_patches = 8,
        .enable_ngg = false,
        .wave32 = true,
    };
    const OpenAgcPsbcPipelineContext evaluation_pipeline = {
        .color_attachment_count = 1,
        .tessellation_control_points = 3,
        .tessellation_patches = 8,
        .enable_ngg = true,
        .wave32 = true,
    };
    const OpenAgcPsbcCompileInfo control_info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_TESS_CONTROL,
        .spirv = tess_control,
        .spirv_size = tess_control_size,
        .entry_point = "main",
        .pre_stage = OPENAGC_PSBC_STAGE_VERTEX,
        .pre_spirv = vertex,
        .pre_spirv_size = vertex_size,
        .pre_entry_point = "main",
        .interface_stage = OPENAGC_PSBC_STAGE_TESS_EVALUATION,
        .interface_spirv = tess_evaluation,
        .interface_spirv_size = tess_evaluation_size,
        .interface_entry_point = "main",
        .pipeline = &control_pipeline,
        .optimize = true,
    };
    const OpenAgcPsbcCompileInfo evaluation_info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_TESS_EVALUATION,
        .spirv = tess_evaluation,
        .spirv_size = tess_evaluation_size,
        .entry_point = "main",
        .interface_stage = OPENAGC_PSBC_STAGE_TESS_CONTROL,
        .interface_spirv = tess_control,
        .interface_spirv_size = tess_control_size,
        .interface_entry_point = "main",
        .pipeline = &evaluation_pipeline,
        .optimize = true,
    };
    const OpenAgcPsbcCompileInfo geometry_info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_GEOMETRY,
        .spirv = geometry,
        .spirv_size = geometry_size,
        .entry_point = "main",
        .pre_stage = OPENAGC_PSBC_STAGE_TESS_EVALUATION,
        .pre_spirv = tess_evaluation,
        .pre_spirv_size = tess_evaluation_size,
        .pre_entry_point = "main",
        .interface_stage = OPENAGC_PSBC_STAGE_TESS_CONTROL,
        .interface_spirv = tess_control,
        .interface_spirv_size = tess_control_size,
        .interface_entry_point = "main",
        .pipeline = &evaluation_pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput control = {0};
    OpenAgcPsbcOutput evaluation = {0};
    OpenAgcPsbcOutput geometry_output = {0};

    OpenAgcPsbcResult control_result =
        openagcPsbcCompile(&control_info, &control);
    if (control_result != OPENAGC_PSBC_SUCCESS)
        fprintf(stderr, "TCS compile failed: %s\n",
                openagcPsbcResultString(control_result));
    assert(control_result == OPENAGC_PSBC_SUCCESS);
    assert(openagcPsbcCompile(&evaluation_info, &evaluation) ==
           OPENAGC_PSBC_SUCCESS);
    assert(openagcPsbcCompile(&geometry_info, &geometry_output) ==
           OPENAGC_PSBC_SUCCESS);
    OpenAgcPsbcCompileInfo invalid_interface = control_info;
    OpenAgcPsbcOutput invalid_output = {0};
    invalid_interface.interface_stage = OPENAGC_PSBC_STAGE_FRAGMENT;
    assert(openagcPsbcCompile(&invalid_interface, &invalid_output) ==
           OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE);
    validate_record(&control);
    validate_record(&evaluation);
    validate_record(&geometry_output);
    assert(control.front_shader.data && control.front_shader.size);
    assert(geometry_output.front_shader.data &&
           geometry_output.front_shader.size);
    assert(control.metadata.front_stage == kAgcShaderStageVs);
    assert(evaluation.metadata.front_stage == kAgcShaderStageDs);
    assert(geometry_output.metadata.front_stage == kAgcShaderStageDs);
    assert(geometry_output.metadata.geometry_input_primitive ==
           AGC_SHADER_PRIMITIVE_TRIANGLES);
    assert(geometry_output.metadata.geometry_output_primitive ==
           AGC_SHADER_PRIMITIVE_TRIANGLE_STRIP);
    assert(geometry_output.metadata.geometry_vertices_in == 3);
    assert(geometry_output.metadata.geometry_vertices_out == 3);
    assert(geometry_output.metadata.geometry_invocations == 1);
    assert(control.metadata.tessellation_patch_count == 8);
    assert(control.metadata.tessellation_input_control_points == 3);
    assert(control.metadata.tessellation_output_control_points == 3);
    assert(control.metadata.tessellation_vertex_output_count == 2);
    assert(control.metadata.tessellation_control_output_count == 1);
    assert(control.metadata.tessellation_lds_size > 0);
    assert(control.metadata.tessellation_lds_size <= 65536);
    assert(control.metadata.descriptor_mapping_count == 1);
    assert(control.metadata.descriptor_mappings[0].set == 0);
    assert(control.metadata.descriptor_mappings[0].binding == 0);
    uint32_t descriptor_register = UINT32_MAX;
    for (uint32_t i = 0; i < control.metadata.user_sgpr_count; ++i) {
        const OpenAgcPsbcUserSgpr *sgpr =
            &control.metadata.user_sgprs[i];
        if (sgpr->kind ==
                OPENAGC_PSBC_USER_SGPR_INDIRECT_DESCRIPTOR_SETS &&
            sgpr->index == 0 && sgpr->dword_count == 1)
            descriptor_register = sgpr->register_offset;
    }
    assert(descriptor_register != UINT32_MAX);
    assert(evaluation.metadata.tessellation_patch_count == 8);
    assert(evaluation.metadata.tessellation_output_control_points == 3);
    assert(evaluation.metadata.tessellation_primitive_mode == 1);
    assert(evaluation.metadata.tessellation_reads_factors == 0);
    assert(geometry_output.metadata.tessellation_patch_count == 8);
    assert(geometry_output.metadata.tessellation_output_control_points == 3);
    assert(geometry_output.metadata.tessellation_primitive_mode == 1);
    assert(geometry_output.metadata.tessellation_reads_factors == 0);
    openagcPsbcFreeOutput(&geometry_output);
    openagcPsbcFreeOutput(&evaluation);
    openagcPsbcFreeOutput(&control);
}

static void test_tessellation_linked_locations(
    const uint32_t *vertex, size_t vertex_size,
    const uint32_t *tess_control, size_t tess_control_size,
    const uint32_t *tess_evaluation, size_t tess_evaluation_size)
{
    const OpenAgcPsbcVertexAttribute attributes[] = {
        {0, 0, 0, 20, OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT},
        {1, 0, 8, 20, OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT},
    };
    const OpenAgcPsbcPipelineContext pipeline = {
        .vertex_attributes = attributes,
        .vertex_attribute_count = 2,
        .color_attachment_count = 1,
        .tessellation_control_points = 3,
        .tessellation_patches = 8,
        .wave32 = true,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
        .stage = OPENAGC_PSBC_STAGE_TESS_CONTROL,
        .spirv = tess_control,
        .spirv_size = tess_control_size,
        .entry_point = "main",
        .pre_stage = OPENAGC_PSBC_STAGE_VERTEX,
        .pre_spirv = vertex,
        .pre_spirv_size = vertex_size,
        .pre_entry_point = "main",
        .interface_stage = OPENAGC_PSBC_STAGE_TESS_EVALUATION,
        .interface_spirv = tess_evaluation,
        .interface_spirv_size = tess_evaluation_size,
        .interface_entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    assert(output.metadata.tessellation_vertex_output_count == 5);
    assert(output.metadata.tessellation_control_output_count == 2);
    assert(output.metadata.tessellation_lds_size > 0);
    assert(output.metadata.tessellation_lds_size <= 65536);
    openagcPsbcFreeOutput(&output);
}

int main(int argc, char **argv)
{
    assert(argc == 18);
    OpenAgcPsbcOutput output;
    memset(&output, 0xa5, sizeof(output));
    assert(openagcPsbcCompile(NULL, &output) ==
           OPENAGC_PSBC_ERROR_INVALID_ARGUMENT);
    assert(output.shader.data == NULL && output.front_shader.data == NULL);
    size_t vertex_size, fragment_size, compute_size, pre_vertex_size;
    size_t geometry_size, tess_vertex_size, tess_control_size;
    size_t tess_evaluation_size, linked_control_size, linked_evaluation_size;
    size_t draw_parameters_size, dual_source_size, sample_shading_size;
    size_t integer_uint_size, integer_sint_size, multiview_size,
           multiview_fragment_size;
    uint32_t *vertex = read_spirv(argv[1], &vertex_size);
    uint32_t *fragment = read_spirv(argv[2], &fragment_size);
    uint32_t *compute = read_spirv(argv[3], &compute_size);
    uint32_t *pre_vertex = read_spirv(argv[4], &pre_vertex_size);
    uint32_t *geometry = read_spirv(argv[5], &geometry_size);
    uint32_t *tess_vertex = read_spirv(argv[6], &tess_vertex_size);
    uint32_t *tess_control = read_spirv(argv[7], &tess_control_size);
    uint32_t *tess_evaluation = read_spirv(argv[8], &tess_evaluation_size);
    uint32_t *linked_control = read_spirv(argv[9], &linked_control_size);
    uint32_t *linked_evaluation =
        read_spirv(argv[10], &linked_evaluation_size);
    uint32_t *draw_parameters = read_spirv(argv[11], &draw_parameters_size);
    uint32_t *dual_source = read_spirv(argv[12], &dual_source_size);
    uint32_t *sample_shading = read_spirv(argv[13], &sample_shading_size);
    uint32_t *integer_uint = read_spirv(argv[14], &integer_uint_size);
    uint32_t *integer_sint = read_spirv(argv[15], &integer_sint_size);
    uint32_t *multiview = read_spirv(argv[16], &multiview_size);
    uint32_t *multiview_fragment =
        read_spirv(argv[17], &multiview_fragment_size);
    test_vertex(vertex, vertex_size);
    test_specialization(fragment, fragment_size);
    test_resources(compute, compute_size);
    test_concurrent_compile(compute, compute_size);
    test_pre_stage_specialization(pre_vertex, pre_vertex_size,
                                  geometry, geometry_size);
    test_tessellation_metadata(tess_vertex, tess_vertex_size,
                               tess_control, tess_control_size,
                               tess_evaluation, tess_evaluation_size,
                               geometry, geometry_size);
    test_tessellation_linked_locations(
        vertex, vertex_size, linked_control, linked_control_size,
        linked_evaluation, linked_evaluation_size);
    test_draw_parameters(draw_parameters, draw_parameters_size);
    test_multiview(multiview, multiview_size, multiview_fragment,
                   multiview_fragment_size);
    test_dual_source_blend(dual_source, dual_source_size,
                           vertex, vertex_size);
    test_integer_color_export(fragment, fragment_size);
    test_typed_integer_color_export(integer_uint, integer_uint_size,
        OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR, AGC_SHADER_COMPONENT_UINT);
    test_typed_integer_color_export(integer_sint, integer_sint_size,
        OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR, AGC_SHADER_COMPONENT_SINT);
    test_typed_integer_color_export(integer_uint, integer_uint_size,
        OPENAGC_PSBC_COLOR_EXPORT_32_R, AGC_SHADER_COMPONENT_UINT);
    test_typed_integer_color_export(integer_sint, integer_sint_size,
        OPENAGC_PSBC_COLOR_EXPORT_32_R, AGC_SHADER_COMPONENT_SINT);
    test_sample_shading(sample_shading, sample_shading_size,
                        fragment, fragment_size);
    test_alpha_to_one(sample_shading, sample_shading_size);
    free(multiview);
    free(multiview_fragment);
    free(integer_sint);
    free(integer_uint);
    free(sample_shading);
    free(dual_source);
    free(draw_parameters);
    free(linked_evaluation);
    free(linked_control);
    free(tess_evaluation);
    free(tess_control);
    free(tess_vertex);
    free(geometry);
    free(pre_vertex);
    free(compute);
    free(fragment);
    free(vertex);
    puts("openagc-psbc library API: PASS");
    return 0;
}
