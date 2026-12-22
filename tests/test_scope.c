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

    /* Explicit local assignment shadows a global variable inside a block. */
    o = run(ctx, "$X$from{1} $A$from{$local$X$from{2}$X} $X $A");
    check("$local shadows global variable", equals(o, "  1 2"));
    free(o);

    /* Local variables are destroyed when the block finishes. */
    o = run(ctx, "$X$from{outer} $A$from{$local$X$from{local}$X} $A $X");
    check("local dies at block end", equals(o, "  local outer"));
    free(o);

    /* Explicit global assignment creates a root variable from a nested scope. */
    o = run(ctx, "$A$from{$global$X$from{v}} $X");
    check("$global creates global variable", equals(o, " v"));
    free(o);

    /* Explicit global assignment bypasses a local shadow. */
    o = run(ctx, "$X$from{root} $A$from{$local$X$from{local}$global$X$from{new}$X} $A $X");
    check("$global updates root past local shadow", equals(o, "  local new"));
    free(o);

    /* From a deeper scope, $global reaches the root. */
    o = run(ctx, "$A$from{$local$X$from{mid}$B$from{$global$X$from{root}} $X} $A $X");
    check("nested $global reaches root", equals(o, "  mid root"));
    free(o);

    /* A global assignment value can read local variables. */
    o = run(ctx, "$A$from{$local$X$from{local}$global$Y$from{$X}} $Y");
    check("$global VALUE sees locals", equals(o, " local"));
    free(o);

    /* Unqualified assignment updates an existing global when no local exists. */
    o = run(ctx, "$X$from{old} $A$from{$X$from{new}} $X");
    check("automatic assignment updates existing global", equals(o, "  new"));
    free(o);

    /* Unqualified assignment prefers local when both scopes contain the name. */
    o = run(ctx, "$X$from{root} $A$from{$local$X$from{local}$X$from{changed}$X} $A $X");
    check("automatic assignment prefers local", equals(o, "  changed root"));
    free(o);

    /* Global pattern declarations survive their nested scope. */
    o = run(ctx, "$A$from{$global$pattern{cat}{dog}} cat");
    check("$global pattern survives nested scope", equals(o, " dog"));
    free(o);

    o = run(ctx, "$global{X}{v} $X");
    check("old block-style global syntax is literal", equals(o, "$global{X}{v} $X"));
    free(o);

    /* Unqualified pattern updates global when it is the only existing rule. */
    o = run(ctx, "$A$from{$global$pattern{cat}{dog}} $B$from{$pattern{cat}{bird}} cat");
    check("automatic pattern assignment updates existing global", equals(o, "  bird"));
    free(o);

    /* Local pattern wins when both local and global versions exist. */
    o = run(ctx, "$A$from{$global$pattern{cat}{global}} $B$from{$local$pattern{cat}{local}$pattern{cat}{near} cat} $B cat");
    check("automatic pattern assignment prefers local", equals(o, "   near global"));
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
