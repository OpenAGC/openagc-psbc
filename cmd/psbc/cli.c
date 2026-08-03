/* openagc-psbc CLI — thin file/argument adapter for libopenagc_psbc. */

#include "openagc_psbc.h"

#include <agc_graphics.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct CliOptions {
    const char *input_path;
    const char *pre_input_path;
    const char *output_path;
    const char *front_output_path;
    const char *reflection_header_path;
    const char *reflection_symbol;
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
    OpenAgcPsbcDescriptorBinding
        descriptor_bindings[OPENAGC_PSBC_MAX_DESCRIPTOR_BINDINGS];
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

static OpenAgcPsbcDescriptorType parse_descriptor_type(
    const char *name, bool *valid)
{
    *valid = true;
    if (!strcmp(name, "sampler")) return OPENAGC_PSBC_DESCRIPTOR_SAMPLER;
    if (!strcmp(name, "combined-image-sampler"))
        return OPENAGC_PSBC_DESCRIPTOR_COMBINED_IMAGE_SAMPLER;
    if (!strcmp(name, "sampled-image"))
        return OPENAGC_PSBC_DESCRIPTOR_SAMPLED_IMAGE;
    if (!strcmp(name, "storage-image"))
        return OPENAGC_PSBC_DESCRIPTOR_STORAGE_IMAGE;
    if (!strcmp(name, "uniform-texel-buffer"))
        return OPENAGC_PSBC_DESCRIPTOR_UNIFORM_TEXEL_BUFFER;
    if (!strcmp(name, "storage-texel-buffer"))
        return OPENAGC_PSBC_DESCRIPTOR_STORAGE_TEXEL_BUFFER;
    if (!strcmp(name, "uniform-buffer"))
        return OPENAGC_PSBC_DESCRIPTOR_UNIFORM_BUFFER;
    if (!strcmp(name, "storage-buffer"))
        return OPENAGC_PSBC_DESCRIPTOR_STORAGE_BUFFER;
    if (!strcmp(name, "input-attachment"))
        return OPENAGC_PSBC_DESCRIPTOR_INPUT_ATTACHMENT;
    *valid = false;
    return OPENAGC_PSBC_DESCRIPTOR_SAMPLER;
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

static void parse_descriptor_binding(const char *text,
    OpenAgcPsbcDescriptorBinding *binding)
{
    char type[32];
    bool valid = false;
    int consumed = 0;

    if (sscanf(text, "%u:%u:%31[^:]:%u%n", &binding->set,
               &binding->binding, type, &binding->array_size,
               &consumed) != 4 || text[consumed] != '\0')
        fail("invalid descriptor binding syntax");
    binding->type = parse_descriptor_type(type, &valid);
    if (!valid || binding->array_size == 0u)
        fail("unsupported descriptor binding");
}

static uint32_t parse_push_constant_size(const char *text)
{
    char *end = NULL;
    unsigned long value;

    errno = 0;
    value = strtoul(text, &end, 0);
    if (errno != 0 || !end || end == text || *end != '\0' || value > 256u ||
        (value & 3u) != 0u)
        fail("push constant size must be a 4-byte multiple up to 256");
    return (uint32_t)value;
}

static void show_help(void)
{
    puts("openagc-psbc 0.2.0\n"
         "  -f FILE -o FILE -s STAGE [-e ENTRY] [-Od] [-vv]\n"
         "  [--ngg-front FILE] [--merged-front FILE]\n"
         "  [--reflection-header FILE]\n"
         "  [--reflection-symbol IDENT]\n"
         "  [--descriptor-binding SET:BIND:TYPE:COUNT]\n"
         "  [--push-constant-size BYTES]\n"
         "  [--pre-vertex FILE | --pre-tess-eval FILE]\n"
         "  [--color-export 32_r|32_gr|fp16_abgr|uint16_abgr|sint16_abgr|32_abgr]\n"
         "  [--wave32] [--vertex-attribute LOC:BIND:OFF:STRIDE:FORMAT]");
}

static CliOptions parse_options(int argc, char **argv)
{
    CliOptions options = {
        .entry_point = "main",
        .reflection_symbol = "openagc_psbc_reflection",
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
        } else if (!strcmp(arg, "--reflection-header")) {
            options.reflection_header_path = value;
        } else if (!strcmp(arg, "--reflection-symbol")) {
            options.reflection_symbol = value;
        } else if (!strcmp(arg, "--descriptor-binding")) {
            if (options.pipeline.descriptor_binding_count >=
                OPENAGC_PSBC_MAX_DESCRIPTOR_BINDINGS)
                fail("too many descriptor bindings");
            parse_descriptor_binding(value, &options.descriptor_bindings[
                options.pipeline.descriptor_binding_count++]);
        } else if (!strcmp(arg, "--push-constant-size")) {
            options.pipeline.push_constant_size =
                parse_push_constant_size(value);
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
    if (options.color_export_count != 0u)
        options.pipeline.color_attachment_count = options.color_export_count;
    options.pipeline.vertex_attributes = options.attributes;
    options.pipeline.descriptor_bindings = options.descriptor_bindings;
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

static bool valid_c_identifier(const char *text)
{
    size_t i;

    if (!text || !text[0] ||
        !((text[0] >= 'a' && text[0] <= 'z') ||
          (text[0] >= 'A' && text[0] <= 'Z') || text[0] == '_'))
        return false;
    for (i = 1u; text[i]; ++i) {
        if (!((text[i] >= 'a' && text[i] <= 'z') ||
              (text[i] >= 'A' && text[i] <= 'Z') ||
              (text[i] >= '0' && text[i] <= '9') || text[i] == '_'))
            return false;
    }
    return true;
}

static void write_reflection_header(const char *path, const char *symbol,
                                    const OpenAgcPsbcMetadata *metadata)
{
    const uint8_t *bytes = (const uint8_t *)(const void *)metadata;
    FILE *file = fopen(path, "w");

    if (!file) fail(strerror(errno));
    if (fprintf(file,
            "/* Auto-generated by openagc-psbc; do not edit. */\n"
            "#include <stdint.h>\n\n"
            "static const uint8_t %s_bytes[%zu] = {\n", symbol,
            sizeof(*metadata)) < 0)
        goto failed;
    for (size_t i = 0; i < sizeof(*metadata); ++i) {
        if (fprintf(file, "%s0x%02x%s", i % 12u == 0u ? "    " : " ",
                bytes[i], i + 1u == sizeof(*metadata) ? "" : ",") < 0)
            goto failed;
        if (i % 12u == 11u || i + 1u == sizeof(*metadata))
            if (fputc('\n', file) == EOF)
                goto failed;
    }
    if (fprintf(file,
            "};\n"
            "static const uint32_t %s_bytes_size = sizeof(%s_bytes);\n",
            symbol, symbol) < 0 ||
        fclose(file) != 0)
        fail("unable to write reflection header");
    return;

failed:
    fclose(file);
    fail("unable to write reflection header");
}

int main(int argc, char **argv)
{
    CliOptions options = parse_options(argc, argv);
    if (!options.input_path || !options.output_path || !options.has_stage)
        fail("input, output, and stage are required");
    if (!valid_c_identifier(options.reflection_symbol))
        fail("reflection symbol must be a C identifier");
    size_t spirv_size = 0, pre_spirv_size = 0;
    void *spirv = read_file(options.input_path, &spirv_size);
    void *pre_spirv = options.pre_input_path ?
        read_file(options.pre_input_path, &pre_spirv_size) : NULL;
    OpenAgcPsbcCompileInfo compile_info = {
        .api_version = OPENAGC_PSBC_API_VERSION,
        .address32_hi = AGC_GFX1013_ADDRESS32_HIGH,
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
    if (options.reflection_header_path)
        write_reflection_header(options.reflection_header_path,
            options.reflection_symbol, &output.metadata);
    openagcPsbcFreeOutput(&output);
    return EXIT_SUCCESS;
}
