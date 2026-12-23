#!/bin/sh
# Loads the Control Center's QML (native/qml) on Qt's QML runtime and drives it (check.qml), against a
# stand-in for the service's API (mock-api.js; Settings' pages are the service's own, printed by its
# settings-pages); then closes the cards in Recents with freed memory overwritten (freed.qml). Fails on a failed check
# or any QML error. Needs qmlscene, Qt's QtQuick, QtGraphicalEffects and QtMultimedia modules, Xvfb, Node and what
# builds the service (the preview container has them).
set -e
cd "$(dirname "$0")/../.."
out=$(mktemp)
make -s -C service
node tools/qml-check/mock-api.js 47999 & mock=$! # the service's API, answering saves slowly
trap 'kill $mock 2>/dev/null; rm -f "$out"' EXIT
check() { # <QML file> [<VARIABLE=value>...]
  file=$1
  shift
  status=0
  xvfb-run -a -s '-screen 0 1920x1080x24' env "$@" qmlscene -I tools/qml-check/stubs "tools/qml-check/$file" >"$out" 2>&1 || status=$?
  grep -v -E '^(QStandardPaths|libEGL warning|MESA|pci id)' "$out" || true
  if [ $status -ne 0 ] || grep -q -E 'qml-check: [0-9]+ failed|(Error|error|TypeError|ReferenceError|non-existent|Cannot assign|FINAL|is not a type|is not installed|Unable to assign)' "$out" \
     || ! grep -q 'qml-check: ok' "$out"; then
    echo "qml-check: $file FAILED" >&2
    exit 1
  fi
}
check check.qml
check freed.qml MALLOC_PERTURB_=165 GLIBC_TUNABLES=glibc.malloc.tcache_count=0 # (glibc's own switches)
