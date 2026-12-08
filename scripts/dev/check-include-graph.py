from collections import Counter
from graphlib import CycleError, TopologicalSorter
import os
import re
import subprocess
import sys

extensions = {'.c', '.cc', '.cpp', '.h', '.hpp', '.mm', '.m', '.swift', '.java'}
files = {
    os.fsdecode(p)
    for p in subprocess.check_output(['git', 'ls-files', '-z', 'src']).split(b'\0')
    if p.count(b'/') >= 2 and os.path.splitext(os.fsdecode(p))[1] in extensions
}
if not files:
    sys.exit('Запустите проверку из корня рабочей копии BreezeCAD')

lower_layers = {'core', 'sketch', 'sheetmetal', 'document'}
presentation_layers = {'ui', 'app'}
pattern = re.compile(r'^\s*#\s*include\s*"([^"]+)"')
edges = Counter()
locations = {}
violations = []
for source in sorted(files):
    owner = source.split('/')[1]
    with open(source, encoding='utf-8', errors='replace') as stream:
        for line, text in enumerate(stream, 1):
            match = pattern.match(text)
            if not match:
                continue
            header = match.group(1)
            for root in (os.path.dirname(source), 'src'):
                target = os.path.normpath(os.path.join(root, header))
                if target not in files:
                    continue
                dependency = target.split('/')[1]
                if owner != dependency:
                    edges[owner, dependency] += 1
                    locations.setdefault((owner, dependency), f'{source}:{line}')
                    if owner in lower_layers and dependency in presentation_layers:
                        violations.append(f'{source}:{line}: {owner} → {dependency} ({target})')
                break

print(f'{len(files)} исходников, {sum(edges.values())} включений, {len(edges)} пар')
for (owner, dependency), count in sorted(edges.items()):
    print(f'{owner} → {dependency}: {count}')

graph = TopologicalSorter()
for owner, dependency in sorted(edges):
    graph.add(owner, dependency)
try:
    graph.prepare()
except CycleError as error:
    # graphlib reports predecessor order, while our arrows point to dependencies.
    cycle = error.args[1][::-1]
    violations.append('Цикл: ' + ' → '.join(cycle))
    for edge in zip(cycle, cycle[1:]):
        violations.append(f'{locations[edge]}: {edge[0]} → {edge[1]}')

if violations:
    print('\n'.join(violations), file=sys.stderr)
    sys.exit(1)
print('OK: границы слоёв и отсутствие межмодульных циклов')
