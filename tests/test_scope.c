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

    /* $from is local by default: the inner X shadows the outer one. */
    o = run(ctx, "$X$from{1} $A$from{$X$from{2}$X} $X $A");
    check("$from shadows parent scope", equals(o, "  1 2"));
    free(o);

    /* Local variables are destroyed when the block finishes. */
    o = run(ctx, "$X$from{outer} $A$from{$X$from{local}$X} $A $X");
    check("local dies at block end", equals(o, "  local outer"));
    free(o);

    /* $global{NAME}{VALUE} creates a variable in the root scope. */
    o = run(ctx, "$global{X}{v} $X");
    check("$global creates global", equals(o, " v"));
    free(o);

    /* $global updates the root even when a local shadow exists. */
    o = run(ctx, "$X$from{root} $A$from{$X$from{local}$global{X}{new}$X} $A $X");
    check("$global updates root past local shadow", equals(o, "  local new"));
    free(o);

    /* From a deeper scope, $global reaches the root, not the intermediate one. */
    o = run(ctx, "$A$from{$X$from{mid}$B$from{$global{X}{root}} $X} $A $X");
    check("nested $global reaches root", equals(o, "  mid root"));
    free(o);

    /* VALUE is processed in the current scope and sees local variables. */
    o = run(ctx, "$A$from{$X$from{local}$global{Y}{$X}} $Y");
    check("$global VALUE sees locals", equals(o, " local"));
    free(o);

    /* Whitespace between $global and its blocks is flexible. */
    o = run(ctx, "$global {X} {v} $X");
    check("$global allows whitespace", equals(o, " v"));
    free(o);

    /* One block and bare $global stay literal. */
    o = run(ctx, "$global{X}");
    check("one-block $global stays literal", equals(o, "$global{X}"));
    free(o);

    o = run(ctx, "$global");
    check("bare $global stays literal", equals(o, "$global"));
    free(o);

    /* $global$from{...} still assigns a variable named global. */
    o = run(ctx, "$global$from{g} $global");
    check("$global$from is variable global", equals(o, " g"));
    free(o);

    /* Top-level $from still writes the root scope. */
    o = run(ctx, "$X$from{1}$X");
    check("top-level $from stays global", equals(o, "1"));
    free(o);

    papagaio_close(ctx);
    if (failures) {
        fprintf(stderr, "%d scope test(s) failed\n", failures);
        return 1;
    }
    printf("All scope tests passed.\n");
    return 0;
}
