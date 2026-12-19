#!/usr/bin/env python3
"""QuasarOS translation check.

Lists every English UI text in src/ that has no entry in src/i18n_table.inc (Russian, Chinese,
Hindi, Arabic). English texts are found in
  - T(L"de", L"en"), TF(L"de", L"en", ...), TF2(L"de", L"en", ...) calls (also across lines),
  - sc(L"de", L"en", ...) rows of the keyboard page in settings.cpp and fail(L"de", L"en") in main.cpp,
  - tables of {L"de", L"en", ...} pairs that follow a "// i18n-table" comment.
Table entries are keyed by the English text; a key "de:<German text>" overrides one call site
whose English text has two meanings.
It also warns about table entries with an empty text or other printf placeholders (%s, %d, %%)
than the English text, duplicate table entries, and code that still switches on g.german.

Usage:
  python tools/i18n-check.py            # report, exit code 1 if anything is missing
  python tools/i18n-check.py --stubs    # also print table lines to fill in for the missing texts
  python tools/i18n-check.py --unused   # also list table entries no code uses any more
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "src")
TABLE = os.path.join(SRC, "i18n_table.inc")

LIT = r'L"((?:[^"\\\n]|\\.)*)"'
CALL_RE = re.compile(r'(?<![A-Za-z0-9_])(?:T|TF|TF2|sc|fail)\s*\(\s*' + LIT + r'\s*,\s*' + LIT)
PAIR_RE = re.compile(r'\{\s*' + LIT + r'\s*,\s*' + LIT)
ENTRY_RE = re.compile(r'\{\s*' + r'\s*,\s*'.join([LIT] * 5) + r'\s*\}')
GERMAN_RE = re.compile(r'\bg\.german\b')
FMT_RE = re.compile(r'%[-+ #0-9.]*[a-zA-Z%]')   # printf placeholders (%s, %d, %%) must stay in order


def unescape(s):
    """Decodes the C++ escapes used in wide string literals."""
    out, i = [], 0
    while i < len(s):
        c = s[i]
        if c != '\\' or i + 1 >= len(s):
            out.append(c)
            i += 1
            continue
        n = s[i + 1]
        if n == 'u':
            out.append(chr(int(s[i + 2:i + 6], 16)))
            i += 6
        elif n == 'U':
            out.append(chr(int(s[i + 2:i + 10], 16)))
            i += 10
        elif n == 'x':
            j = i + 2
            while j < len(s) and s[j] in '0123456789abcdefABCDEF':
                j += 1
            out.append(chr(int(s[i + 2:j], 16)))
            i = j
        else:
            out.append({'n': '\n', 't': '\t', 'r': '\r', '0': '\0'}.get(n, n))
            i += 2
    return ''.join(out)


def line_of(text, pos):
    return text.count('\n', 0, pos) + 1


def strip_comments(text):
    """Blanks // and /* */ comments (keeps string literals and line numbers)."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith('//', i):
            j = text.find('\n', i)
            j = n if j < 0 else j
            # keep the i18n-table marker visible
            out.append(text[i:j] if 'i18n-table' in text[i:j] else ' ' * (j - i))
            i = j
        elif text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append(''.join('\n' if ch == '\n' else ' ' for ch in text[i:j]))
            i = j
        elif text[i] == '"':
            j = i + 1
            while j < n and text[j] != '"' and text[j] != '\n':
                j += 2 if text[j] == '\\' else 1
            out.append(text[i:j + 1])
            i = j + 1
        else:
            out.append(text[i])
            i += 1
    return ''.join(out)


def source_texts():
    """Returns {english: [(file, line), ...]}, the set of German texts and the g.german uses."""
    found, german, de_texts = {}, [], set()
    for dirpath, _, files in os.walk(SRC):
        for name in sorted(files):
            if not name.endswith(('.cpp', '.h')):
                continue
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, ROOT).replace('\\', '/')
            with open(path, encoding='utf-8') as f:
                text = strip_comments(f.read())
            for m in CALL_RE.finditer(text):
                found.setdefault(unescape(m.group(2)), []).append((rel, line_of(text, m.start())))
                de_texts.add(unescape(m.group(1)))
            for m in re.finditer(r'//[^\n]*i18n-table', text):
                end = text.find('};', m.end())
                block = text[m.end():end if end >= 0 else len(text)]
                for p in PAIR_RE.finditer(block):
                    found.setdefault(unescape(p.group(2)), []).append((rel, line_of(text, m.end() + p.start())))
                    de_texts.add(unescape(p.group(1)))
            if name not in ('common.h', 'i18n.cpp'):
                for m in GERMAN_RE.finditer(text):
                    german.append((rel, line_of(text, m.start())))
    return found, de_texts, german


def table_entries():
    with open(TABLE, encoding='utf-8') as f:
        text = strip_comments(f.read())
    entries = []
    for m in ENTRY_RE.finditer(text):
        entries.append((line_of(text, m.start()), [unescape(g) for g in m.groups()]))
    return entries


def esc(s):
    return s.replace('\\', '\\\\').replace('"', '\\"').replace('\n', '\\n')


def main():
    try:
        sys.stdout.reconfigure(encoding='utf-8')   # Windows consoles default to a code page
    except AttributeError:
        pass
    stubs = '--stubs' in sys.argv
    unused = '--unused' in sys.argv
    found, de_texts, german = source_texts()
    entries = table_entries()
    table, problems = {}, []
    langs = ['ru', 'zh', 'hi', 'ar']
    for line, (en, *tr) in entries:
        if en in table:
            problems.append(f'i18n_table.inc:{line}: duplicate entry "{en}"')
        table[en] = tr
        for lang, t in zip(langs, tr):
            if not t:
                problems.append(f'i18n_table.inc:{line}: "{en}" has no {lang} text')
            elif FMT_RE.findall(t) != FMT_RE.findall(en):
                problems.append(f'i18n_table.inc:{line}: "{en}" {lang} text has the placeholders {FMT_RE.findall(t)}, English {FMT_RE.findall(en)}')

    missing = sorted(en for en in found if en not in table and en.strip())
    print(f'{len(found)} English texts in src/, {len(table)} table entries, {len(missing)} missing')
    for en in missing:
        where = ', '.join(f'{f}:{l}' for f, l in found[en][:3])
        print(f'  missing: "{esc(en)}"  ({where})')
    for p in problems:
        print('  ' + p)
    for f, l in german:
        print(f'  warning: {f}:{l}: uses g.german (only German/English) - use T(de, en) instead')
    if unused:
        for en in sorted(set(table) - set(found)):
            if en.startswith('de:') and en[3:] in de_texts:
                continue
            print(f'  unused: "{esc(en)}"')
    if stubs and missing:
        print('\n// English | Russian | Chinese (Simplified) | Hindi | Arabic')
        for en in missing:
            e = esc(en)
            print(f'{{L"{e}", L"", L"", L"", L""}},')
    return 1 if missing or problems else 0


if __name__ == '__main__':
    sys.exit(main())
