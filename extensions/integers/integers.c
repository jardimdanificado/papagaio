#define _POSIX_C_SOURCE 200809L
#include "integers.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *fail(Papagaio *ctx, const char *name, const char *reason)
{
    papagaio_command_error(ctx, name, reason);
    return NULL;
}

static int parse(const char *s, int64_t *out)
{
    char *end;
    errno = 0;
    intmax_t value = strtoimax(s, &end, 10);
    if (errno || end == s || value < INT64_MIN || value > INT64_MAX) return 0;
    while (isspace((unsigned char)*end)) end++;
    if (*end) return 0;
    *out = (int64_t)value;
    return 1;
}

/* SplitMix64: deterministic drawing sequences, local to a Papagaio context. */
static uint64_t next_random(uint64_t *state)
{
    uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

static int64_t random_between(uint64_t *state, int64_t lo, int64_t hi)
{
    uint64_t span = (uint64_t)hi - (uint64_t)lo + 1;
    uint64_t r = next_random(state);
    if (span) { /* zero denotes the full 64-bit range */
        uint64_t threshold = -span % span;
        while (r < threshold) r = next_random(state);
        r %= span;
    }
    uint64_t bits = (uint64_t)lo + r;
    return bits <= INT64_MAX ? (int64_t)bits : -1 - (int64_t)(UINT64_MAX - bits);
}

static char *range(Papagaio *ctx, const char *name, int64_t first, int64_t stop, int64_t step)
{
    if (!step) return fail(ctx, name, "step cannot be zero");
    if (step > 0 ? first >= stop : first <= stop) return NULL;
    uint64_t distance = step > 0 ? (uint64_t)stop - first : (uint64_t)first - stop;
    uint64_t stride = step > 0 ? (uint64_t)step : -(uint64_t)step;
    uint64_t count = 1 + (distance - 1) / stride;
    if (count > 1000000) return fail(ctx, name, "range exceeds 1000000 items");

    /* At most 20 characters per signed integer plus a comma or final NUL. */
    char *result = malloc((size_t)count * 21);
    if (!result) return fail(ctx, name, "allocation failed");
    char *p = result;
    for (uint64_t i = 0; i < count; i++) {
        if (i) {
            first += step;
            *p++ = ',';
        }
        p += snprintf(p, 21, "%" PRId64, first);
    }
    return result;
}

static char *integer_command(Papagaio *ctx, const char *name, int argc,
                             const char **argv, const size_t *argl, void *userdata)
{
    (void)argl;
    int is_range = !strcmp(name, "range");
    int unary = !strcmp(name, "not") || !strcmp(name, "seed");
    int logic = !strcmp(name, "not") || !strcmp(name, "and") || !strcmp(name, "or");
    if (is_range ? (argc < 1 || argc > 3) : argc != (unary ? 1 : 2))
        return fail(ctx, name, is_range ? "expected 1 to 3 arguments" :
                    unary ? "expected 1 argument" : "expected 2 arguments");
    int64_t args[3] = {0, 0, 1};
    for (int i = 0; i < argc; i++) {
        if (logic && !*argv[i]) continue; /* false predicates emit empty text */
        if (!parse(argv[i], &args[i])) return fail(ctx, name, "expected a signed 64-bit decimal integer");
    }
    int64_t a = args[0], b = args[1], result;
    if (is_range) return range(ctx, name, argc == 1 ? 0 : a, argc == 1 ? a : b, args[2]);
    if (!strcmp(name, "seed")) {
        *(uint64_t *)userdata = (uint64_t)a;
        return NULL;
    }

    int overflow = 0;
    if (!strcmp(name, "add")) overflow = __builtin_add_overflow(a, b, &result);
    else if (!strcmp(name, "sub")) overflow = __builtin_sub_overflow(a, b, &result);
    else if (!strcmp(name, "mul")) overflow = __builtin_mul_overflow(a, b, &result);
    else if (!strcmp(name, "div") || !strcmp(name, "mod")) {
        if (!b) return fail(ctx, name, "division by zero");
        if (a == INT64_MIN && b == -1) {
            overflow = !strcmp(name, "div");
            result = 0;
        } else result = !strcmp(name, "div") ? a / b : a % b;
    } else if (!strcmp(name, "random")) {
        if (a > b) return fail(ctx, name, "minimum exceeds maximum");
        result = random_between(userdata, a, b);
    } else {
        int truth = (!strcmp(name, "eq") && a == b) || (!strcmp(name, "ne") && a != b) ||
                    (!strcmp(name, "lt") && a < b) || (!strcmp(name, "le") && a <= b) ||
                    (!strcmp(name, "gt") && a > b) || (!strcmp(name, "ge") && a >= b) ||
                    (!strcmp(name, "and") && a && b) || (!strcmp(name, "or") && (a || b)) ||
                    (!strcmp(name, "not") && !a);
        return truth ? strdup("1") : NULL;
    }
    if (overflow) return fail(ctx, name, "signed 64-bit overflow");
    char text[21];
    snprintf(text, sizeof(text), "%" PRId64, result);
    return strdup(text);
}

int papagaio_install_integers(Papagaio *ctx)
{
    static const char *const commands[] = {
        "add", "sub", "mul", "div", "mod", "eq", "ne", "lt", "le", "gt", "ge",
        "and", "or", "not", "range", "seed", "random"
    };
    if (!ctx) return -1;
    uint64_t *state = calloc(1, sizeof(*state));
    if (!state) return -1;
    papagaio_add_finalizer(ctx, free, state);
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        if (papagaio_register_command_ex(ctx, commands[i], integer_command, state, PAP_COMMAND_VALUE)) return -1;
    }
    return 0;
}
