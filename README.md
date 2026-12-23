# Papagaio

Papagaio is an embeddable text processing engine.

## Key Features

- **Lightweight Core**: Efficient C engine for pattern matching and transformation.
- **Pattern-Matching**: Powerful capture system with built-in and custom modifiers.
- **Configurable Delimiters**: Redefine sigils, delimiters, and markers at runtime.
- **Language Bindings**: Native usage in C and Node.js/WebAssembly.

## Quick Start

### Command Line Interface (CLI)
```sh
# Evaluate Papagaio source directly
papagaio -e '$pattern{hello $w}{Hi $w} hello world'

# Process a file or standard input
papagaio input.pap
papagaio - < input.pap
```

### C API
```c
Papagaio *ctx = papagaio_open();

char *out = papagaio_process_text(ctx, input_text, strlen(input_text));
printf("%s", out);
free(out);
papagaio_close(ctx);
```

### Single-header C distribution

```sh
make header             # generates dist/papagaio.h
make test_header        # strict C11 build and functional tests
```

Copy `dist/papagaio.h` into your project. Define `PAPAGAIO_IMPLEMENTATION` in exactly one C source file:

```c
#define PAPAGAIO_IMPLEMENTATION
#include "papagaio.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
    Papagaio *ctx = papagaio_open();
    if (!ctx) return 1;
    const char *input = "$pattern{hello}{hi} hello";
    char *out = papagaio_process_text(ctx, input, strlen(input));
    if (!out) {
        papagaio_close(ctx);
        return 1;
    }
    puts(out);
    free(out);
    papagaio_close(ctx);
    return 0;
}
```

From the Papagaio repository, save this example as `example.c` and build it with:

```sh
cc -std=c11 -O2 -Idist example.c -o example
```

Other source files include `papagaio.h` without the implementation macro. Compile the implementation as C11; C++ callers can use the declarations. Do not also compile `src/papagaio.c` or link `libpapagaio.a` into that executable.

Generation requires Python 3 (`PYTHON=python3` by default). The generated header requires only the C standard library. It bundles the core, not CLI filesystem commands or the optional integer extension. The canonical sources remain `src/papagaio.c` and `src/papagaio.h`; regenerate after editing them.

---

## Pattern Syntax

Patterns are composed of whitespace-separated tokens. The engine uses a "flex-matching" strategy that automatically skips horizontal whitespace between variables.

- **Literal**: Matches exact text.
- **Variable**: `$name` (captures a sequence up to the next pattern match).
- **Optional**: `$name?` or `literal?` (marker is configurable, e.g., `MAYBE`, via `$changesymbols`).

### Modifiers
Modifiers specify the data type or constraints of a match:
- **Numbers**: `$var$int`, `$var$float`, `$var$number`
- **Casing**: `$var$upper`, `$var$lower`, `$var$capitalized`
- **Formats**: `$var$word`, `$var$identifier`, `$var$hex`, `$var$path`, `$var$binary`, `$var$percent`
- **Block**: `$item$block{[}{]}` (captures everything between delimiters)
- **Aliases**: `$kind$aliases{cat}{dog}{bird}` (multi-block syntax).
- **Substrings**: `$var$starts{foo}`, `$var$ends{bar}`, `$var$prefix{p}`, `$var$suffix{s}`, `$var$infix{i}`, `$var$includes{x}`
- **Grouping**: `$item$group{subpattern}` (recursive grouping, matches as one unit)
- **Optionality**: any token (literal, variable, or group) can be made optional by adding `?` (or a custom marker like `MAYBE`).
- **Trailing Sigil (whitespace collapse)**: appending a bare `$` (or the current sigil) directly after any variable or literal causes the matcher to **consume all following whitespace** in the input — making the adjacent `TOK_WS` optional. This is useful when the number of spaces between tokens is variable:
  ```text
  $pattern {$a$ $b} {$a/$b}
  hello   world   → hello/world
  ```
  The trailing `$` after `$a` collapses any run of spaces/tabs/newlines between `$a` and `$b`.

### Custom Modifiers

