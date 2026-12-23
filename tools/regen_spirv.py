"""Compiles the shaders and stores what changed in the engine.

The renderer runs SPIR-V that is part of the program: the arrays in
engine/renderer/gpu/vulkan/*_spirv.h. shader_table.h lists every array with the
GLSL source it comes from (in this folder) and the defines it is compiled with.
This compiles them all and rewrites the arrays whose code is no longer that of
their source. What a compiler writes beside the code (names, its version) does
not count, so another version of it changes nothing.

    python tools/regen_spirv.py            write what changed
    python tools/regen_spirv.py --check    only say what would (shadersource_check does the same)

glslangValidator comes from the Vulkan SDK: on the PATH, below VULKAN_SDK, or
named by GLSLANG.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
VULKAN = HERE.parent / "engine" / "renderer" / "gpu" / "vulkan"

# OpSourceContinued, OpSource, OpSourceExtension, OpName, OpMemberName, OpString, OpLine, OpNoLine, OpModuleProcessed
DEBUG = {2, 3, 4, 5, 6, 7, 8, 317, 330}


def compiler() -> str:
    named = os.environ.get("GLSLANG") or shutil.which("glslangValidator")
    if named:
        return named
    sdk = os.environ.get("VULKAN_SDK")
    tries = [Path(sdk) / "Bin" / "glslangValidator.exe", Path(sdk) / "bin" / "glslangValidator"] if sdk else []
    tries += sorted(Path("C:/VulkanSDK").glob("*/Bin/glslangValidator.exe"), reverse=True)
    for t in tries:
        if t.exists():
            return str(t)
    sys.exit("glslangValidator not found: install the Vulkan SDK, or name it in GLSLANG")


def code(words: list[int]) -> list[int]:
    """The instructions that make a difference: no header (it names the compiler), no debug ones."""
    out, i = [], 5
    while i < len(words):
        n = max(words[i] >> 16, 1)
        if words[i] & 0xFFFF not in DEBUG:
            out += words[i:i + n]
        i += n
    return out


def source_of(name: str) -> Path:
    for folder in (HERE, VULKAN / "shaders"):   # as shadersource_check looks for them
        if (folder / name).exists():
            return folder / name
    sys.exit(f"shader_table.h names {name}, and there is no such source")


def main() -> int:
    check = "--check" in sys.argv[1:]
    table = (VULKAN / "shader_table.h").read_text(encoding="utf-8")
    rows = re.findall(r'GWS_SHADER_ROW\(X, "([^"]+)", "([^"]*)", (\w+)\)', table)
    headers = {p: p.read_bytes().decode("utf-8") for p in sorted(VULKAN.glob("*_spirv.h"))}
    home = {a: p for p, text in headers.items() for a in re.findall(r"static const uint32_t (\w+)\[\]", text)}
    tool = compiler()

    with tempfile.TemporaryDirectory() as tmp:
        def compile_row(row):
            name, flags, array = row
            out = Path(tmp) / (array + ".spv")
            target = [] if "--target-env" in flags else ["--target-env", "vulkan1.2"]
            r = subprocess.run([tool, "-V", *target, *flags.split(), "-o", str(out), str(source_of(name))],
                               capture_output=True, text=True)
            return (r.stdout + r.stderr) if r.returncode else out.read_bytes()

        with ThreadPoolExecutor(4) as pool:
            compiled = list(pool.map(compile_row, rows))

    changed, broken = 0, 0
    for (name, flags, array), spv in zip(rows, compiled):
        if isinstance(spv, str):
            print(f"{name} {flags}\n{spv}")
            broken += 1
            continue
        words = [int.from_bytes(spv[i:i + 4], "little") for i in range(0, len(spv), 4)]
        path = home[array]
        found = re.search(r"static const uint32_t " + array + r"\[\] = \{(.*?)\n\};(\r?\n)"
                          r"static const uint32_t " + array + r"_size = \d+(u?);", headers[path], re.S)
        if not found:
            sys.exit(f"{path.name}: {array} is not written the way this knows")
        if code([int(w, 16) for w in re.findall(r"0x([0-9A-Fa-f]+)", found[1])]) == code(words):
            continue
        changed += 1
        print(f"{'differs' if check else 'written'}: {array} ({name}{' ' + flags if flags else ''}), {len(spv)} bytes")
        lines = [f"static const uint32_t {array}[] = {{"]
        lines += ["    " + ", ".join(f"0x{w:08X}u" for w in words[i:i + 8]) + "," for i in range(0, len(words), 8)]
        lines += ["};", f"static const uint32_t {array}_size = {len(spv)}{found[3]};"]
        headers[path] = headers[path][:found.start()] + found[2].join(lines) + headers[path][found.end():]
        if not check:
            path.write_bytes(headers[path].encode("utf-8"))
    print(f"{len(rows)} shaders, {changed} {'out of date' if check else 'written'}" + (f", {broken} do not compile" if broken else ""))
    return 1 if broken or (check and changed) else 0


if __name__ == "__main__":
    raise SystemExit(main())
