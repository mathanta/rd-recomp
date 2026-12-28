#!/usr/bin/env python3
"""Fails if anything that could be game content is in the repository. Run before every push.
Only listed kinds of text file are allowed, so a new kind is refused until someone looks at it."""
import pathlib, sys
ROOT = pathlib.Path(__file__).resolve().parent.parent
ALLOWED = {'.cpp', '.h', '.py', '.md', '.txt', '.patch', '.toml', '.cmd', '.ps1', '.svg'}
NAMES = {'.gitignore', '.gitattributes', 'LICENSE', 'NOTICE'}
bad = []
for p in ROOT.rglob('*'):
    if not p.is_file() or {'.git', '__pycache__'} & set(p.relative_to(ROOT).parts):
        continue
    rel = str(p.relative_to(ROOT))
    if p.suffix not in ALLOWED and p.name not in NAMES:
        bad.append(f'{rel}: this kind of file is not allowed')
    elif p.name.startswith(('output_', 'main_output')):
        bad.append(f'{rel}: recompiled game code')
    elif b'\0' in p.read_bytes():
        bad.append(f'{rel}: binary data')
    elif p.stat().st_size > 400_000:
        bad.append(f'{rel}: unexpectedly large')
print('\n'.join(bad) or 'clean: no game files found')
sys.exit(1 if bad else 0)