Custom modifiers extend the pattern engine with user-defined validation and transformation logic. They are registered via `papagaio_register_modifier()`:

```c
typedef char *(*PapModifierHandler)(const char *match, const char *modifier,
                                     size_t match_len, size_t mod_len,
                                     void *userdata);

int papagaio_register_modifier(Papagaio *ctx, const char *name,
                                PapModifierHandler handler, void *ud);
```

**Handler contract:**
- `match` — the raw captured text; return `NULL` to reject the match
- `modifier` — the full modifier name as written in the pattern (e.g. `"len_3_8"`)
- Return a **heap-allocated** string to store as the capture value (freed by the engine)
- Return `NULL` or an empty string to fail the match (like a typed modifier mismatch)

Register custom modifiers directly through the C API:
```c
#include "papagaio.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static char *alpha_modifier(const char *match, const char *modifier,
                            size_t match_len, size_t mod_len, void *ud)
{
    (void)modifier; (void)mod_len; (void)ud;
    if (!match || match_len == 0) return NULL;
    for (size_t i = 0; i < match_len; i++)
        if (!isalpha((unsigned char)match[i])) return NULL;
    char *res = malloc(match_len + 1);
    for (size_t i = 0; i < match_len; i++)
        res[i] = toupper((unsigned char)match[i]);
    res[match_len] = '\0';
    return res;
}

Papagaio *ctx = papagaio_open();
papagaio_register_modifier(ctx, "alpha", alpha_modifier, NULL);
```

The host application must link the modifier and register it before processing text.

Modifier names support alphanumeric characters and underscores, enabling argument-passing through the name itself. The length-modifier example (`examples/modifiers/papagaio_mod_len.c`) uses this to encode min/max bounds:
The host application must link the modifier and register it before processing text.

Related C API functions:
- `papagaio_has_modifier(ctx, "name")` — check if a modifier is registered
- `papagaio_clear_modifiers(ctx)` — remove all registered modifiers

### Braced Variables

When a captured variable name needs to be immediately followed by literal text (e.g., a suffix), wrap the name in `${...}` to prevent ambiguity:

```text
$pattern {$id$word} {${id}x}
foo
```
*Output: `foox`* — without braces, `$idx` would be parsed as a single variable named `idx`.

Braced syntax can be used in any replacement string:
```text
$pattern {$first $last} {Hello, ${first}!
}
John Doe
```
*Output: `Hello, John!`*

### Nesting
Modifiers support full recursive nesting:
```text
$pattern {$n$aliases{$x$int}{abc}} {VALUE: $n}
```

---

### Built-in Operators
- **`$document`**: Injects the current state of the document (alias for `$document$current`).
- **`$document$original`**: Injects the initial, unprocessed input text. Useful for referencing the source even after multiple transformations.
- **`$document$current`**: Injects the current state of the document during the pre-processing pass.
- **`$include{path}` (native CLI host command)**: Reads and injects file content. The core does not provide filesystem access.
- **`$import{path}` (native CLI host command)**: Loads a native library exporting `papagaio_plugin_init(Papagaio *)`. The plugin can register commands and modifiers. The CLI keeps it loaded until context shutdown; native plugins run with host process privileges.
- **`$NAME$from{value}`**: Dynamically assigns a processed `value` to `$NAME`. The assignment itself is suppressed from the output, and the variable becomes available for exact-match replacement in the remaining document.

  ```text
  $NAME$from{Alice}
  Hello, $NAME!
  ```
  *Output: `Hello, Alice!`*

---

## CLI Argument Expansion

Papagaio can resolve command-line arguments directly within your source files. This is useful for passing configuration, flags, or metadata into the processing pipeline.

### Positional Arguments
The `argv` array maps as follows (where `argv[0]` is the binary name, invisible to Papagaio):

| Variable | Value |
|---|---|
| `$args$0` | `argv[1]` — the input file/script name |
| `$args$1`, `$args$2`, … | Subsequent positional arguments |
| `$args$count` | Total number of arguments (excludes the binary name, `argv[0]`) |
| `$args$all` | All extra arguments from index 1 onwards (after the script), joined with spaces |

