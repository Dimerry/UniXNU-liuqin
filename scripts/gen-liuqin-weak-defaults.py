#!/usr/bin/env python3
"""Generate hidden weak defaults for diagnostic weak_import declarations.

The liuqin build omits optional sheng diagnostic providers (Wi-Fi, video,
keyboard, fingerprint, panel power, SM8550 DPU backend). BootLog.c and
BootDiagExport.c reference their counters and accessors as weak_import;
the static kernel link still needs definitions. This mirrors
build-sheng-source-storage.py weak_defaults() for BootLog.c, with added
support for comma-separated declarations and for BootDiagExport.c.
"""
import re
import sys
from pathlib import Path


def split_top(text):
    parts, start, depth = [], 0, 0
    for index, char in enumerate(text):
        if char in '([{':
            depth += 1
        elif char in ')]}':
            depth -= 1
        elif char == ',' and depth == 0:
            parts.append(text[start:index])
            start = index + 1
    parts.append(text[start:])
    return [part.strip() for part in parts if part.strip()]


def parse_declarator(part, base_type=None):
    """Return (kind, text, name, ret). kind: 'func', 'var' or 'funcptr'."""
    p = part.strip()
    pointer = re.match(r'^(.*?)(\(\s*\*\s*([A-Za-z_]\w*)\s*\)(?:\s*\[[^\]]*\])*(?:\s*\([^)]*\))?)$', p, re.S)
    if pointer and '(*' in p:
        prefix = pointer.group(1).strip()
        if base_type is not None and not prefix:
            prefix = base_type
        elif base_type is not None:
            prefix = base_type + ' ' + prefix if not prefix.startswith('*') else base_type + ' ' + prefix
        decl = f'{prefix} {pointer.group(2)}'.strip()
        return 'funcptr', decl, pointer.group(3), None
    function = re.match(r'^(.*?[\s*])([A-Za-z_]\w*)\s*\((.*)\)$', p, re.S)
    if function and not p.startswith('*'):
        ret = function.group(1).strip()
        return 'func', p, function.group(2), ret
    if base_type is None:
        variable = re.match(r'^(.*?[\s*])([A-Za-z_]\w*)((?:\s*\[[^\]]*\])*)$', p, re.S)
        if not variable:
            raise SystemExit(f'cannot parse weak declaration: {p!r}')
        base = variable.group(1).strip()
        decl = f'{base} {variable.group(2)}{variable.group(3)}'
        return 'var', decl, variable.group(2), base
    # A later comma declarator shares the leading type; it may add pointer stars.
    if p.startswith('*'):
        stars = len(p) - len(p.lstrip('*'))
        rest = p[stars:].strip()
        decl = f'{base_type} {"*" * stars}{rest}'
        name = re.match(r'[A-Za-z_]\w*', rest).group(0)
        return 'var', decl, name, base_type
    decl = f'{base_type} {p}'
    name = re.match(r'[A-Za-z_]\w*', p).group(0)
    return 'var', decl, name, base_type


def weak_defaults(source):
    raw = source.read_text()
    text = re.sub(r'/\*.*?\*/', '', raw, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    includes = [line.replace('#include "', f'#include "{source.parent}/')
                for line in raw.splitlines() if line.startswith('#include')]
    # Type and enum declarations referenced by the weak_import declarations, in
    # their original order (a struct may embed an earlier declared struct).
    types = [(m.start(), m.group(0)) for m in re.finditer(
        r'^(?:struct \w+ \{[^;{}]*(?:;[^;{}]*)*\}|enum\s+\w*\s*\{[^}]*\}\s*\w*\s*);', raw, re.M)]
    definitions = []
    for match in re.finditer(r'(?m)^extern\b', text):
        start = match.start()
        end, depth = match.end(), 0
        while end < len(text):
            char = text[end]
            if char in '([{':
                depth += 1
            elif char in ')]}':
                depth -= 1
            elif char == ';' and depth == 0:
                break
            end += 1
        if end >= len(text):
            continue
        statement = text[match.end():end]
        if 'weak_import' not in statement:
            continue
        statement = re.sub(r'\s*__attribute__\s*\(\(\s*weak_import\s*\)\)', '', statement).strip()
        parts = split_top(statement)
        base_type = None
        for index, part in enumerate(parts):
            kind, decl, name, ret = parse_declarator(part, base_type if index else None)
            if index == 0:
                base_type = ret
            if kind == 'func':
                ret_text = ret.replace(' ', '')
                body = ('' if ret_text == 'void' else 'return -1;' if ret_text == 'int' else
                        'return "";' if ret_text in ('constchar*', 'char*') else 'return 0;')
                definitions.append((name, f'__attribute__((weak, visibility("hidden"))) {decl} {{{body}}}'))
            else:
                definitions.append((name, f'__attribute__((weak, visibility("hidden"))) {decl} = {{0}};'))
    return includes, definitions, types


def header_weak_defaults(source):
    """Parse weak-import declarations from a shared header (e.g. SHENG_PM_WEAK)."""
    raw = source.read_text().replace('SHENG_PM_WEAK', '__attribute__((weak_import))')
    text = re.sub(r'/\*.*?\*/', '', raw, flags=re.S)
    text = re.sub(r'//[^\n]*', '', text)
    definitions = []
    for match in re.finditer(r'(?m)^[ \t]*(?!\#)[^;\n{}]+?;', text):
        statement = match.group(0).strip().rstrip(';').strip()
        if 'weak_import' not in statement:
            continue
        if statement.startswith('extern '):
            statement = statement[len('extern '):]
        statement = re.sub(r'\s*__attribute__\s*\(\(\s*weak_import\s*\)\)', '', statement).strip()
        if not statement:
            continue
        parts = split_top(statement)
        base_type = None
        for index, part in enumerate(parts):
            kind, decl, name, ret = parse_declarator(part, base_type if index else None)
            if index == 0:
                base_type = ret
            if kind == 'func':
                ret_text = ret.replace(' ', '')
                body = ('' if ret_text == 'void' else 'return -1;' if ret_text == 'int' else
                        'return "";' if ret_text in ('constchar*', 'char*') else 'return 0;')
                definitions.append((name, f'__attribute__((weak, visibility("hidden"))) {decl} {{{body}}}'))
            else:
                definitions.append((name, f'__attribute__((weak, visibility("hidden"))) {decl} = {{0}};'))
    return [], definitions, []


def main():
    if len(sys.argv) < 3:
        raise SystemExit(f'usage: {Path(sys.argv[0]).name} OUTPUT SOURCE...')
    output = Path(sys.argv[1])
    includes, definitions = [], []
    seen = set()
    for path in map(Path, sys.argv[2:]):
        if path.suffix == '.h':
            src_includes, src_defs, src_types = header_weak_defaults(path)
        else:
            src_includes, src_defs, src_types = weak_defaults(path)
        for line in src_includes:
            if line not in includes:
                includes.append(line)
        for _, definition in src_types:
            if definition not in definitions:
                definitions.append(definition)
        for name, definition in src_defs:
            if name not in seen:
                seen.add(name)
                definitions.append(definition)
    lines = includes + ['#pragma clang diagnostic ignored "-Wc23-extensions"',
                        '#pragma clang diagnostic ignored "-Wunused-parameter"']
    lines += definitions
    output.write_text('\n'.join(lines) + '\n')
    print(f'liuqin weak defaults: {len(definitions)} symbols from {len(sys.argv) - 2} sources')


if __name__ == '__main__':
    main()
