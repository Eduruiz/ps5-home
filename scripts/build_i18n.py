#!/usr/bin/env python3
"""Joins web/i18n/*.json into one script for the page (window.I18N) and
checks every translation against en.json: no unknown keys, the same
{placeholders}. Missing keys are allowed (the page falls back to English)."""
import json
import pathlib
import re
import sys

src_dir, out = pathlib.Path(sys.argv[1]), sys.argv[2]
langs = {p.stem: json.loads(p.read_text(encoding="utf-8")) for p in sorted(src_dir.glob("*.json"))}
english = langs.get("en")
if english is None:
    sys.exit("i18n: en.json is missing")

placeholders = lambda text: sorted(re.findall(r"\{(\w+)\}", text))
errors = []
for code, strings in langs.items():
    if not re.fullmatch(r"[a-z]{2,3}(-[A-Z][A-Za-z]{1,3})?", code):
        errors.append(f"{code}.json: name it by language code, like pt-BR.json")
    for key, text in strings.items():
        if key not in english:
            errors.append(f"{code}.json: unknown key {key!r}")
        elif not isinstance(text, str):
            errors.append(f"{code}.json: {key!r} is not a string")
        elif placeholders(text) != placeholders(english[key]):
            errors.append(f"{code}.json: {key!r} needs {placeholders(english[key])}")
    missing = [k for k in english if k not in strings]
    if missing:
        print(f"i18n: {code}.json lacks {len(missing)} strings (English is used): {', '.join(missing)}")
if errors:
    sys.exit("i18n:\n  " + "\n  ".join(errors))

with open(out, "w", encoding="utf-8") as f:
    f.write("window.I18N = " + json.dumps(langs, ensure_ascii=False, separators=(",", ":")) + ";\n")
