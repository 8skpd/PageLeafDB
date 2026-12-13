#!/usr/bin/env python3
"""Проверка сохранения, разбиения B+ дерева, диапазонов и удалённых записей."""
import pathlib
import re
import struct
import subprocess
import tempfile

exe = pathlib.Path(__file__).resolve().parents[1] / 'bin' / 'db_cli'

def run(directory, sql):
    result = subprocess.run([str(exe)], input=sql, text=True,
                            cwd=directory, capture_output=True, timeout=60, check=True)
    assert 'Ошибка:' not in result.stdout, result.stdout
    return result.stdout

with tempfile.TemporaryDirectory() as directory:
    first = run(directory, '''
CREATE TABLE users (id INT PRIMARY KEY, name STRING, age INT);
GENERATE 250 ROWS FOR users WITH id SORTED ASC;
CREATE INDEX idx_age ON users(age) USING BTREE;
SELECT * FROM users WHERE id = 149;
SELECT * FROM users WHERE age BETWEEN 145 AND 152;
DELETE FROM users WHERE id = 149;
INSERT INTO users VALUES (149, 'again', 149);
SELECT * FROM users WHERE id = 149;
EXIT
''')
    assert 'строк: 8, метод поиска: BTREE' in first
    assert 'id=149 | name=again | age=149' in first
    second = run(directory, '''
SELECT * FROM users WHERE id = 249;
SELECT * FROM users WHERE id = 149;
SELECT * FROM users WHERE age BETWEEN 145 AND 152;
SHOW TABLES;
EXIT
''')
    assert 'id=249 | name=row249 | age=249' in second
    assert 'id=149 | name=again | age=149' in second
    assert 'строк: 8, метод поиска: BTREE' in second
    assert '| users | 250' in second
    unsupported = subprocess.run([str(exe)], input='CREATE INDEX bad ON users(age) USING HASH;\nEXIT\n', text=True, cwd=directory, capture_output=True, timeout=60, check=True)
    assert unsupported.stdout.count('Ошибка:') == 1, unsupported.stdout
print('integration: OK')

with tempfile.TemporaryDirectory() as directory:
    output = run(directory, """
CREATE TABLE people (id INT PRIMARY KEY, name STRING);
CREATE TABLE orders (id INT PRIMARY KEY, person_id INT, amount INT);
CREATE INDEX idx_person ON orders(person_id) USING BTREE;
INSERT INTO people VALUES (1, 'Ann');
INSERT INTO people VALUES (2, 'Bob');
INSERT INTO orders VALUES (10, 1, 100);
INSERT INTO orders VALUES (11, 1, 200);
INSERT INTO orders VALUES (12, 2, 300);
UPDATE people SET id = 3, name = 'Alexandra' WHERE id = 1;
UPDATE orders SET person_id = 3, amount = 250 WHERE id = 11;
SELECT people.name, orders.amount FROM people JOIN orders ON people.id = orders.person_id WHERE orders.amount >= 200;
SELECT * FROM people WHERE id = 1;
SELECT * FROM people WHERE id = 3;
EXIT;
""")
    assert 'people.name=Alexandra | orders.amount=250' in output
    assert 'people.name=Bob | orders.amount=300' in output
    assert 'строк: 2, метод поиска: INDEX NESTED LOOP' in output
    assert 'строк: 0, метод поиска: BTREE' in output
    assert 'id=3 | name=Alexandra' in output
    qualified = run(directory, 'SELECT people.name FROM people WHERE people.id = 3;\nEXIT;\n')
    assert 'name=Alexandra' in qualified
    rejected = subprocess.run([str(exe)], input='UPDATE people SET id = 4;\nSELECT * FROM people;\nEXIT;\n', text=True, cwd=directory, capture_output=True, timeout=60, check=True)
    assert rejected.stdout.count('Ошибка:') == 1, rejected.stdout
    assert 'id=3 | name=Alexandra' in rejected.stdout
    assert 'id=2 | name=Bob' in rejected.stdout
    reopened = run(directory, """
SELECT people.name FROM people INNER JOIN orders ON orders.person_id = people.id WHERE orders.amount = 250;
DROP TABLE orders;
SHOW TABLES;
EXIT;
""")
    assert 'people.name=Alexandra' in reopened
    assert 'таблица удалена' in reopened
    assert '| people | 2' in reopened
    assert not (pathlib.Path(directory) / 'database' / 'orders.pages').exists()
    assert not (pathlib.Path(directory) / 'database' / 'orders.meta').exists()
    after_drop = run(directory, 'SHOW TABLES;\nEXIT;\n')
    assert 'orders' not in after_drop
    unsupported = subprocess.run([str(exe)], input="SAVE people TO 'x';\nLOAD people FROM 'x';\nEXIT;\n", text=True, cwd=directory, capture_output=True, timeout=60, check=True)
    assert unsupported.stdout.count('Ошибка:') == 2, unsupported.stdout