If a `$args$NAME` variable is not found, it is emitted **literally** (e.g. `$args$missing` stays as-is).

### Named Variables (Overrides)
Arguments in the format `key=value` are automatically parsed and can be accessed in two ways:
1. **Explicit**: `$args$key`
2. **Direct**: `$key` (shorthand for `$args$key`)

Direct access (`$key`) will only resolve if `key` does not conflict with a registered command or a built-in directive.

#### Example:
```sh
# Then compile ready.c with clang
```
Inside `input.c`:
```c
const char *v = "$version"; // "1.2.3"
const char *t = "$target";  // "wasm"
const char *f = "$args$1";  // "-O3"
```

---

## C Extensions

Hosts register custom commands and modifiers through the C API. The core does not load libraries. The native CLI exposes `$import{path}` as a host command; other hosts choose their own loader or omit it.

---

## Dynamic Customization

You can redefine the engine's syntax symbols at runtime using the atomic **`$changesymbols`** directive.

### `$changesymbols{sigil}{open}{close}{optional}`
Default: `$changesymbols{$}{{} }{}}{?}`

Example:
```text
$changesymbols{@}{<}{>}{!} @pattern <@n!> <ID: @n> [x] [y]
```
This changes the sigil to `@`, delimiters to `< >`, and the optional marker to `!`. Preprocessor directives (like `$changesymbols` itself) always use the stable `$` and `{}` to remain functional.

---

## Dynamic Built-in Operators

Papagaio provides several built-in operators that give you access to the engine's internal syntax configuration and allow you to precisely inject unrepresentable characters (such as whitespace and binary ASCII) directly into patterns or output text. 

> [!NOTE]
> All built-in operators support the **trailing sigil** syntax (e.g., `$sigil$`). This allows the operator to immediately consume all following whitespace or safely concatenate with adjacent alphanumeric text, exactly like standard variables.

### Reserved Symbol Emitters
When generating macros or writing complex rules, you may need to emit a literal sigil without it being evaluated. Instead of complex double-escaping, you can use:
- **`$sigil`**: Emits the current sigil (e.g., `$`)
- **`$open`**: Emits the current open delimiter (e.g., `{`)
- **`$close`**: Emits the current close delimiter (e.g., `}`)
- **`$marker`**: Emits the current optional marker (e.g., `?`)

**Solving the Infinite Interpretation Problem:**
```text
$pattern {hello} {world $sigil$A$sigil$from{X}}
hello
```
*Output: `world $A$from{X}`* — Since `$sigil` is processed during the single initial pass, it emits a literal `$` that safely bypasses any subsequent evaluation.

### Formatting and Binary Control
For precise layout control, especially inside flex-matched `$pattern` rules that normally skip extra whitespace:
- **`$space`**: Emits a literal space character (`' '`)
- **`$newline`**: Emits a literal newline (`\n`)
- **`$tab`**: Emits a literal tab character (`\t`)

To generate specific binary characters (such as null bytes) or handle complex ASCII injection:
- **`$ascii$code`** (Inline): E.g., `$ascii$65` outputs `A`
- **`$ascii{code}`** (Block): E.g., `$ascii{0}` outputs a binary null byte (`\0`)

---

## Recursive Priority System

Papagaio allows you to control the order of execution and side-effects (such as pattern definitions) using the **`$priority$N`** directive.

- **`$priority$0{...}`**: Maximum priority.
- **`$priority$max{...}`**: Alias for `INT_MIN + 1` (Absolute highest priority).
- **`$priority$min{...}`**: Alias for `INT_MAX - 1` (Absolute lowest priority).
- **`$priority$1`, `$priority$2`, ...**: Successively lower priorities.
- **Recursive Evaluation**: Blocks with higher numerical priority (lower value) are fully processed — including their own nested patterns and commands — before any lower-priority blocks, regardless of their physical position in the file.
- **Unspecified Priority**: Any text not wrapped in a `$priority` block is treated as priority `INT_MAX - 1` (processed last).

