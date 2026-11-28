"""Put a generated SPIR-V header's arrays inside `namespace gws::renderer::gpu`
(and write it with LF endings).

spv_to_header.py writes its arrays at global scope. gbuffer_demo_spirv.h has
always kept them in the renderer's namespace -- tools/shadersource_check opens
that namespace with a using-directive, and a header regenerated without it left
the namespace undeclared there. Usage: wrap_spirv_namespace.py <header.h>
"""
import sys
from pathlib import Path

p = Path(sys.argv[1])
text = p.read_text(encoding="utf-8").replace("\r\n", "\n")
if "namespace gws::renderer::gpu" not in text:
    head, sep, body = text.partition("#include <cstdint>\n")
    assert sep, f"{p}: no #include <cstdint> to wrap after"
    text = head + sep + "\nnamespace gws::renderer::gpu {\n" + body.rstrip("\n") + "\n\n} // namespace gws::renderer::gpu\n"
p.write_bytes(text.encode("utf-8"))
print(f"{p.name}: arrays in gws::renderer::gpu")
