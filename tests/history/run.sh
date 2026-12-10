#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
cd "$(dirname "$0")/../.."
mkdir -p .local/history-tests
${CXX:-clang++} -std=c++20 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-omit-frame-pointer -I. native/history/store.cc tests/history/storage_test.cc -lsqlite3 -o .local/history-tests/storage_test
.local/history-tests/storage_test

${CXX:-clang++} -std=c++20 -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-omit-frame-pointer -I. native/history/store.cc tests/history/storage_regression_test.cc -lsqlite3 -o .local/history-tests/storage_regression_test
.local/history-tests/storage_regression_test
