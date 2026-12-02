import json, sys

def walk(node, out):
    a = node.get('attributes', {})
    t = a.get('text', '')
    c = a.get('bounds', '')
    if t or c:
        out.append((t, c, a.get('type', '')))
    for ch in node.get('children', []):
        walk(ch, out)

data = json.load(open(sys.argv[1] if len(sys.argv) > 1 else '/mnt/d/rbq/RunHe/ui.json', encoding='utf-8'))
out = []
walk(data, out)
for t, c, ty in out:
    if t.strip():
        print('%-20s %s  %s' % (t[:20], c, ty[:12]))
