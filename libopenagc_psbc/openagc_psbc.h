/* openagc-psbc — SPDX-License-Identifier: MIT */
#ifndef OPENAGC_PSBC_H
#define OPENAGC_PSBC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <agc_types.h>
#include <openagc/shader_reflection.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The library-call ABI is versioned independently from emitted reflection.
 * API 16 appended alpha_to_one to OpenAgcPsbcPipelineContext. API 17 marks
 * alpha-to-one in compiler reflection and omits unused pipeline-layout
 * descriptors from each stage's reflected resource contract. */
/* API 22 emits reflection v3, binding each address32 shader ABI artifact to
 * the compile request's high dword. */
#define OPENAGC_PSBC_API_VERSION 22u
/* Bump when a compiler change can alter a serialized executable artifact
 * without changing the callable API. Pipeline-cache consumers must reject a
 * payload from a different artifact version. */
#define OPENAGC_PSBC_ARTIFACT_VERSION 2u
#define OPENAGC_PSBC_MAX_DESCRIPTOR_SETS 8u
#define OPENAGC_PSBC_MAX_DESCRIPTOR_BINDINGS \
    AGC_SHADER_MAX_DESCRIPTOR_BINDINGS
#define OPENAGC_PSBC_MAX_VERTEX_ATTRIBUTES AGC_SHADER_MAX_VERTEX_INPUTS
#define OPENAGC_PSBC_MAX_USER_SGPRS AGC_SHADER_MAX_USER_SGPRS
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

/* Compilation is serialized by default because Mesa/ACO's complete global
 * state has not been qualified for concurrent Prospero use. Experimental
 * builds may opt into parallel compilation and advertise this capability only
 * after platform hardware qualification. */
#define OPENAGC_PSBC_CAPABILITY_PARALLEL_COMPILE (UINT32_C(1) << 0)

typedef struct OpenAgcPsbcCompileTelemetry {
    uint64_t compile_calls;
    uint32_t active_compiles;
    uint32_t max_active_compiles;
} OpenAgcPsbcCompileTelemetry;

typedef enum OpenAgcPsbcStage {
    OPENAGC_PSBC_STAGE_VERTEX = 0,
    OPENAGC_PSBC_STAGE_TESS_CONTROL,
    OPENAGC_PSBC_STAGE_TESS_EVALUATION,
    OPENAGC_PSBC_STAGE_GEOMETRY,
    OPENAGC_PSBC_STAGE_FRAGMENT,
    OPENAGC_PSBC_STAGE_COMPUTE
} OpenAgcPsbcStage;

typedef AgcShaderDescriptorType OpenAgcPsbcDescriptorType;
#define OPENAGC_PSBC_DESCRIPTOR_SAMPLER \
    AGC_SHADER_DESCRIPTOR_SAMPLER
#define OPENAGC_PSBC_DESCRIPTOR_COMBINED_IMAGE_SAMPLER \
    AGC_SHADER_DESCRIPTOR_COMBINED_IMAGE_SAMPLER
#define OPENAGC_PSBC_DESCRIPTOR_SAMPLED_IMAGE \
    AGC_SHADER_DESCRIPTOR_SAMPLED_IMAGE
#define OPENAGC_PSBC_DESCRIPTOR_STORAGE_IMAGE \
    AGC_SHADER_DESCRIPTOR_STORAGE_IMAGE
#define OPENAGC_PSBC_DESCRIPTOR_UNIFORM_TEXEL_BUFFER \
    AGC_SHADER_DESCRIPTOR_UNIFORM_TEXEL_BUFFER
#define OPENAGC_PSBC_DESCRIPTOR_STORAGE_TEXEL_BUFFER \
    AGC_SHADER_DESCRIPTOR_STORAGE_TEXEL_BUFFER
#define OPENAGC_PSBC_DESCRIPTOR_UNIFORM_BUFFER \
    AGC_SHADER_DESCRIPTOR_UNIFORM_BUFFER
#define OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER \
    AGC_SHADER_DESCRIPTOR_STORAGE_BUFFER
#define OPENAGC_PSBC_DESCRIPTOR_INPUT_ATTACHMENT \
    AGC_SHADER_DESCRIPTOR_INPUT_ATTACHMENT

typedef AgcShaderVertexFormat OpenAgcPsbcVertexFormat;
#define OPENAGC_PSBC_VERTEX_FORMAT_R32_SFLOAT \
    AGC_SHADER_VERTEX_FORMAT_R32_SFLOAT
#define OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT \
    AGC_SHADER_VERTEX_FORMAT_R32G32_SFLOAT
#define OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT \
    AGC_SHADER_VERTEX_FORMAT_R32G32B32_SFLOAT
#define OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32A32_SFLOAT \
    AGC_SHADER_VERTEX_FORMAT_R32G32B32A32_SFLOAT
#define OPENAGC_PSBC_VERTEX_FORMAT_R8G8B8A8_UNORM \
    AGC_SHADER_VERTEX_FORMAT_R8G8B8A8_UNORM
#define OPENAGC_PSBC_VERTEX_FORMAT_R16G16_SFLOAT \
    AGC_SHADER_VERTEX_FORMAT_R16G16_SFLOAT
