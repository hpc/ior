#!/bin/sh
set -eu

test_dir=$(CDPATH= cd "$(dirname "$0")" && pwd)
# Automake runs tests from the build tree's src/test directory.
MDTEST_BIN="${MDTEST_BIN:-$(CDPATH= cd .. && pwd)/mdtest}"
export MDTEST_BIN
export MPIEXEC="${MPIEXEC:-mpiexec}"
export PYTHON="${PYTHON:-python3}"
# A library caller can select a numeric locale before starting mdtest.
comma_locale=$(LC_ALL=C locale -a 2>/dev/null | awk 'tolower($0) ~ /^(de_de|fr_fr)(\.utf-?8)?$/ { print; exit }')
if [ -n "$comma_locale" ]; then
    driver="$(pwd)/testmdtestoutput"
    (
        work=$(mktemp -d "${TMPDIR:-/tmp}/mdtest-locale.XXXXXX")
        trap 'rm -rf "$work"' EXIT
        $MPIEXEC -n 1 "$driver" --comma-locale "$comma_locale" -a POSIX -d "$work" -F -n 7 -i 1 -P \
            --summaryFormat=JSON > "$work/summary.json"
        "$PYTHON" "$test_dir/../../testing/test-mdtest-summary.py" "$work/summary.json" 1 1 7
    )
else
    echo "Skipping decimal-comma case (no German or French locale installed)"
fi
exec bash "$test_dir/../../testing/mdtest-summary-tests.sh"
