#!/bin/sh
# Builds and runs the standalone ordering tests for the Chromium glue.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -I"$here/../chromium" \
  "$here/renewal_deferral_test.cc" -o "$out/renewal_deferral_test"
"$out/renewal_deferral_test"
