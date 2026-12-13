#!/usr/bin/env bash
set -euo pipefail

examples_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
project_dir=$(cd "$examples_dir/.." && pwd)
binary="$project_dir/bin/db_cli"

if [[ ! -x "$binary" ]]; then
    (cd "$project_dir" && ./c.sh)
fi

run_case() {
    local scenario=$1
    if [[ $(basename "$scenario") == 08_benchmark_large.sql ]]; then
        if [[ ! -f "$project_dir/benchmark_db/big_rows.meta" ]]; then
            echo "Сначала создай большую базу: ./c.sh large" >&2
            return 1
        fi
        (cd "$project_dir" && "$binary" --data-dir benchmark_db < "$scenario")
        return
    fi
    local work_dir
    work_dir=$(mktemp -d)
    echo "=== $(basename "$scenario") ==="
    if [[ -d "$scenario" ]]; then
        local sql_file
        for sql_file in "$scenario"/*.sql; do
            echo "--- $(basename "$sql_file") ---"
            (cd "$work_dir" && "$binary" < "$sql_file")
        done
    else
        (cd "$work_dir" && "$binary" < "$scenario")
    fi
    if [[ ${KEEP_EXAMPLES:-0} == 1 ]]; then
        echo "Файлы базы сохранены в: $work_dir/database"
    else
        rm -rf -- "$work_dir"
    fi
}

if [[ ${1:-all} == all ]]; then
    for scenario in \
        "$examples_dir"/02_indexes.sql \
        "$examples_dir"/03_update_delete.sql \
        "$examples_dir"/04_join.sql \
        "$examples_dir"/05_persistence \
        "$examples_dir"/06_expected_errors.sql \
        "$examples_dir"/07_drop_table.sql \
        "$examples_dir"/09_outer_join_view_procedure.sql \
        "$examples_dir"/10_null_not_null.sql \
        "$examples_dir"/11_foreign_keys_er.sql; do
        run_case "$scenario"
    done
else
    scenario="$examples_dir/$1"
    if [[ ! -f "$scenario" && ! -d "$scenario" ]]; then
        echo "Сценарий не найден: $1" >&2
        exit 1
    fi
    run_case "$scenario"
fi
