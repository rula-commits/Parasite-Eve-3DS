#!/usr/bin/env python3
"""Reads the game's own CMakeLists.txt and works out which files to compile.

Keeping the list upstream means a newer release usually needs no change here.
"""
import os, re

SKIP_LIBS = re.compile(r'test|prototype', re.I)

def _strip(text):
    return re.sub(r'(?m)#.*$', '', text)

def game_sources(root):
    text = _strip(open(os.path.join(root, 'CMakeLists.txt'), encoding='utf-8').read())
    defs = dict(re.findall(r'target_compile_definitions\((parasite-eve-original[\w-]*)\s+PRIVATE\s+(PE_OVERLAY=\w+)\)', text))
    out, seen = [], set()
    for name, body in re.findall(r'add_library\((parasite-eve-original[\w-]*)\s+OBJECT\s+([^)]*)\)', text):
        if SKIP_LIBS.search(name):
            continue
        for src in body.split():
            if src.endswith('.c') and (name, src) not in seen:
                seen.add((name, src))
                out.append((src, [defs[name]] if name in defs else []))
    return out

def psyz_sources(root):
    base = os.path.join(root, 'third_party', 'psyz', 'psyz')
    text = _strip(open(os.path.join(base, 'CMakeLists.txt'), encoding='utf-8').read())
    body = re.search(r'set\(PSYZ_SOURCES\s+([^)]*)\)', text).group(1)
    return [os.path.normpath(os.path.join('third_party/psyz/psyz', s)) for s in body.split()]

# The port's optional features that the kit uses, and what they need of its mod host.
MODS = {
    'mods/host': 'api_native api_native_game checkpoint_game chrysler_save combat_presets content_api economy_policy encounter equip_sync extension_store '
                 'game game_facts imported_saves inventory_api legacy_guard main_menu mod_core mod_host mod_menu mod_state pages present profile_transactions '
                 'recovery_snapshot registry save save_core save_query scene shop_api speed',
    'mods/pe_qol': 'bag_sort battle_frequency chrysler_map dialogue_skip encounters hidden_sparkles inventory_menu key_items key_menu '
                   'minimap move scene_forward',
    'mods/pe_stacks': 'stacks',
    'mods/pe_quicksave': 'quicksave',
}

def mod_sources():
    return ['%s/pe_%s.c' % (d, n) for d, names in MODS.items() for n in names.split()]

if __name__ == '__main__':
    import sys
    g, p = game_sources(sys.argv[1]), psyz_sources(sys.argv[1])
    print(len(g), 'game files,', len(p), 'library files')
    for s, d in g: print(s, *d)