#### Example:
```text
$priority$1{ Result: A }
$priority$max{ $pattern{A}{OK} }
```
*Output: `Result: OK`* — even though `A` is used before being defined in the source, the `$priority$max` block ensures the pattern definition happens first.

---

## Dynamic Variable Assignment ($from)

The **`$from`** operator allows you to capture processed content and assign it to a variable at runtime. This turns Papagaio into a stateful processor where variables can be defined, redefined, and chained.

### Syntax
`$NAME$from{...content...}`

1. **Recursive Processing**: The `content` is fully processed (patterns, other assignments) before being stored.
2. **Immediate Registration**: After `VALUE` is processed, the variable is registered before later text is evaluated. This allows for **chained assignments**.
3. **Output Suppression**: The entire `$from` directive is removed from the output text.

### Lexical Scopes and Sandboxing

Every block operator or preprocessing field evaluated dynamically (such as inside `$from`, `$then`, `$else`, `$while`, `$repeat`, and `$until`) is executed in its own **local nested scope**.

- **Sandboxing**: Local variables and patterns are destroyed when their nested block finishes.
- **Automatic Assignment**: Unqualified `$NAME$from{VALUE}` updates the nearest local definition first, then a global definition. If neither exists, it creates a local definition.
- **Pattern Assignment**: Unqualified `$pattern{MATCH}{REPLACEMENT}` updates the nearest local rule with the same match, then the global rule. If neither exists, it creates a local rule.
- **Explicit Scope**: Prefix assignments or pattern declarations with `$local` or `$global`, such as `$global$NAME$from{VALUE}` and `$global$pattern{MATCH}{REPLACEMENT}`.
- The former `$global{NAME}{VALUE}` form is unsupported.
- **Scope Lifetime**: Local definitions disappear when their block ends. Global definitions survive nested scopes but reset at the next top-level `papagaio_process_text()` call.
- **Recursive Nesting**: Local scopes can be nested arbitrarily. Each child scope can read variables from parent scopes, but parent or sibling scopes do not see variables declared exclusively in child scopes.

### Examples

#### Chained Assignments
Variables can depend on previously defined variables within the same document:
```text
$A$from{1}
$B$from{$A$A}
Count: $B
```
*Output: `Count: 11`*

#### Nested Assignments
You can define internal variables while defining a larger block:
```text
$GREET$from{
  $local$USER$from{Alice}
  Hello, $USER!
}
$GREET
```
*Output: `Hello, Alice!`*

#### Interaction with Patterns
Assignments can be used to dynamically generate pattern keys or replacements:
```text
$KEY$from{FOO}
$pattern{$KEY}{BAR}
Result: FOO
```
*Output: `Result: BAR`*

Patterns can also be explicitly global or local inside nested blocks:
```text
$A$from{$global$pattern{cat}{dog}} cat
```
*Output: `dog`* — global patterns survive the nested block and remain active for the rest of the current top-level processing call.

---

## List Operations (`$list`)

Any variable can be treated as a list by accessing it through the `$list` modifier chain. The **separator** can be any string (single character or multi-character) and is itself **processed** before use, allowing dynamic separators.

### Syntax

```
$VARNAME$list{separator}$OPERATION{...arguments}
```

An empty string represents an empty list. With a nonempty separator, `""` represents one empty item. For example, `a,,b` contains three items. A field can be quoted to include the separator: `"red,blue",green` has two items. Double a quote inside a quoted field. If the separator itself starts with `"`, use `'` for quoting instead.

List-valued operations preserve item boundaries by quoting fields when needed. `$push{a,b}` adds **one** item; `$append{a,b}` concatenates **two** items with a comma separator. `$join` renders the decoded fields as plain text. An empty separator (`$list{}`) selects byte mode: one byte per item, no quoting, and results concatenate directly.

### Operations

