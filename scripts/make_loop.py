#!/usr/bin/env python3
"""Cuts the game's own main loop out of boot/main.c, so the kit carries no copy of it."""
import re, sys
text = open(sys.argv[1], encoding='utf-8').read()
start = re.search(r'\n    mode = 0;\s*\n\s*(for \(;;\) \{\s*\n\s*state = &g_GameState;)', text)
end = text.index('\nshutdown:', start.end()) if start else -1
if not start or end < 0:
    sys.exit('The game source has changed: its main loop was not found.')
flags = ''.join(l + '\n' for l in text.splitlines() if re.match(r'#define STATE_FLAG_\w+ ', l))
open(sys.argv[2], 'w', encoding='utf-8').write(flags + text[start.start(1):end] + '\n')
