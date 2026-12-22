#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/papagaio.h"

static int failures = 0;

static void check(const char *name, int ok)
{
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) failures++;
}

static int equals(const char *a, const char *b)
{
    return a && b && strcmp(a, b) == 0;
}

static char *run(Papagaio *ctx, const char *input)
{
    return papagaio_process_text(ctx, input, strlen(input));
}

int main(void)
{
    Papagaio *ctx = papagaio_open();
    if (!ctx) { fprintf(stderr, "Failed to open papagaio\n"); return 1; }

    char *o;
    const char *err;

    /* Missing a fold body is an error even if the list is empty. */
    o = run(ctx, "before $strict{$L$list{,}$fold{seed}} after");
    check("strict malformed fold returns NULL", o == NULL);
    err = papagaio_last_error(ctx);
    check("strict error names the operation", err && strstr(err, "$fold") != NULL);
    free(o);

    /* Outside strict, missing arguments stay silent. */
    o = run(ctx, "X$L$list{,}$fold{seed}Y");
    check("malformed fold keeps surrounding text", equals(o, "XY"));
    check("malformed fold records no error", papagaio_last_error(ctx) == NULL);
    free(o);

    /* A malformed operation in a skipped branch is not evaluated. */
    o = run(ctx, "$strict{$L$list{,}$is_empty$then{ok}$else{$L$list{,}$fold{seed}}}");
    check("strict evaluates only selected branch", equals(o, "ok"));
    check("valid branch records no error", papagaio_last_error(ctx) == NULL);
    free(o);

    /* Nested strict blocks restore the previous mode. */
    o = run(ctx, "$L$from{a,b}$strict{$strict{$L$list{,}$head}$L$list{,}$tail}$L$list{,}$map");
    check("nested strict restores state", equals(o, "ab"));
    check("nested strict records no error", papagaio_last_error(ctx) == NULL);
    free(o);

    /* $strict without a block stays literal. */
    o = run(ctx, "$strict");
    check("bare $strict stays literal", equals(o, "$strict"));
    free(o);

    /* A nested strict error still ends the top-level call. */
    o = run(ctx, "$L$from{x,y}$strict{$strict{$L$list{,}$map{$item$list{}$unknown}}}");
    check("nested strict error returns NULL", o == NULL);
    err = papagaio_last_error(ctx);
    check("nested error reaches caller", err && strstr(err, "$unknown"));
    free(o);

    /* The next top-level call resets error state and strict depth. */
    o = run(ctx, "$L$list{,}$unknown");
    check("next call returns text after error", o != NULL);
    check("next call is not strict", equals(o, ""));
    check("next call clears last error", papagaio_last_error(ctx) == NULL);
    free(o);

    o = run(ctx, "$L$from{x,y}$L$list{,}$fold{}{$acc$item}");
    check("valid fold after error", equals(o, "xy"));
    free(o);

    papagaio_close(ctx);
    if (failures) {
        fprintf(stderr, "%d strict test(s) failed\n", failures);
        return 1;
    }
    printf("All strict mode tests passed.\n");
    return 0;
}
