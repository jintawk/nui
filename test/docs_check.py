#!/usr/bin/env python3
"""docs_check.py - the docs name every Lua call and every layer command, and none that are gone.

    python docs_check.py               compare src with docs (exit 1 on a difference)
    python docs_check.py --self-test   broken temp copies must each fail, the real tree must pass

What it reads:
  src/host.cpp            the table `HostFn const fns[]` in host_open: {"name", guarded<l_name>}
  docs/lua-api.md         the calls in the ### headings: ### `name(args) -> results`
  src/ops.cpp             in ops_parse, `case 'X': if (!need(n))` (n counts the letter), or `case 'X': break;`
  docs/layer-commands.md  the table under "## The commands": the letter, and its fields ([field] is optional)
It checks names, and for the layer commands the number of required fields. It does not check what the
text says about them. A table or function it cannot find is an error, not an empty list.
"""
import os
import re
import shutil
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FILES = ['src/host.cpp', 'src/ops.cpp', 'docs/lua-api.md', 'docs/layer-commands.md']


def read(root, rel):
    with open(os.path.join(root, rel), encoding='utf-8') as f:
        return f.read()


def between(text, start, end, what):
    a = text.find(start)
    b = text.find(end, a + len(start)) if a >= 0 else -1
    if b < 0:
        raise ValueError('%s not found: change docs_check.py with it' % what)
    return text[a + len(start):b]


def code_calls(root):
    table = between(read(root, 'src/host.cpp'), 'static HostFn const fns[] = {', '};', 'fns[] in src/host.cpp')
    table = re.sub(r'//[^\n]*', '', table)
    return set(re.findall(r'\{\s*"(\w+)"\s*,', table))


def doc_calls(root):
    out = set()
    for line in read(root, 'docs/lua-api.md').splitlines():
        if line.startswith('### '):
            for span in re.findall(r'`([^`]*)`', line):
                m = re.match(r'(\w+)\(', span)
                if m:
                    out.add(m.group(1))
    return out


def code_commands(root):
    """letter -> required fields after the letter, from the parser that ships"""
    text = read(root, 'src/ops.cpp')
    at = text.rfind('bool ops_parse(char const* text, std::size_t n')
    if at < 0:
        raise ValueError('ops_parse not found in src/ops.cpp: change docs_check.py with it')
    body = between(text[at:], 'switch (c.k) {', 'default:', 'the switch of ops_parse in src/ops.cpp')
    out = {}
    for letter, rest in re.findall(r"case '(.)':([^\n]*)", body):
        need = re.search(r'need\((\d+)\)', rest)
        out[letter] = int(need.group(1)) - 1 if need else 0
    return out


def doc_commands(root):
    table = between(read(root, 'docs/layer-commands.md'), '## The commands\n', '\n#', 'the table of commands')
    out = {}
    for line in table.splitlines():
        m = re.match(r'\| `(\w)` \| *(?:`([^`]*)`)? *\|', line)
        if m:
            out[m.group(1)] = len(re.sub(r'\[[^\]]*\]', '', m.group(2) or '').split())
    return out


def check(root):
    """-> a list of differences"""
    bad = []
    try:
        code, doc = code_calls(root), doc_calls(root)
        cmds, dcmds = code_commands(root), doc_commands(root)
    except ValueError as e:
        return [str(e)]
    for what, names in (('Lua calls in src/host.cpp', code), ('calls in docs/lua-api.md', doc),
                        ('commands in src/ops.cpp', cmds), ('commands in docs/layer-commands.md', dcmds)):
        if not names:
            bad.append('found no %s: change docs_check.py with the file' % what)
    bad += ['%s() is in src/host.cpp and has no ### heading in docs/lua-api.md' % n for n in sorted(code - doc)]
    bad += ['%s() has a heading in docs/lua-api.md and is not in src/host.cpp' % n for n in sorted(doc - code)]
    bad += ['command %s is in src/ops.cpp and not in docs/layer-commands.md' % n for n in sorted(set(cmds) - set(dcmds))]
    bad += ['command %s is in docs/layer-commands.md and not in src/ops.cpp' % n for n in sorted(set(dcmds) - set(cmds))]
    bad += ['command %s needs %d fields in src/ops.cpp and has %d in docs/layer-commands.md' % (n, cmds[n], dcmds[n])
            for n in sorted(set(cmds) & set(dcmds)) if cmds[n] != dcmds[n]]
    if not bad:
        print('docs_check: %d Lua calls and %d layer commands, all documented' % (len(code), len(cmds)))
    return bad


# name, file, old text, new text, what the check must say
BREAKS = [
    ('a call added to the code', 'src/host.cpp', '{"version", guarded', '{"brand_new", guarded<l_version>}, {"version", guarded',
     'brand_new() is in src/host.cpp'),
    ('a call removed from the code', 'src/host.cpp', '{"us", guarded<l_us>},', '', 'us() has a heading'),
    ('a call removed from the docs', 'docs/lua-api.md', '### `order(', '### `Order ', 'order() is in src/host.cpp'),
    ('a command added to the code', 'src/ops.cpp', "case 'c': break;", "case 'Z': if (!need(3)) return false; break;\n        case 'c': break;",
     'command Z is in src/ops.cpp'),
    ('a command removed from the docs', 'docs/layer-commands.md', '| `G` |', '| G |', 'command G is in src/ops.cpp'),
    ('a command only in the docs', 'docs/layer-commands.md', '| `G` |', '| `Y` |', 'command Y is in docs/layer-commands.md'),
    ('a field added in the code', 'src/ops.cpp', "case 'T': if (!need(5))", "case 'T': if (!need(6))", 'command T needs 5 fields'),
    ('the table of calls renamed', 'src/host.cpp', 'HostFn const fns[]', 'HostFn const calls[]', 'fns[] in src/host.cpp not found'),
]


def self_test():
    missed = 0
    for what, rel, old, new, expect in BREAKS:
        with tempfile.TemporaryDirectory() as tmp:
            for f in FILES:
                os.makedirs(os.path.dirname(os.path.join(tmp, f)), exist_ok=True)
                shutil.copy(os.path.join(ROOT, f), os.path.join(tmp, f))
            text = read(tmp, rel)
            if old not in text:
                print('docs_check self-test: nothing to break for "%s"' % what)
                missed += 1
                continue
            with open(os.path.join(tmp, rel), 'w', encoding='utf-8', newline='') as f:
                f.write(text.replace(old, new))
            bad = check(tmp)
            hit = [b for b in bad if expect in b]
            print('%s  %s: %s' % ('caught    ' if hit else 'NOT CAUGHT', what, (hit or bad or ['no difference'])[0]))
            missed += not hit
    return missed


def main():
    bad = check(ROOT)
    for b in bad:
        print('FAIL [docs] ' + b)
    if '--self-test' in sys.argv[1:] and self_test():
        return 1
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
