#!/bin/bash
#
# build.sh - builds the whole site into site/build/site/ (English at /, Russian at /ru/).
#
#   bash site/build.sh            needs: python3 with the packages in site/requirements.txt
#
# --strict in gen.py: the build fails if any symbol has no explanation in
# either language or if a [[link]] in a text points to nothing.

set -euo pipefail
cd "$(dirname "$0")"

python3 gen.py --strict
cd build
export NO_MKDOCS_2_WARNING=1
python3 -m mkdocs build --strict -q -f mkdocs.en.yml    # English first: it cleans site/
python3 -m mkdocs build --strict -q -f mkdocs.ru.yml    # then site/ru/
touch site/.nojekyll                                   # GitHub Pages: serve files as they are
echo "site ready: site/build/site/"
