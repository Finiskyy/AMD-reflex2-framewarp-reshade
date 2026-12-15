# Makes the HLSL that ReShade's code generator emits compile with Wine's HLSL compiler, without changing its meaning.
# Wine's compiler hangs on, or rejects, three things ReShade emits for every effect:
#   - the sampler pattern: static const __sampler2D_float4 V__Name = { texture, sampler }; ... V__Name.t.Sample(V__Name.s,
#     ...), rewritten into plain texture and sampler references;
#   - the "unorm"/"snorm" texture type modifiers (format hints), dropped;
#   - the [fastopt] loop attribute (an optimisation hint), dropped.
#   python3 for_wine.py <in.hlsl> <out.hlsl>
import re, sys
s = open(sys.argv[1]).read()
pairs = dict()
def keep(m):
    pairs[m.group(1)] = (m.group(2), m.group(3))
    return ''
s = re.sub(r'static const __sampler\w+ (\w+) = \{ (\w+), (\w+) \};', keep, s)
for name, (tex, smp) in pairs.items():
    s = re.sub(r'\b%s\.t\b' % name, tex, s)
    s = re.sub(r'\b%s\.s\b' % name, smp, s)
    if re.search(r'\b%s\b' % name, s):
        sys.exit('unstruct: %s is still used in a way this script does not rewrite' % name)
s = re.sub(r'<\s*(?:unorm|snorm)\s+', '<', s)
s = s.replace('[fastopt]', '')
open(sys.argv[2], 'w').write(s)
