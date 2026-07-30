/* openagc-psbc — SPDX-License-Identifier: MIT */
#ifndef OPENAGC_PSBC_H
#define OPENAGC_PSBC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <agc_types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENAGC_PSBC_API_VERSION 13u
#define OPENAGC_PSBC_MAX_DESCRIPTOR_SETS 8u
#define OPENAGC_PSBC_MAX_DESCRIPTOR_BINDINGS 128u
#define OPENAGC_PSBC_MAX_VERTEX_ATTRIBUTES 32u
#define OPENAGC_PSBC_MAX_USER_SGPRS 64u
#define OPENAGC_PSBC_MAX_SPECIALIZATION_CONSTANTS 256u

typedef enum OpenAgcPsbcResult {
    OPENAGC_PSBC_SUCCESS = 0,
    OPENAGC_PSBC_ERROR_INVALID_ARGUMENT,
    OPENAGC_PSBC_ERROR_INVALID_SPIRV,
    OPENAGC_PSBC_ERROR_UNSUPPORTED_STAGE,
    OPENAGC_PSBC_ERROR_UNSUPPORTED_PIPELINE,
    OPENAGC_PSBC_ERROR_LAYOUT_MISMATCH,
    OPENAGC_PSBC_ERROR_NIR,
    OPENAGC_PSBC_ERROR_ACO,
    OPENAGC_PSBC_ERROR_OUT_OF_MEMORY,
    OPENAGC_PSBC_ERROR_INTERNAL
} OpenAgcPsbcResult;

typedef enum OpenAgcPsbcStage {
    OPENAGC_PSBC_STAGE_VERTEX = 0,
    OPENAGC_PSBC_STAGE_TESS_CONTROL,
    OPENAGC_PSBC_STAGE_TESS_EVALUATION,
    OPENAGC_PSBC_STAGE_GEOMETRY,
    OPENAGC_PSBC_STAGE_FRAGMENT,
    OPENAGC_PSBC_STAGE_COMPUTE
} OpenAgcPsbcStage;

typedef enum OpenAgcPsbcDescriptorType {
    OPENAGC_PSBC_DESCRIPTOR_SAMPLER = 0,
    OPENAGC_PSBC_DESCRIPTOR_COMBINED_IMAGE_SAMPLER,
    OPENAGC_PSBC_DESCRIPTOR_SAMPLED_IMAGE,
    OPENAGC_PSBC_DESCRIPTOR_STORAGE_IMAGE,
    OPENAGC_PSBC_DESCRIPTOR_UNIFORM_TEXEL_BUFFER,
    OPENAGC_PSBC_DESCRIPTOR_STORAGE_TEXEL_BUFFER,
    OPENAGC_PSBC_DESCRIPTOR_UNIFORM_BUFFER,
    OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER,
    OPENAGC_PSBC_DESCRIPTOR_INPUT_ATTACHMENT
} OpenAgcPsbcDescriptorType;

typedef enum OpenAgcPsbcVertexFormat {
    OPENAGC_PSBC_VERTEX_FORMAT_R32_SFLOAT = 0,
    OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT,
    OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT,
    OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32A32_SFLOAT,
    OPENAGC_PSBC_VERTEX_FORMAT_R8G8B8A8_UNORM,
    OPENAGC_PSBC_VERTEX_FORMAT_R16G16_SFLOAT,
    OPENAGC_PSBC_VERTEX_FORMAT_R16G16B16A16_SFLOAT
} OpenAgcPsbcVertexFormat;

typedef enum OpenAgcPsbcColorExportFormat {
    OPENAGC_PSBC_COLOR_EXPORT_DEFAULT = 0,
    OPENAGC_PSBC_COLOR_EXPORT_32_R = 1,
    OPENAGC_PSBC_COLOR_EXPORT_32_GR = 2,
    OPENAGC_PSBC_COLOR_EXPORT_FP16_ABGR = 4,
    OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR = 7,
    OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR = 8,
    OPENAGC_PSBC_COLOR_EXPORT_32_ABGR = 9,
} OpenAgcPsbcColorExportFormat;

typedef struct OpenAgcPsbcSpecializationConstant {
    uint32_t constant_id;
    uint32_t offset;
    size_t size;
} OpenAgcPsbcSpecializationConstant;

typedef struct OpenAgcPsbcDescriptorBinding {
    uint32_t set;
    uint32_t binding;
    OpenAgcPsbcDescriptorType type;
    uint32_t array_size;
} OpenAgcPsbcDescriptorBinding;

typedef enum OpenAgcPsbcVertexInputRate {
    OPENAGC_PSBC_VERTEX_INPUT_RATE_VERTEX = 0,
    OPENAGC_PSBC_VERTEX_INPUT_RATE_INSTANCE = 1,
} OpenAgcPsbcVertexInputRate;

typedef struct OpenAgcPsbcVertexAttribute {
    uint32_t location;
    uint32_t binding;
    uint32_t offset;
    uint32_t stride;
    OpenAgcPsbcVertexFormat format;
    OpenAgcPsbcVertexInputRate input_rate;
    uint32_t divisor;
} OpenAgcPsbcVertexAttribute;

typedef struct OpenAgcPsbcPipelineContext {
    const OpenAgcPsbcVertexAttribute *vertex_attributes;
    uint32_t vertex_attribute_count;
    const OpenAgcPsbcDescriptorBinding *descriptor_bindings;
    uint32_t descriptor_binding_count;
    uint32_t push_constant_size;
    uint32_t color_attachment_count;
    OpenAgcPsbcColorExportFormat color_export_formats[8];
    uint32_t rasterization_samples;
    uint32_t pixel_shader_sample_count;
    uint32_t tessellation_control_points;
    uint32_t tessellation_patches;
    bool dual_source_blend;
    bool enable_ngg;
    bool wave32;
    bool robust_buffer_access;
} OpenAgcPsbcPipelineContext;

