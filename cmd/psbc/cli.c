/* openagc-psbc CLI — thin file/argument adapter for libopenagc_psbc. */

#include "openagc_psbc.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct CliOptions {
    const char *input_path;
    const char *pre_input_path;
    const char *output_path;
    const char *front_output_path;
    const char *entry_point;
    OpenAgcPsbcStage stage;
    OpenAgcPsbcStage pre_stage;
    bool has_stage;
    bool has_pre_stage;
    bool optimize;
    bool verbose;
    OpenAgcPsbcPipelineContext pipeline;
    OpenAgcPsbcVertexAttribute
        attributes[OPENAGC_PSBC_MAX_VERTEX_ATTRIBUTES];
    uint32_t color_export_count;
} CliOptions;

static void fail(const char *message)
{
    fprintf(stderr, "openagc-psbc: %s\n", message);
    exit(EXIT_FAILURE);
}

static OpenAgcPsbcStage parse_stage(const char *name, bool *valid)
{
    *valid = true;
    if (!strcmp(name, "vertex")) return OPENAGC_PSBC_STAGE_VERTEX;
    if (!strcmp(name, "tess-ctrl")) return OPENAGC_PSBC_STAGE_TESS_CONTROL;
    if (!strcmp(name, "tess-eval")) return OPENAGC_PSBC_STAGE_TESS_EVALUATION;
    if (!strcmp(name, "geometry")) return OPENAGC_PSBC_STAGE_GEOMETRY;
    if (!strcmp(name, "fragment")) return OPENAGC_PSBC_STAGE_FRAGMENT;
    if (!strcmp(name, "compute")) return OPENAGC_PSBC_STAGE_COMPUTE;
    *valid = false;
    return OPENAGC_PSBC_STAGE_VERTEX;
}

static OpenAgcPsbcVertexFormat parse_format(const char *name, bool *valid)
{
    *valid = true;
    if (!strcmp(name, "r32_float")) return OPENAGC_PSBC_VERTEX_FORMAT_R32_SFLOAT;
    if (!strcmp(name, "r32g32_float")) return OPENAGC_PSBC_VERTEX_FORMAT_R32G32_SFLOAT;
    if (!strcmp(name, "r32g32b32_float")) return OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32_SFLOAT;
    if (!strcmp(name, "r32g32b32a32_float")) return OPENAGC_PSBC_VERTEX_FORMAT_R32G32B32A32_SFLOAT;
    if (!strcmp(name, "r8g8b8a8_unorm")) return OPENAGC_PSBC_VERTEX_FORMAT_R8G8B8A8_UNORM;
    if (!strcmp(name, "r16g16_float")) return OPENAGC_PSBC_VERTEX_FORMAT_R16G16_SFLOAT;
    if (!strcmp(name, "r16g16b16a16_float")) return OPENAGC_PSBC_VERTEX_FORMAT_R16G16B16A16_SFLOAT;
    *valid = false;
    return OPENAGC_PSBC_VERTEX_FORMAT_R32_SFLOAT;
}

static OpenAgcPsbcColorExportFormat parse_color_export(
    const char *name, bool *valid)
{
    *valid = true;
    if (!strcmp(name, "32_r")) return OPENAGC_PSBC_COLOR_EXPORT_32_R;
    if (!strcmp(name, "32_gr")) return OPENAGC_PSBC_COLOR_EXPORT_32_GR;
    if (!strcmp(name, "fp16_abgr")) return OPENAGC_PSBC_COLOR_EXPORT_FP16_ABGR;
    if (!strcmp(name, "uint16_abgr")) return OPENAGC_PSBC_COLOR_EXPORT_UINT16_ABGR;
    if (!strcmp(name, "sint16_abgr")) return OPENAGC_PSBC_COLOR_EXPORT_SINT16_ABGR;
    if (!strcmp(name, "32_abgr")) return OPENAGC_PSBC_COLOR_EXPORT_32_ABGR;
    *valid = false;
    return OPENAGC_PSBC_COLOR_EXPORT_DEFAULT;
}

static void parse_attribute(const char *text, OpenAgcPsbcVertexAttribute *attribute)
{
    char format[32];
    bool valid = false;
    if (sscanf(text, "%u:%u:%u:%u:%31s", &attribute->location,
               &attribute->binding, &attribute->offset, &attribute->stride,
               format) != 5)
        fail("invalid vertex attribute syntax");
    attribute->format = parse_format(format, &valid);
    if (!valid) fail("unsupported vertex attribute format");
}

static void show_help(void)
{
    puts("openagc-psbc 0.2.0\n"
         "  -f FILE -o FILE -s STAGE [-e ENTRY] [-Od] [-vv]\n"
         "  [--ngg-front FILE] [--merged-front FILE]\n"
         "  [--pre-vertex FILE | --pre-tess-eval FILE]\n"
         "  [--color-export 32_r|32_gr|fp16_abgr|uint16_abgr|sint16_abgr|32_abgr]\n"
         "  [--wave32] [--vertex-attribute LOC:BIND:OFF:STRIDE:FORMAT]");
}

