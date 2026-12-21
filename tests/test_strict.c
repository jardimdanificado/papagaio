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

    /* Strict bad math is a hard error. */
    o = run(ctx, "before $strict{$math{1 + }} after");
    check("strict bad math returns NULL", o == NULL);
    err = papagaio_last_error(ctx);
    check("strict bad math records an error", err != NULL);
    check("strict error names the expression", err && strstr(err, "1 +") != NULL);
    free(o);

    /* Outside strict, bad math stays silent. */
    o = run(ctx, "X$math{5 + *}Y");
    check("legacy bad math keeps surrounding text", equals(o, "XY"));
    check("legacy bad math records no error", papagaio_last_error(ctx) == NULL);
    free(o);

    /* Valid math inside strict. */
    o = run(ctx, "$strict{$math{2 + 2}}");
    check("strict valid math evaluates", equals(o, "4"));
    check("strict valid math records no error", papagaio_last_error(ctx) == NULL);
    free(o);

    /* Nested strict blocks restore the previous mode. */
    o = run(ctx, "$strict{$strict{$math{2 + 2}}$math{3 + 3}}$math{1 + }");
    check("nested strict restores state", equals(o, "46"));
    check("nested strict records no error", papagaio_last_error(ctx) == NULL);
    free(o);

    /* $strict without a block stays literal. */
    o = run(ctx, "$strict");
    check("bare $strict stays literal", equals(o, "$strict"));
    free(o);

    /* A nested strict error still ends the top-level call. */
    o = run(ctx, "$strict{$strict{$math{1 + }}}");
    check("nested strict error returns NULL", o == NULL);
    free(o);

    /* The next top-level call resets error state and strict depth. */
    o = run(ctx, "$math{1 + }");
    check("next call returns text after error", o != NULL);
    check("next call is not strict", equals(o, ""));
    check("next call clears last error", papagaio_last_error(ctx) == NULL);
    free(o);

    o = run(ctx, "$math{2 + 2}");
    check("valid math after error", equals(o, "4"));
    free(o);

    papagaio_close(ctx);
    if (failures) {
        fprintf(stderr, "%d strict test(s) failed\n", failures);
        return 1;
    }
    printf("All strict mode tests passed.\n");
    return 0;
}