#define OPENAGC_PSBC_VERTEX_FORMAT_R16G16B16A16_SFLOAT \
    AGC_SHADER_VERTEX_FORMAT_R16G16B16A16_SFLOAT

typedef AgcShaderColorExportFormat OpenAgcPsbcColorExportFormat;
#define OPENAGC_PSBC_COLOR_EXPORT_DEFAULT \
    AGC_SHADER_COLOR_EXPORT_DEFAULT
#define OPENAGC_PSBC_COLOR_EXPORT_32_R AGC_SHADER_COLOR_EXPORT_32_R
#define OPENAGC_PSBC_COLOR_EXPORT_32_GR AGC_SHADER_COLOR_EXPORT_32_GR
#define OPENAGC_PSBC_COLOR_EXPORT_FP16_ABGR \
    AGC_SHADER_COLOR_EXPORT_FP16_ABGR
#define OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR \
    AGC_SHADER_COLOR_EXPORT_UINT16_ABGR
#define OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR \
    AGC_SHADER_COLOR_EXPORT_SINT16_ABGR
#define OPENAGC_PSBC_COLOR_EXPORT_32_ABGR \
    AGC_SHADER_COLOR_EXPORT_32_ABGR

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

typedef AgcShaderVertexInputRate OpenAgcPsbcVertexInputRate;
#define OPENAGC_PSBC_VERTEX_INPUT_RATE_VERTEX \
    AGC_SHADER_VERTEX_INPUT_RATE_VERTEX
#define OPENAGC_PSBC_VERTEX_INPUT_RATE_INSTANCE \
    AGC_SHADER_VERTEX_INPUT_RATE_INSTANCE
typedef AgcShaderVertexInput OpenAgcPsbcVertexAttribute;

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
    /* Forces every fragment color export alpha component to 1.0. */
    bool alpha_to_one;
    /* Preserves ViewIndex and exports the selected view as the target layer. */
    bool multiview;
} OpenAgcPsbcPipelineContext;

typedef struct OpenAgcPsbcCompileInfo {
    uint32_t api_version;
    /* Required high dword for gfx1013 address32 shader ABI pointers. */
    uint32_t address32_hi;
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

typedef AgcShaderUserSgprKind OpenAgcPsbcUserSgprKind;
#define OPENAGC_PSBC_USER_SGPR_DESCRIPTOR_SET \
    AGC_SHADER_USER_SGPR_DESCRIPTOR_SET
#define OPENAGC_PSBC_USER_SGPR_PUSH_CONSTANT_POINTER \
    AGC_SHADER_USER_SGPR_PUSH_CONSTANT_POINTER
#define OPENAGC_PSBC_USER_SGPR_INLINE_PUSH_CONSTANT \
    AGC_SHADER_USER_SGPR_INLINE_PUSH_CONSTANT
#define OPENAGC_PSBC_USER_SGPR_VERTEX_BUFFER_TABLE \
    AGC_SHADER_USER_SGPR_VERTEX_BUFFER_TABLE
#define OPENAGC_PSBC_USER_SGPR_BASE_VERTEX \
    AGC_SHADER_USER_SGPR_BASE_VERTEX
#define OPENAGC_PSBC_USER_SGPR_START_INSTANCE \
    AGC_SHADER_USER_SGPR_START_INSTANCE
#define OPENAGC_PSBC_USER_SGPR_INDIRECT_DESCRIPTOR_SETS \
    AGC_SHADER_USER_SGPR_INDIRECT_DESCRIPTOR_SETS
#define OPENAGC_PSBC_USER_SGPR_DRAW_INDEX \
    AGC_SHADER_USER_SGPR_DRAW_INDEX
#define OPENAGC_PSBC_USER_SGPR_NUM_WORKGROUPS \
    AGC_SHADER_USER_SGPR_NUM_WORKGROUPS
#define OPENAGC_PSBC_USER_SGPR_VIEW_INDEX \
    AGC_SHADER_USER_SGPR_VIEW_INDEX
typedef AgcShaderUserSgpr OpenAgcPsbcUserSgpr;
typedef AgcShaderDescriptorMapping OpenAgcPsbcDescriptorMapping;
typedef AgcShaderReflection OpenAgcPsbcMetadata;

typedef struct OpenAgcPsbcOutput {
    OpenAgcPsbcBinary shader;
    OpenAgcPsbcBinary front_shader;
    OpenAgcPsbcMetadata metadata;
} OpenAgcPsbcOutput;

/*
 * Compiles one pipeline-contextualized SPIR-V stage. The function is safe to
 * call concurrently and normal builds compile concurrently. A platform build
 * serializes compilation unless an experimental build has explicitly enabled
 * and qualified concurrent Mesa/ACO work; query capabilities to distinguish
 * that opt-in path.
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
uint32_t PS5_SYSV_ABI openagcPsbcGetApiVersion(void);
uint32_t PS5_SYSV_ABI openagcPsbcGetCapabilities(void);
void PS5_SYSV_ABI openagcPsbcGetCompileTelemetry(
    OpenAgcPsbcCompileTelemetry *telemetry);
void PS5_SYSV_ABI openagcPsbcFreeOutput(OpenAgcPsbcOutput *output);
const char *PS5_SYSV_ABI openagcPsbcResultString(OpenAgcPsbcResult result);

#ifdef __cplusplus
}
#endif
#endif
