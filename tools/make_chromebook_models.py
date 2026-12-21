#!/usr/bin/env python3
"""usb/chromebook_models.tsv for hook.sh's DEVICE_MODEL=auto: Chromebook board/variant code name (DMI product_name,
upper case) -> marketing name, from ChromeOS's public recovery image list:
  curl -o recovery2.json https://dl.google.com/dl/edgedl/chromeos/recovery/recovery2.json
  python3 tools/make_chromebook_models.py recovery2.json > usb/chromebook_models.tsv
A board sold under several names gets its most common one, cut to one model of at most 40 characters."""
import collections, json, re, sys
d = json.load(open(sys.argv[1]))
names = collections.defaultdict(collections.Counter)
for e in d:
    hw, name = e.get('hwidmatch', ''), (e.get('name') or '').strip()
    if not hw or not name:
        continue
    m = re.match(r'^\^?\(?([A-Z0-9_|]+)', hw)
    if not m:
        continue
    for tok in m.group(1).split('|'):
        tok = tok.split('-')[0].split('_')[0]
        if len(tok) >= 3:
            names[tok][name] += 1
def short(name, limit=40):
    """One model, at most limit characters: the first of 'A / B' or 'A -- B', no model-number lists."""
    name = re.split(r'\s+(?:/|--|-|or)\s+', name)[0].strip()
    words = name.split()
    for i in range(1, len(words)):		# 'ASUS Chromebook CZ11 (..) ASUS Chromebook CZ12 ..': the first one
        if words[i] == words[0] and i > 1:
            name = ' '.join(words[:i])
            break
    if len(name) > limit:
        name = re.sub(r'\s*\([^)]*\)?', '', name).strip()
    if len(name) > limit:
        name = name[:limit + 1].rsplit(' ', 1)[0]
    return name.rstrip(' .,(').strip()


out = []
for tok in sorted(names):
    name = names[tok].most_common(1)[0][0]
    name = re.sub(r'\s+', ' ', name).replace('\t', ' ')
    name = re.sub(r'[^A-Za-z0-9 ._+()/-]', '', name).strip()
    name = short(name)
    if name:
        out.append(f'{tok}\t{name}')
print('\n'.join(out))