print('update/join/drop: OK')

with tempfile.TemporaryDirectory() as directory:
    output = run(directory, """
CREATE TABLE a (id INT PRIMARY KEY, value STRING);
CREATE TABLE b (id INT PRIMARY KEY, a_id INT);
INSERT INTO a VALUES (1, 'one');
INSERT INTO b VALUES (5, 1);
SELECT a.value, b.id FROM a JOIN b ON a.id = b.a_id;
EXIT;
""")
    assert 'a.value=one | b.id=5' in output
    assert 'метод поиска: NESTED LOOP' in output
print('join without index: OK')

with tempfile.TemporaryDirectory() as directory:
    output = run(directory, """
CREATE TABLE timings (id INT PRIMARY KEY, value INT);
INSERT INTO timings VALUES (1, 10);
BENCHMARK SELECT id FROM timings WHERE id = 1;
BENCHMARK UPDATE timings SET value = 20 WHERE id = 1;
SELECT * FROM timings WHERE id = 1;
EXIT;
""")
    assert 'строк: 1, метод поиска: BTREE, время выполнения:' in output
    assert 'обновлено строк: 1, время выполнения:' in output
    assert 'id=1 | value=20' in output
print('benchmark: OK')

with tempfile.TemporaryDirectory() as directory:
    output = run(directory, """
CREATE TABLE left_t (id INT PRIMARY KEY, label STRING);
CREATE TABLE right_t (id INT PRIMARY KEY, left_id INT);
INSERT INTO left_t VALUES (1, 'one');
INSERT INTO left_t VALUES (2, 'two');
INSERT INTO right_t VALUES (10, 1);
INSERT INTO right_t VALUES (11, 3);
SELECT * FROM left_t LEFT JOIN right_t ON left_t.id = right_t.left_id;
SELECT * FROM left_t RIGHT JOIN right_t ON left_t.id = right_t.left_id;
SELECT * FROM left_t FULL OUTER JOIN right_t ON left_t.id = right_t.left_id;
CREATE VIEW selected AS SELECT id, label FROM left_t WHERE id = 2;
CREATE PROCEDURE add_one AS INSERT INTO left_t VALUES (3, 'three');
CREATE PROCEDURE list_left AS SELECT * FROM left_t;
EXIT;
""")
    assert 'left_t.id=2 | left_t.label=two | right_t.id=NULL | right_t.left_id=NULL' in output
    assert 'left_t.id=NULL | left_t.label=NULL | right_t.id=11 | right_t.left_id=3' in output
    assert 'строк: 3, метод поиска: NESTED LOOP' in output
    reopened = run(directory, """
SELECT * FROM selected;
CALL add_one;
CALL list_left;
SELECT * FROM left_t WHERE id = 3;
DROP VIEW selected;
DROP PROCEDURE add_one;
DROP PROCEDURE list_left;
EXIT;
""")
    assert 'id=2 | label=two' in reopened
    assert 'id=3 | label=three' in reopened
    assert 'представление удалено' in reopened
    assert 'процедура удалена' in reopened
print('outer joins/views/procedures: OK')

