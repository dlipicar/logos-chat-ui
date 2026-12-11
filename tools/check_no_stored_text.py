#!/usr/bin/env python3
"""Text a person wrote stays in memory [G1035; Fable C6].

Fails when:
- a QML or JS file under src/qml calls `console.`, or uses Settings, LocalStorage or
  openDatabaseSync;
- a C++ file directly under src writes a file: an ofstream or fstream, fopen or freopen with a
  write mode, a POSIX open for writing, or std::filesystem's create, copy or rename calls.

Comments are left out; strings are kept, so a file mode is seen. The log-directory listing in
chat_utils.cpp only reads, and passes.

    check_no_stored_text.py SRC_DIR    checks a source tree
    check_no_stored_text.py --self-test checks the rules against samples
"""

import re
import sys
from pathlib import Path

QML_RULES = [
    ("console call", re.compile(r"\bconsole\s*\.")),
    ("Settings", re.compile(r"\bSettings\b")),
    ("LocalStorage", re.compile(r"\bLocalStorage\b")),
    ("openDatabaseSync", re.compile(r"\bopenDatabaseSync\b")),
]

# [IMPL] fstream, freopen and POSIX open are file writes too.
CPP_RULES = [
    ("ofstream", re.compile(r"\bofstream\b")),
    ("fstream", re.compile(r"\bfstream\b")),
    ("fopen/freopen with a write mode",
     re.compile(r"\bf(?:re)?open\s*\([^;]*?\"[rwa]?b?[wa+][^\"]*\"")),
    ("open for writing", re.compile(r"\bO_(?:WRONLY|RDWR|CREAT|TRUNC|APPEND)\b")),
    ("filesystem create/copy/rename",
     re.compile(r"\b(?:filesystem|fs)\s*::\s*(?:create_\w+|copy\w*|rename)\b")),
]


def strip_comments(text):
    """Blanks `//` and `/* */` comments outside strings, keeping line numbers."""
    out = []
    i, n = 0, len(text)
    quote = None
    while i < n:
        c = text[i]
        if quote:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if c == quote or c == "\n" and quote != "`":
                quote = None
            i += 1
            continue
        if c in "\"'`":
            quote = c
            out.append(c)
            i += 1
            continue
        if text.startswith("//", i):
            end = text.find("\n", i)
            end = n if end < 0 else end
            out.append(" " * (end - i))
            i = end
            continue
        if text.startswith("/*", i):
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            out.append("".join(ch if ch == "\n" else " " for ch in text[i:end]))
            i = end
            continue
        out.append(c)
        i += 1
    return "".join(out)


def find(text, rules):
    code = strip_comments(text)
    hits = []
    for lineno, line in enumerate(code.splitlines(), 1):
        for name, rule in rules:
            if rule.search(line):
                hits.append((lineno, name))
    return hits


def check_tree(src):
    src = Path(src)
    failures = []
    qml_files = sorted(list((src / "qml").rglob("*.qml")) + list((src / "qml").rglob("*.js")))
    cpp_files = sorted(p for p in src.iterdir() if p.suffix in (".cpp", ".hpp", ".h", ".cc"))
    if not qml_files or not cpp_files:
        print(f"FAILED: no sources under {src}")
        return 1
    for files, rules in ((qml_files, QML_RULES), (cpp_files, CPP_RULES)):
        for path in files:
            for lineno, name in find(path.read_text(encoding="utf-8"), rules):
                failures.append(f"{path.relative_to(src)}:{lineno}: {name}")
    for f in failures:
        print(f"FAIL {f}")
    print(f"checked {len(qml_files)} QML/JS and {len(cpp_files)} C++ files")
    if failures:
        print("FAILED chat-ui-no-stored-text-check")
        return 1
    print("PASSED chat-ui-no-stored-text-check")
    return 0


SELF_TEST = [
    (QML_RULES, 'console.log("x")', True),
    (QML_RULES, "  console .warn(x)", True),
    (QML_RULES, "Settings { id: s }", True),
    (QML_RULES, "import QtCore\nSettings {}", True),
    (QML_RULES, "var db = LocalStorage.openDatabaseSync(a, b, c, d)", True),
    (QML_RULES, "// console.log(x) and Settings", False),
    (QML_RULES, "/* LocalStorage\n openDatabaseSync */ Item {}", False),
    (QML_RULES, 'text: "https://example.invalid/" // Settings', False),
    (QML_RULES, "property bool consoleShown", False),
    (CPP_RULES, "std::ofstream f(path);", True),
    (CPP_RULES, "std::fstream f(path, std::ios::out);", True),
    (CPP_RULES, 'FILE* f = fopen(path.c_str(), "wb");', True),
    (CPP_RULES, 'FILE* f = std::fopen(p, "a");', True),
    (CPP_RULES, 'FILE* f = fopen(p, "r+");', True),
    (CPP_RULES, 'freopen(p, "w", stdout);', True),
    (CPP_RULES, "int fd = open(p, O_WRONLY | O_CREAT, 0600);", True),
    (CPP_RULES, "std::filesystem::create_directories(dir);", True),
    (CPP_RULES, "fs::copy_file(a, b);", True),
    (CPP_RULES, "std::filesystem::rename(a, b);", True),
    (CPP_RULES, 'FILE* f = fopen(p, "rb");', False),
    (CPP_RULES, "std::ifstream in(path);", False),
    (CPP_RULES, "for (const auto& e : fs::directory_iterator(dir, ec)) {}", False),
    (CPP_RULES, "// std::ofstream out(path);", False),
    (CPP_RULES, 'log("ofstream"); // fine', True),
]


def self_test():
    bad = 0
    for rules, sample, expect in SELF_TEST:
        got = bool(find(sample, rules))
        if got != expect:
            bad += 1
            print(f"SELF-TEST FAIL: {sample!r} hit={got}, expected {expect}")
    print(f"self-test: {len(SELF_TEST) - bad}/{len(SELF_TEST)} samples as expected")
    return 1 if bad else 0


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        sys.exit(self_test())
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(check_tree(sys.argv[1]))
