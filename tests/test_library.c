#include "openagc_psbc.h"

#include <agc_shader.h>

#include <assert.h>
#include <pthread.h>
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
    assert(output->metadata.code_offset == record->code);
    assert(output->metadata.code_size == output->shader.size - record->code);
}

static void test_vertex(const uint32_t *spirv, size_t size)
{
    const OpenAgcPsbcVertexAttribute attributes[] = {
        {0, 0, 0, 20, OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT},
        {1, 0, 8, 20, OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT},
    };
    const OpenAgcPsbcPipelineContext pipeline = {
        .vertex_attributes = attributes,
        .vertex_attribute_count = 2,
        .color_attachment_count = 1,
    };
    const OpenAgcPsbcCompileInfo info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .stage = OPENAGC_PSBC_STAGE_VERTEX,
        .spirv = spirv,
        .spirv_size = size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    assert(openagcPsbcCompile(&info, &output) == OPENAGC_PSBC_SUCCESS);
    validate_record(&output);
    bool found_vertex_table = false;
    for (uint32_t i = 0; i < output.metadata.user_sgpr_count; ++i)
        found_vertex_table |= output.metadata.user_sgprs[i].kind ==
            OPENAGC_PSBC_USER_SGPR_VERTEX_BUFFER_TABLE;
    assert(found_vertex_table);
    openagcPsbcFreeOutput(&output);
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

static void test_resources(const uint32_t *spirv, size_t size)
{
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
    openagcPsbcFreeOutput(&output);
}

typedef struct CompileThread {
    const uint32_t *spirv;
    size_t size;
    OpenAgcPsbcResult result;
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
        .stage = OPENAGC_PSBC_STAGE_COMPUTE,
        .spirv = thread->spirv,
        .spirv_size = thread->size,
        .entry_point = "main",
        .pipeline = &pipeline,
        .optimize = true,
    };
    OpenAgcPsbcOutput output = {0};
    thread->result = openagcPsbcCompile(&info, &output);
    if (thread->result == OPENAGC_PSBC_SUCCESS)
        validate_record(&output);
    openagcPsbcFreeOutput(&output);
    return NULL;
}

static void test_concurrent_compile(const uint32_t *spirv, size_t size)
{
    enum { THREAD_COUNT = 4 };
    pthread_t threads[THREAD_COUNT];
    CompileThread inputs[THREAD_COUNT] = {0};
    for (uint32_t i = 0; i < THREAD_COUNT; ++i) {
        inputs[i].spirv = spirv;
        inputs[i].size = size;
        assert(pthread_create(&threads[i], NULL, compile_thread, &inputs[i]) == 0);
    }
    for (uint32_t i = 0; i < THREAD_COUNT; ++i) {
        assert(pthread_join(threads[i], NULL) == 0);
        assert(inputs[i].result == OPENAGC_PSBC_SUCCESS);
    }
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
    }
    assert(outputs[0].front_shader.size != outputs[1].front_shader.size ||
           memcmp(outputs[0].front_shader.data, outputs[1].front_shader.data,
                  outputs[0].front_shader.size) != 0);
    openagcPsbcFreeOutput(&outputs[0]);
    openagcPsbcFreeOutput(&outputs[1]);
}

int main(int argc, char **argv)
{
    assert(argc == 6);
    OpenAgcPsbcOutput output;
    memset(&output, 0xa5, sizeof(output));
    assert(openagcPsbcCompile(NULL, &output) ==
           OPENAGC_PSBC_ERROR_INVALID_ARGUMENT);
    assert(output.shader.data == NULL && output.front_shader.data == NULL);
    size_t vertex_size, fragment_size, compute_size, pre_vertex_size, geometry_size;
    uint32_t *vertex = read_spirv(argv[1], &vertex_size);
    uint32_t *fragment = read_spirv(argv[2], &fragment_size);
    uint32_t *compute = read_spirv(argv[3], &compute_size);
    uint32_t *pre_vertex = read_spirv(argv[4], &pre_vertex_size);
    uint32_t *geometry = read_spirv(argv[5], &geometry_size);
    test_vertex(vertex, vertex_size);
    test_specialization(fragment, fragment_size);
    test_resources(compute, compute_size);
    test_concurrent_compile(compute, compute_size);
    test_pre_stage_specialization(pre_vertex, pre_vertex_size,
                                  geometry, geometry_size);
    free(geometry);
    free(pre_vertex);
    free(compute);
    free(fragment);
    free(vertex);
    puts("openagc-psbc library API: PASS");
    return 0;
}