with tempfile.TemporaryDirectory() as directory:
    output = run(directory, """
CREATE TABLE nullable (id INT PRIMARY KEY, n INT, text STRING NOT NULL, score DOUBLE);
CREATE UNIQUE INDEX uniq_n ON nullable(n);
INSERT INTO nullable VALUES (1, NULL, 'first', NULL);
INSERT INTO nullable VALUES (2, NULL, 'second', 1.5);
INSERT INTO nullable VALUES (3, 7, 'third', NULL);
SELECT * FROM nullable WHERE n IS NULL;
SELECT * FROM nullable WHERE score IS NOT NULL;
UPDATE nullable SET n = NULL, score = 2.5 WHERE id = 3;
SELECT * FROM nullable WHERE n IS NULL;
EXIT;
""")
    assert 'id=1 | n=NULL | text=first | score=NULL' in output
    assert 'строк: 2, метод поиска: LINEAR' in output
    assert 'строк: 3, метод поиска: LINEAR' in output
    reopened = run(directory, """
SELECT * FROM nullable WHERE n IS NULL;
SELECT * FROM nullable WHERE score IS NULL;
DESCRIBE nullable;
EXIT;
""")
    assert 'строк: 3, метод поиска: LINEAR' in reopened
    assert 'id=1 | n=NULL | text=first | score=NULL' in reopened
    assert re.search(r'\| text\s+\| STRING \| no\s+\| yes\s+\|', reopened)
    rejected = subprocess.run([str(exe)], input="INSERT INTO nullable VALUES (4, NULL, NULL, 1.0);\nINSERT INTO nullable VALUES (NULL, 4, 'x', 1.0);\nEXIT;\n", text=True, cwd=directory, capture_output=True, timeout=60, check=True)
    assert rejected.stdout.count('Ошибка:') == 2, rejected.stdout
print('null/not null: OK')

# Имитируем таблицу формата PAGEDB2: старая запись не содержит карты NULL.
with tempfile.TemporaryDirectory() as directory:
    run(directory, "CREATE TABLE legacy (id INT, name STRING);\nINSERT INTO legacy VALUES (1, 'old');\nEXIT;\n")
    data = pathlib.Path(directory) / 'database'
    pages_path = data / 'legacy.pages'
    page = bytearray(pages_path.read_bytes())
    offset, stored_len = struct.unpack_from('<HH', page, 10)
    struct.pack_into('<HH', page, 10, offset + 1, (stored_len & 0x7fff) - 1)
    pages_path.write_bytes(page)
    meta_path = data / 'legacy.meta'
    lines = meta_path.read_text().splitlines()
    lines[0] = lines[0].replace('PAGEDB4', 'PAGEDB2', 1)
    lines[2] = ' '.join(lines[2].split()[:3])
    lines[3] = ' '.join(lines[3].split()[:3])
    meta_path.write_text('\n'.join(lines) + '\n')
    output = run(directory, "SELECT * FROM legacy;\nINSERT INTO legacy VALUES (2, NULL);\nEXIT;\n")
    assert 'id=1 | name=old' in output
    output = run(directory, "SELECT * FROM legacy;\nEXIT;\n")
    assert 'id=1 | name=old' in output and 'id=2 | name=NULL' in output
print('old/new row format: OK')

with tempfile.TemporaryDirectory() as directory:
    output = run(directory, """
CREATE TABLE a (id INT PRIMARY KEY, ref INT);
CREATE TABLE b (id INT PRIMARY KEY, ref INT);
CREATE INDEX b_ref ON b(ref);
INSERT INTO a VALUES (1, NULL);
INSERT INTO a VALUES (2, 5);
INSERT INTO b VALUES (10, NULL);
INSERT INTO b VALUES (11, 5);
SELECT * FROM a FULL JOIN b ON a.ref = b.ref;
SELECT * FROM a WHERE ref IS NULL;
EXIT;
""")
    assert 'a.id=1 | a.ref=NULL | b.id=NULL | b.ref=NULL' in output
    assert 'a.id=NULL | a.ref=NULL | b.id=10 | b.ref=NULL' in output
    assert 'a.id=2 | a.ref=5 | b.id=11 | b.ref=5' in output
    assert 'строк: 3, метод поиска: INDEX NESTED LOOP' in output
print('null join keys: OK')