typedef struct OpenAgcPsbcCompileInfo {
    uint32_t api_version;
    OpenAgcPsbcStage stage;
    const uint32_t *spirv;
    size_t spirv_size;
    const char *entry_point;
    OpenAgcPsbcStage pre_stage;
    const uint32_t *pre_spirv;
    size_t pre_spirv_size;
    const char *pre_entry_point;
    const OpenAgcPsbcSpecializationConstant *pre_specialization_constants;
    uint32_t pre_specialization_constant_count;
    const void *pre_specialization_data;
    size_t pre_specialization_data_size;
    /* Optional adjacent tessellation stage used only for interface linking. */
    OpenAgcPsbcStage interface_stage;
    const uint32_t *interface_spirv;
    size_t interface_spirv_size;
    const char *interface_entry_point;
    const OpenAgcPsbcSpecializationConstant *interface_specialization_constants;
    uint32_t interface_specialization_constant_count;
    const void *interface_specialization_data;
    size_t interface_specialization_data_size;
    const OpenAgcPsbcSpecializationConstant *specialization_constants;
    uint32_t specialization_constant_count;
    const void *specialization_data;
    size_t specialization_data_size;
    const OpenAgcPsbcPipelineContext *pipeline;
    bool optimize;
    bool verbose;
} OpenAgcPsbcCompileInfo;

typedef struct OpenAgcPsbcBinary {
    void *data;
    size_t size;
} OpenAgcPsbcBinary;

typedef enum OpenAgcPsbcUserSgprKind {
    OPENAGC_PSBC_USER_SGPR_DESCRIPTOR_SET = 0,
    OPENAGC_PSBC_USER_SGPR_PUSH_CONSTANT_POINTER,
    OPENAGC_PSBC_USER_SGPR_INLINE_PUSH_CONSTANT,
    OPENAGC_PSBC_USER_SGPR_VERTEX_BUFFER_TABLE,
    OPENAGC_PSBC_USER_SGPR_BASE_VERTEX,
    OPENAGC_PSBC_USER_SGPR_START_INSTANCE,
    OPENAGC_PSBC_USER_SGPR_INDIRECT_DESCRIPTOR_SETS,
    OPENAGC_PSBC_USER_SGPR_DRAW_INDEX
} OpenAgcPsbcUserSgprKind;

typedef struct OpenAgcPsbcUserSgpr {
    OpenAgcPsbcUserSgprKind kind;
    uint32_t index;
    uint32_t register_offset;
    uint32_t dword_count;
} OpenAgcPsbcUserSgpr;

typedef struct OpenAgcPsbcDescriptorMapping {
    uint32_t set;
    uint32_t binding;
    OpenAgcPsbcDescriptorType type;
    uint32_t array_size;
    uint32_t byte_offset;
    uint32_t byte_stride;
} OpenAgcPsbcDescriptorMapping;

typedef struct OpenAgcPsbcMetadata {
    uint32_t descriptor_mapping_count;
    OpenAgcPsbcDescriptorMapping
        descriptor_mappings[OPENAGC_PSBC_MAX_DESCRIPTOR_BINDINGS];
    uint32_t user_sgpr_count;
    OpenAgcPsbcUserSgpr user_sgprs[OPENAGC_PSBC_MAX_USER_SGPRS];
    uint32_t push_constant_size;
    uint64_t inline_push_constant_mask;
    uint32_t code_offset;
    uint32_t code_size;
    uint32_t front_code_offset;
    uint32_t front_code_size;
    uint32_t local_size_x;
    uint32_t local_size_y;
    uint32_t local_size_z;
    uint32_t vertex_descriptors_per_attribute;
    uint32_t tessellation_patch_count;
    uint32_t tessellation_input_control_points;
    uint32_t tessellation_output_control_points;
    uint32_t tessellation_vertex_output_count;
    uint32_t tessellation_control_output_count;
    uint32_t tessellation_primitive_mode;
    uint32_t tessellation_reads_factors;
    uint32_t tessellation_lds_size;
    uint32_t pixel_shader_sample_count;
} OpenAgcPsbcMetadata;

typedef struct OpenAgcPsbcOutput {
    OpenAgcPsbcBinary shader;
    OpenAgcPsbcBinary front_shader;
    OpenAgcPsbcMetadata metadata;
} OpenAgcPsbcOutput;

/*
 * Compiles one pipeline-contextualized SPIR-V stage.  The function is safe to
 * call concurrently; compiler work is serialized internally because the Mesa
 * type system used by this build is process-global.
 *
 * On every return with a non-NULL output, output is initialized.  A successful
 * result owns shader.data and, when present, front_shader.data.  The optional
 * interface stage participates in tessellation I/O linking but does not emit
 * another executable.  Release both outputs with openagcPsbcFreeOutput.
 * Inputs need only remain valid for this call.
 */
OpenAgcPsbcResult PS5_SYSV_ABI openagcPsbcCompile(
    const OpenAgcPsbcCompileInfo *compile_info,
    OpenAgcPsbcOutput *output);
void PS5_SYSV_ABI openagcPsbcFreeOutput(OpenAgcPsbcOutput *output);
const char *PS5_SYSV_ABI openagcPsbcResultString(OpenAgcPsbcResult result);

#ifdef __cplusplus
}
#endif
#endif