| Operation | Signature | Emits | Mutates |
|---|---|---|---|
| `head` | `$V$list{sep}$head` | First item, or empty text | No |
| `tail` | `$V$list{sep}$tail` | List without its first item | No |
| `is_empty` | `$V$list{sep}$is_empty` | `1` for an empty list, empty text otherwise | No |
| `append` | `$V$list{sep}$append{other}` | Concatenation of both lists, using the same separator | No |
| `map` | `$V$list{sep}$map{body}` | List of results, one per item | No |
| `filter` | `$V$list{sep}$filter{predicate}` | Original items whose predicate emits nonempty text | No |
| `fold` | `$V$list{sep}$fold{initial}{body}` | Final accumulator, or `initial` for an empty list | No |
| `get` | `$V$list{sep}$get{idx}` | Element at index | No |
| `set` | `$V$list{sep}$set{idx}{content}` | Nothing | Yes |
| `push` | `$V$list{sep}$push{content}` | Nothing | Yes |
| `pop` | `$V$list{sep}$pop` | Last element | Yes |
| `shift` | `$V$list{sep}$shift` | First element | Yes |
| `unshift` | `$V$list{sep}$unshift{content}` | Nothing | Yes |
| `insert` | `$V$list{sep}$insert{idx}{content}` | Nothing | Yes |
| `remove` | `$V$list{sep}$remove{idx}` | Nothing | Yes |
| `swap` | `$V$list{sep}$swap{idx_a}{idx_b}` | Nothing | Yes |
| `reverse` | `$V$list{sep}$reverse` | Nothing | Yes |
| `count` | `$V$list{sep}$count` | Number of elements | No |
| `join` | `$V$list{sep_orig}$join{sep_new}` | List with new separator | No |
| `slice` | `$V$list{sep}$slice{start}{end}` | Sub-list from start to end | No |
| `find` | `$V$list{sep}$find{pat}` | First **whole element** matching `pat` | No |
| `contains` | `$V$list{sep}$contains{pat}` | Index of `pat` **within** matching element | No |
| `replace` | `$V$list{sep}$replace{pat}{rep}` | First match found; updates the **whole element** | Yes |

**Index rules**: zero-based; negative indices count from the end (`-1` = last); out-of-range access emits `""` silently.

### Iteration and scope

`map`, `filter` and `fold` visit a snapshot from left to right. Each iteration binds `$item` in a fresh local scope. `fold` evaluates `initial` once and binds `$acc` to the previous result. The entire body output becomes the next accumulator. Nested operations restore the outer bindings. Explicit assignments and mutations inside a body still follow normal scope rules.

Whitespace in a body is output. For predicates, even a space or `0` counts as true. Use `$compare` for exact text comparisons. Save list results with `$from` to reuse them.

```text
$L$from{red,blue,red}
$L$list{,}$head$compare{red}$then{yes}$else{no}  → yes
$L$list{,}$tail                                 → blue,red
$L$list{,}$is_empty$then{empty}$else{full}       → full
$L$list{,}$map{[$item]}                         → [red],[blue],[red]
$L$list{,}$filter{$item$compare{red}}            → red,red
$L$list{,}$fold{start}{$acc/$item}              → start/red/blue/red
```

### Examples

```text
$FRUITS$from{apple,banana,orange}

$FRUITS$list{,}$get{0}    → apple
$FRUITS$list{,}$get{-1}   → orange
$FRUITS$list{,}$count     → 3
```

```text
$L$from{a,b,c}
$L$list{,}$push{d}
$L$list{,}$set{1}{B}
$L                        → a,B,c,d
```

```text
$STACK$from{x,y,z}
Popped: $STACK$list{,}$pop
Rest: $STACK              → Popped: z  /  Rest: x,y
```

```text
$CSV$from{one,two,three}
$CSV$list{,}$join{ | }    → one | two | three
```

```text
$PATH$from{/usr/local/bin}
$PATH$list{/}$get{-1}     → bin
```

```text
/* Dynamic separator from variable */
$SEP$from{,}
$L$from{x,y,z}
$L$list{$SEP}$get{2}      → z

$L$from{a,b,c,d,e}
$L$list{,}$slice{1}{4}    → b,c,d
```

### Unary arithmetic with lists

