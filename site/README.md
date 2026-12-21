# Code-explained website

A bilingual (English / Russian) site that explains every file, function, macro, type and
global variable of T12 JobRunner, each next to its own code, plus diagrams of how the parts
connect. Published by `.github/workflows/pages.yml` to
https://islamgeniy.github.io/T12_JobRunner/ (English) and `/ru/` (Russian).

## How it works

- `config.yml` — the pinned commit (`pin`), programs, members and modules.
- `gen.py` — reads each source file from the pinned commit (`git show <pin>:<path>`), cuts it
  into symbols, builds the call graph and writes Markdown pages plus one MkDocs config per
  language into `build/`.
- `content/<lang>/code/<file>.yml` — the explanation of each symbol, keyed by symbol name.
  `_file` is the text at the top of the file's section.
- `content/<lang>/modules.yml`, `members.yml`, `pages/` — module intros, member pages and
  the hand-written pages (overview, lifecycle, threads, scenarios, protocol, glossary).
- In any text, `[[name]]`, `[[file:name]]` or `[[ref|label]]` links to a symbol's card.

## Build locally

```bash
python3 -m venv .venv && . .venv/bin/activate
pip install -r site/requirements.txt
bash site/build.sh                     # output: site/build/site/
python3 -m http.server -d site/build/site 8000
```

`gen.py --strict` (used by `build.sh`) fails if a symbol has no text in either language or a
`[[link]]` points to nothing. Run `python3 site/gen.py` without `--strict` to get the list.

## Changing the explained code

Set `pin` in `config.yml` to the new commit and rebuild. New symbols are reported as missing
texts; symbols that disappeared are reported as unused keys.
