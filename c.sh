#!/bin/bash
set -e
mkdir -p bin
g++ -std=c++20 -O2 -Wall -Wextra -I. cli/main.cpp -o bin/db_cli
if [[ ${1:-} == run ]]; then ./bin/db_cli; fi
if [[ ${1:-} == test ]]; then python3 tests/integration.py && python3 tests/gui_protocol.py; fi
if [[ ${1:-} == gui ]]; then python3 gui/workbench.py "${@:2}"; fi
if [[ ${1:-} == large ]]; then
    g++ -std=c++20 -O2 -Wall -Wextra -I. tools/generate_large.cpp -o bin/generate_large
    ./bin/generate_large "${2:-benchmark_db}" "${3:-210000}"
fi
