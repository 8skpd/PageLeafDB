-- Запуск: ./bin/db_cli --data-dir benchmark_db < examples/08_benchmark_large.sql
-- Как создана база: из корня проекта один раз запустить ./c.sh large.
-- Точный поиск по дисковому B+ индексу.
BENCHMARK SELECT id FROM big_rows WHERE id = 209999;
-- Тот же ключ в колонке без индекса: последовательный просмотр всей таблицы.
BENCHMARK SELECT id FROM big_rows WHERE probe = 209999;
-- Диапазон по индексу.
BENCHMARK SELECT id FROM big_rows WHERE id BETWEEN 209990 AND 209999;
EXIT;