Papagaio has no built-in arithmetic evaluator. Represent each unit by `x` and zero by an empty list. Addition concatenates lists. Multiplication appends the second list once per item in the first. `$count` is only needed to display a decimal result.

```text
$A$from{x,x}
$B$from{x,x,x}
$SUM$from{$A$list{,}$append{$B}}
$PRODUCT$from{$A$list{,}$fold{}{$acc$list{,}$append{$B}}}
$SUM                       → x,x,x,x,x
$PRODUCT                   → x,x,x,x,x,x
$PRODUCT$list{,}$count     → 6
```

[The unary calculator](examples/calculator.pap) also demonstrates subtraction floored at zero and integer division. Division consumes one marker from `LEFT` per input marker. Each time `LEFT` becomes empty, it resets to the divisor and adds one marker to the quotient.

### Optional integer commands

Build the native plugin with `make papagaio integers` (GCC or Clang). Start a script with `$import{./integers.so}`. A leading literal import runs before assignments, lists and flow. Paths are relative to the working directory.

```sh
./papagaio -e '$import{./integers.so}$a$from{4}$b$from{5}$add{$a}{$b}'
```

The result is `9`. Each command receives one block per operand. Variables use `$a`; bare `a` is text.

```text
$import{./integers.so}
$mul{$add{2}{3}}{4}
$eq{$mod{7}{2}}{0}$then{even}$else{odd}
$L$from{$range{5}}
$L$list{,}$map{$mul{$item}{$item}}
$L$list{,}$fold{0}{$add{$acc}{$item}}
```

The four results are `20`, `odd`, `0,1,4,9,16` and `10`.

- `$add`, `$sub`, `$mul`, `$div`, `$mod` take two signed 64-bit decimal integers. Division truncates toward zero. The remainder has the dividend's sign. Invalid inputs, overflow and division by zero fail the processing call.
- `$eq`, `$ne`, `$lt`, `$le`, `$gt`, `$ge` compare integers. They emit `1` for true and empty text for false, suitable for `$then`, `$else` and `$filter`.
- `$and{a}{b}`, `$or{a}{b}`, `$not{a}` treat zero and empty text as false. Both operands are evaluated. Use `$then` and `$else` for lazy branches. Papagaio's textual `$then` treats the string `0` as nonempty.
- `$range{stop}`, `$range{start}{stop}` and `$range{start}{stop}{step}` produce comma-separated integers, excluding `stop`. Defaults: start `0`, step `1`. Use a negative step to descend. The limit is 1,000,000 items.
- `$seed{42}` resets the context's deterministic sequence. `$random{min}{max}` includes both endpoints. The default seed is `0`. Use `$priority$0{$seed{42}}` to seed before a list body or `$from` runs.

