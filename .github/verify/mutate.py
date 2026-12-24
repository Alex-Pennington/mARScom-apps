"""Undo one part of the change: mutate.py APPS NAME. The new tests must then fail."""
import subprocess
import sys
from pathlib import Path

apps, name = Path(sys.argv[1]) / 'appliance', sys.argv[2]


def sub(path, old, new):
    p = apps / path
    s = p.read_text()
    assert s.count(old) == 1, (path, old, s.count(old))
    p.write_text(s.replace(old, new))


if name == 'keys-block':
    sub('src/guide.cpp', '    if (!p.example.empty()) {\n        L.push_back("");',
        '    if (!p.keys.empty()) {\n        L.push_back("");\n        L.push_back("Keys:");\n'
        '        for (auto& k : p.keys) L.push_back("  " + k.key + "  " + k.what);\n    }\n'
        '    if (!p.example.empty()) {\n        L.push_back("");')
elif name == 'no-digest-core':
    sub('src/api_guide.cpp', '    ctx.sha256 = sv::digest_hex;\n', '')
elif name == 'no-digest-ale':
    sub('src/api_help.cpp', '    ctx.sha256 = sv::digest_hex;\n', '')
elif name == 'no-setup-profile':
    sub('src/first_start_core.cpp', '                ctx.profile = settings::value("screen-profile");\n', '')
elif name == 'any-language':
    sub('src/guide.cpp', 'return error_reply("language is en or ste");', '{}')
elif name == 'mark-never-current':
    sub('cmake/guide_pages.cmake', 'set(_current true)', 'set(_current false)')
elif name == 'no-members':
    sub('src/guide.cpp', '    w.field("language", std::string(s.ste ? "ste" : "en")).field("fallback", s.fallback).field("stale", s.stale);\n',
        '    (void)w;\n    (void)s;\n')
else:
    sys.exit('unknown mutation')
