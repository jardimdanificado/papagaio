"""Build and exercise the generated header without any core source files."""
import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]

ENGINE = """\
#include <stdio.h>
#include "papagaio.h"
#define PAPAGAIO_IMPLEMENTATION
#include "papagaio.h"
#include "papagaio.h"

#if defined(_DEFAULT_SOURCE) || defined(_POSIX_C_SOURCE) || defined(PAP_SIGIL)
#error The standalone header must not leak feature-test or private macros.
#endif
"""

CLIENT = """\
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "papagaio.h"
#include "papagaio.h"

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    Papagaio *ctx = papagaio_open();
    if (!ctx) return 1;
    char *out = papagaio_process_text(ctx, argv[1], strlen(argv[1]));
    const char *error = papagaio_last_error(ctx);
    int failed = !out;
    if (error) fprintf(stderr, "%s", error);
    if (out) fputs(out, stdout);
    free(out);
    papagaio_close(ctx);
    return failed;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("header", type=Path)
    args = parser.parse_args()
    cc = shlex.split(args.cc)
    tests = json.loads((ROOT / "tests/tests.json").read_text(encoding="utf-8"))["tests"]
    with tempfile.TemporaryDirectory(prefix="papagaio-header-") as tmp:
        work = Path(tmp)
        header = args.header.read_bytes()
        shutil.copyfile(args.header, work / "papagaio.h")
        (work / "engine.c").write_text(ENGINE, encoding="utf-8")
        (work / "client.c").write_text(CLIENT, encoding="utf-8")
        binary = work / ("test.exe" if os.name == "nt" else "test")
        flags = ["-std=c11", "-pedantic-errors", "-Wall", "-Wextra", "-Werror", "-O2"]
        subprocess.run(cc + flags + ["engine.c", "client.c", "-o", str(binary)], cwd=work, check=True)

        for test in tests:
            result = subprocess.run([binary, test["code"]], cwd=work, capture_output=True,
                                    text=True, encoding="utf-8", timeout=15)
            assert result.returncode == 0 and not result.stderr, (test["name"], result.stderr)
            assert result.stdout.strip() == test["expected"].strip(), (test["name"], result.stdout)

        result = subprocess.run([binary, "$strict{$L$list{,}$fold{seed}}"], cwd=work,
                                capture_output=True, text=True, timeout=15)
        assert result.returncode == 1 and not result.stdout and "$fold" in result.stderr, result

        # Changing only the distribution format must not change its contents.
        subprocess.run([sys.executable, str(ROOT / "scripts/generate-header.py"),
                        str(ROOT / "src/papagaio.h"), str(ROOT / "src/papagaio.c"),
                        str(work / "regenerated.h")], check=True)
        assert header == (work / "regenerated.h").read_bytes(), "header generation is not deterministic"

    print(f"Single header: {len(tests)}/{len(tests)} cases passed; strict C11, two translation units, repeated includes.")


if __name__ == "__main__":
    main()
