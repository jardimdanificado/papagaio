#ifndef PAPAGAIO_H
#define PAPAGAIO_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Papagaio Papagaio;

/**
 * Papagaio — Modular Plugin-Based Text Processing & Pattern Matching Engine (C-First)
 *
 * This is a C library with custom commands and modifiers registered by the host.
 *
 * ---------------------------------------------------------------------
 * C API
 *
 *   Papagaio *papagaio_open()           -- create context
 *   void      papagaio_close(ctx)       -- destroy context
 *
 *   char *papagaio_process(input, ...)              -- NULL-terminated pairs
 *   char *papagaio_process_ex(input, sig, o, c, ...)
 *   char *papagaio_process_pairs(ctx, input, pats, repls, n)
 *   char *papagaio_process_text(ctx, input, len)
 *
 *   All return malloc'd strings; caller must free().
 */


/* Lifecycle */
Papagaio  *papagaio_open(void);
void       papagaio_close(Papagaio *ctx);
void       papagaio_set_args(Papagaio *ctx, int argc, char **argv);
void       papagaio_get_args(Papagaio *ctx, int *argc, char ***argv);

/* Extensibility Definitions */
typedef char *(*PapCommandHandler)(Papagaio *ctx, const char *name, int argc, const char **argv, const size_t *argl, void *userdata);
typedef char *(*PapModifierHandler)(const char *match, const char *modifier, size_t match_len, size_t mod_len, void *userdata);
typedef void (*PapFinalizer)(void *userdata);
typedef int (*PapagaioPluginInit)(Papagaio *ctx);

int   papagaio_has_command(Papagaio *ctx, const char *name);
int   papagaio_register_command(Papagaio *ctx, const char *name, PapCommandHandler handler, void *ud);
typedef enum {
    PAP_COMMAND_RAW,    /* Default: pass argument blocks as text. */
    PAP_COMMAND_VALUE,  /* Allow nested value calls and flow chains. */
    PAP_COMMAND_SETUP   /* Run leading literal declarations before preprocessing. */
} PapCommandMode;
int   papagaio_register_command_ex(Papagaio *ctx, const char *name, PapCommandHandler handler, void *ud, PapCommandMode mode);
void  papagaio_command_error(Papagaio *ctx, const char *name, const char *message);
void  papagaio_clear_commands(Papagaio *ctx);
int   papagaio_register_modifier(Papagaio *ctx, const char *name, PapModifierHandler handler, void *ud);
int   papagaio_has_modifier(Papagaio *ctx, const char *name);
void  papagaio_clear_modifiers(Papagaio *ctx);
void  papagaio_add_finalizer(Papagaio *ctx, PapFinalizer fn, void *userdata);

/* C API Execution Functions */
char *papagaio_process(const char *input, ...);
char *papagaio_process_ex(const char *input,
                          const char *sigil,
                          const char *open,
                          const char *close, ...);
char *papagaio_process_pairs(Papagaio   *ctx,
                             const char *input,
                             const char **patterns,
                             const char **repls,
                             int         pair_count);
char *papagaio_process_text(Papagaio   *ctx,
                            const char *input,
                            size_t      len);

/* Last error recorded by the most recent top-level papagaio_process_text call.
   Returns NULL when that call had no error. The string is owned by ctx. */
const char *papagaio_last_error(Papagaio *ctx);

#ifdef __cplusplus
}
#endif
#endif /* PAPAGAIO_H */
