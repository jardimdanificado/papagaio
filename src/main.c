#include "papagaio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__) || defined(__HAIKU__)
#include <dlfcn.h>
#endif

static char *trimmed_argument(const char *value) {
    if (!value) return strdup("");
    while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n') value++;
    size_t len = strlen(value);
    while (len && (value[len - 1] == ' ' || value[len - 1] == '\t' ||
                   value[len - 1] == '\r' || value[len - 1] == '\n')) len--;
    char *trimmed = malloc(len + 1);
    if (!trimmed) return NULL;
    memcpy(trimmed, value, len);
    trimmed[len] = '\0';
    return trimmed;
}

static void unload_plugin(void *handle) {
#if defined(_WIN32)
    if (handle) FreeLibrary((HMODULE)handle);
#elif defined(__unix__) || defined(__APPLE__) || defined(__HAIKU__)
    if (handle) dlclose(handle);
#else
    (void)handle;
#endif
}

static char *include_command(Papagaio *ctx, const char *name, int argc,
                             const char **argv, const size_t *argl, void *userdata) {
    (void)ctx; (void)name; (void)argl; (void)userdata;
    if (argc < 1) return strdup("");

    char *path = trimmed_argument(argv[0]);
    if (!path) return NULL;
    FILE *file = fopen(path, "rb");
    free(path);
    if (!file) return strdup("");
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return strdup(""); }
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return strdup(""); }

    char *contents = malloc((size_t)size + 1);
    if (!contents) { fclose(file); return strdup(""); }
    size_t read_len = fread(contents, 1, (size_t)size, file);
    fclose(file);
    contents[read_len] = '\0';
    return contents;
}

static char *import_command(Papagaio *ctx, const char *name, int argc,
                            const char **argv, const size_t *argl, void *userdata) {
    (void)name; (void)argl; (void)userdata;
    if (argc < 1) return strdup("");

    char *path = trimmed_argument(argv[0]);
    if (!path) return NULL;
    void *handle = NULL;
#if defined(_WIN32)
    handle = (void *)LoadLibraryA(path);
    if (handle) {
        PapagaioPluginInit init = (PapagaioPluginInit)GetProcAddress((HMODULE)handle, "papagaio_plugin_init");
        if (!init) { FreeLibrary((HMODULE)handle); handle = NULL; }
        else init(ctx);
    }
#elif defined(__unix__) || defined(__APPLE__) || defined(__HAIKU__)
    handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (handle) {
        PapagaioPluginInit init = (PapagaioPluginInit)dlsym(handle, "papagaio_plugin_init");
        if (!init) { dlclose(handle); handle = NULL; }
        else init(ctx);
    }
#endif
    free(path);
    if (handle) papagaio_add_finalizer(ctx, unload_plugin, handle);
    return strdup("");
}

static char *read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(sz + 1);
    if (buf) {
        size_t rb = fread(buf, 1, sz, f);
        buf[rb] = '\0';
        if (out_len) *out_len = rb;
    }
    fclose(f);
    return buf;
}

int main(int argc, char **argv) {
    if (argc >= 2 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0)) {
        printf("papagaio v%s\n", CONFIG_VERSION);
        return 0;
    }
    if (argc < 2 || (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        fprintf(stderr, "Usage: papagaio <file.txt> | -e \"code\" | -\n");
        return 1;
    }

    Papagaio *ctx = papagaio_open();
    if (!ctx) return 1;
    papagaio_register_command(ctx, "include", include_command, NULL);
    papagaio_register_command_ex(ctx, "import", import_command, NULL, PAP_COMMAND_SETUP);
    papagaio_set_args(ctx, argc, argv);

    char *input = NULL;
    size_t len = 0;

    if (strcmp(argv[1], "-e") == 0) {
        if (argc < 3) {
            fprintf(stderr, "Error: -e requires a string argument\n");
            papagaio_close(ctx);
            return 1;
        }
        input = strdup(argv[2]);
        len = strlen(input);
    } else if (strcmp(argv[1], "-") == 0) {
        /* Read from stdin */
        size_t cap = 4096;
        input = malloc(cap);
        while (1) {
            size_t r = fread(input + len, 1, cap - len - 1, stdin);
            len += r;
            if (r == 0) break;
            if (len + 1024 >= cap) {
                cap <<= 1;
                input = realloc(input, cap);
            }
        }
        input[len] = '\0';
    } else {
        input = read_file(argv[1], &len);
    }

    if (!input) {
        fprintf(stderr, "Error reading input\n");
        papagaio_close(ctx);
        return 1;
    }

    char *output = papagaio_process_text(ctx, input, len);

    if (!output) {
        const char *err = papagaio_last_error(ctx);
        if (err) {
            fprintf(stderr, "Error: %s\n", err);
            free(input);
            papagaio_close(ctx);
            return 1;
        }
    }

    if (output) {
        printf("%s", output);
        free(output);
    }

    free(input);
    papagaio_close(ctx);
    return 0;
}