Run `make test_integers` to check the plugin. Embedded hosts can [register the extension directly](API.md#optional-integer-extension).

---

## Execution Control (`$once`, `$normalize`, `$never`, `$strict`)

Papagaio operates as a one-pass text evaluator by default to ensure deterministic transpilation and avoid infinite recursion. To control the depth of evaluation dynamically, Papagaio provides explicit execution barriers.

### `$once{...}`
Processes the content once in a nested scope with ordinary patterns disabled. The result does not trigger further pattern replacements in the parent pass.

### `$normalize{...}`
Recursively evaluates the content **until it stops changing** (up to a safe internal limit). The final output is then returned to the parent scope, where it may trigger further pattern matching. This is ideal for deep transpilation and expanding generated code.

### `$never{...}`
Completely escapes evaluation. The contents are extracted early and bypassed during all engine passes, ensuring that no patterns, commands, or variables inside the block are touched. The raw text is safely emitted exactly as it was written.

### `$strict{...}`
An unknown list operation or invalid argument count inside this block makes `papagaio_process_text` return `NULL`. `papagaio_last_error` reports the first error. The CLI prints `Error: <message>` to stderr and exits with status 1. Blocks may be nested; the previous mode is restored when the block ends, and the error state is reset on the next top-level call.

### Examples
```text
$once{ $pattern{A}{10} A }        → 10 (A remains unbound in outer scope)
$never{$L$list{,}$head}           → $L$list{,}$head
$strict{$L$from{a,b}$L$list{,}$head} → a
$strict{$L$list{,}$fold{seed}}    → hard error (missing body)
```

## Flow Control Operators

Papagaio provides operators for conditional logic and value chaining. These are treated as **suffix modifiers** that can be appended to any variable, list operation, or expression.

### Syntax

```
$VAL$compare{target}
$VAL$find{pattern}
$VAL$contains{pattern}
$VAL$replace{pattern}{replacement}
$VAL$slice{start}{end}
$VAL$then{content}
$VAL$else{content}
```

| Operator | Behavior |
|---|---|
| **`compare`** | If `$VAL` matches `target`, emits `$VAL`. Otherwise, emits `""`. |
| **`find`** | Performs a non-anchored search for `pattern` in `$VAL`. Emits the matched substring. |
| **`contains`** | Performs a non-anchored search. Emits the character index of the first match (or `""`). |
| **`replace`** | Replaces the first match of `pattern` with `replacement`. Emits the OLD match. |
| **`slice`** | Returns a substring from `start` to `end`. Supports negative indices. |
| **`then`** | If `$VAL` is **not empty**, processes and emits `content`. Otherwise, emits `""`. |
| **`else`** | If `$VAL` **is empty**, processes and emits `content`. Otherwise, passes `$VAL` through. |
| **`repeat`** | `$repeat{N}{code}` | Executes `code` N times. Emits nothing; used for side effects. |
| **`while`** | `$while{pat}{code}` | Executes `code` while its result matches `pat`. Emits the last successful result. |
| **`until`** | `$until{pat}{code}` | Executes `code` until its result matches `pat`. Emits the match that caused the break. |
| **`byte`** | `$byte{code}` | Appends a byte (0-255) to the variable or current stream. |

### Chaining (If-Then-Else)

Operators can be chained to create complex conditional logic. The output of one operator becomes the input for the next.

#### Basic If-Then:
```text
$A$from{hello}
$A$compare{hello}$then{Matched!}   → Matched!
$A$compare{world}$then{Matched!}   → (empty)
```

#### If-Then-Else Pattern:
```text
$A$from{abc}
$A$compare{abc}$then{YES}$else{NO} → YES
$A$compare{xyz}$then{YES}$else{NO} → NO

#### Search and Extract:
```text
$A$from{user_id: 12345}
$A$find{$d+}$                → 12345
$A$contains{id}             → 5
$A$replace{$d+}{HIDDEN} $A  → 12345 user_id: HIDDEN

#### Slicing:
```text
$A$from{hello world}
$A$slice{0}{5}              → hello
$A$slice{-5}                → world
```
```
```

### Standalone and Braced Usage

- **Standalone**: If used without a preceding variable (e.g., `$else{default}`), the input is assumed to be an empty string.
- **Braced**: You can pipe arbitrary braced expressions into flow operators: `${some content}$then{has content!}`.

#### Example:
```text
$L$from{a,b,c}
$R$from{$L$list{,}$get{0}}
$R$compare{a}$then{Is A}$else{Not A} → Is A
```

---

---

## Building

```sh
make            # Core & CLI
make wasm       # WebAssembly build (via Emscripten)
make test       # Run comprehensive test suite
```

---

## System Limits

| Feature | Limit | Rationale / Detail |
|---|---|---|
| **Symbol Length** | 15 characters | Sigils, delimiters (`{`, `}`), and markers are stored in fixed 16-byte buffers. |
| **String Size** | Unlimited | All internal buffers (`StrBuf`) use dynamic `realloc`. Limited only by available RAM. |
| **Pattern Count** | Unlimited | Registered rules are stored in a dynamic array. |
| **Priority Range** | `INT_MIN` to `INT_MAX` | Priorities are handled as standard signed integers. |
| **Recursion Depth** | Stack-limited | Deeply nested patterns or priority blocks are processed recursively. |

## References

- [cpp](https://en.wikipedia.org/wiki/C_preprocessor)
- [m4](https://www.gnu.org/software/m4/)
