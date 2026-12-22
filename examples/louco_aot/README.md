# Louco AOT Transpiler Example

This example demonstrates how a host can register commands for an Ahead-Of-Time (AOT) transpiler from Louro math expressions into C code, without modifying Papagaio's core.

## Files
- `aot_plugin.c`: C command handlers for `$aot_thunks` and `$aot_c`. The host must link and register these handlers before processing text.
- `aot_template.pap`: The Papagaio template that formats generated C code into a complete C file.
- `my_env.h`: A sample environment header that defines variables (`player_x`, `speed`, etc.) used in the script.
- `script.txt`: A sample Louro expression.

## Host Integration

Compile the handlers into an object file:
```bash
gcc -c -fPIC -I../../src -DENV_HEADER='"my_env.h"' aot_plugin.c -o aot_plugin.o
```

Link the object into a host program and register its handlers with `papagaio_register_command()`. The host may also package it as a native plugin and expose the `papagaio_plugin_init(Papagaio *)` entry point for CLI `$import{path}`.