static CliOptions parse_options(int argc, char **argv)
{
    CliOptions options = {
        .entry_point = "main",
        .optimize = true,
        .pipeline = {
            .color_attachment_count = 1,
            .tessellation_control_points = 3,
            .tessellation_patches = 8,
        },
    };
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!strcmp(arg, "-h")) { show_help(); exit(EXIT_SUCCESS); }
        if (!strcmp(arg, "-Od")) { options.optimize = false; continue; }
        if (!strcmp(arg, "-vv")) { options.verbose = true; continue; }
        if (!strcmp(arg, "--wave32")) { options.pipeline.wave32 = true; continue; }
        if (i + 1 >= argc) fail("option requires a value");
        const char *value = argv[++i];
        if (!strcmp(arg, "-f")) options.input_path = value;
        else if (!strcmp(arg, "-o")) options.output_path = value;
        else if (!strcmp(arg, "-e")) options.entry_point = value;
        else if (!strcmp(arg, "-s"))
            options.stage = parse_stage(value, &options.has_stage);
        else if (!strcmp(arg, "--pre-vertex")) {
            options.pre_input_path = value;
            options.pre_stage = OPENAGC_PSBC_STAGE_VERTEX;
            options.has_pre_stage = true;
        } else if (!strcmp(arg, "--pre-tess-eval")) {
            options.pre_input_path = value;
            options.pre_stage = OPENAGC_PSBC_STAGE_TESS_EVALUATION;
            options.has_pre_stage = true;
        } else if (!strcmp(arg, "--ngg-front")) {
            options.front_output_path = value;
            options.pipeline.enable_ngg = true;
        } else if (!strcmp(arg, "--merged-front")) {
            options.front_output_path = value;
        } else if (!strcmp(arg, "--tess-control-points")) {
            options.pipeline.tessellation_control_points =
                (uint32_t)strtoul(value, NULL, 0);
        } else if (!strcmp(arg, "--tess-patches")) {
            options.pipeline.tessellation_patches =
                (uint32_t)strtoul(value, NULL, 0);
        } else if (!strcmp(arg, "--vertex-attribute")) {
            if (options.pipeline.vertex_attribute_count >=
                OPENAGC_PSBC_MAX_VERTEX_ATTRIBUTES)
                fail("too many vertex attributes");
            parse_attribute(value,
                &options.attributes[options.pipeline.vertex_attribute_count++]);
        } else if (!strcmp(arg, "--color-export")) {
            bool valid = false;
            if (options.color_export_count >= 8u)
                fail("too many color exports");
            OpenAgcPsbcColorExportFormat format =
                parse_color_export(value, &valid);
            if (!valid) fail("unsupported color export format");
            options.pipeline.color_export_formats[options.color_export_count++] =
                format;
        } else {
            fail("unknown option");
        }
    }
    options.pipeline.vertex_attributes = options.attributes;
    return options;
}

static void *read_file(const char *path, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file) fail(strerror(errno));
    if (fseek(file, 0, SEEK_END) || (*size = (size_t)ftell(file)) == 0 ||
        fseek(file, 0, SEEK_SET))
        fail("unable to determine input size");
    void *data = malloc(*size);
    if (!data) fail("out of memory");
    if (fread(data, 1, *size, file) != *size) fail("unable to read input");
    fclose(file);
    return data;
}

static void write_file(const char *path, const OpenAgcPsbcBinary *binary)
{
    FILE *file = fopen(path, "wb");
    if (!file) fail(strerror(errno));
    if (fwrite(binary->data, 1, binary->size, file) != binary->size)
        fail("unable to write output");
    fclose(file);
}

int main(int argc, char **argv)
{
    CliOptions options = parse_options(argc, argv);
    if (!options.input_path || !options.output_path || !options.has_stage)
        fail("input, output, and stage are required");
    size_t spirv_size = 0, pre_spirv_size = 0;
    void *spirv = read_file(options.input_path, &spirv_size);
    void *pre_spirv = options.pre_input_path ?
        read_file(options.pre_input_path, &pre_spirv_size) : NULL;
    OpenAgcPsbcCompileInfo compile_info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .stage = options.stage,
        .spirv = spirv,
        .spirv_size = spirv_size,
        .entry_point = options.entry_point,
        .pre_stage = options.pre_stage,
        .pre_spirv = pre_spirv,
        .pre_spirv_size = pre_spirv_size,
        .pre_entry_point = options.entry_point,
        .pipeline = &options.pipeline,
        .optimize = options.optimize,
        .verbose = options.verbose,
    };
    OpenAgcPsbcOutput output = {0};
    OpenAgcPsbcResult result = openagcPsbcCompile(&compile_info, &output);
    free(pre_spirv);
    free(spirv);
    if (result != OPENAGC_PSBC_SUCCESS)
        fail(openagcPsbcResultString(result));
    write_file(options.output_path, &output.shader);
    if (options.front_output_path && output.front_shader.data)
        write_file(options.front_output_path, &output.front_shader);
    openagcPsbcFreeOutput(&output);
    return EXIT_SUCCESS;
}
