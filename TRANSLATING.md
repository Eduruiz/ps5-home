# Translating PS5 Home

The page's text lives in `web/i18n/`, one JSON file per language, named by
its language code (`pt-BR.json`, `es.json`, `fr.json`, `ja.json`…).

1. Copy `web/i18n/en.json` to `web/i18n/<code>.json`.
2. Translate the values; keep the keys, and keep each `{placeholder}` as it
   is (it is replaced by a number or an address).
3. Set `_language` to the language's own name ("Español", "Français").
4. Run `python3 scripts/build_i18n.py web/i18n /tmp/i18n.js`: it says what is
   wrong (an unknown key, a missing placeholder) and which strings are
   missing. A missing string shows in English, so a partial translation can
   still be sent.
5. Open a pull request.

The page picks the language of the browser it is opened in (phone, PC or
the PS5 itself), a language of another region when there is no exact match
(`pt-PT` gets `pt-BR`), and English otherwise.
