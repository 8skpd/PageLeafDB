#!/usr/bin/env python3
"""Проверка протокола графического клиента без запуска окна."""

import pathlib
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'gui'))
from client import ProtocolClient, split_sql  # noqa: E402
from highlight import spans  # noqa: E402


script = """
-- Первая команда; точка с запятой внутри комментария не разделяет команды.
CREATE TABLE items (id INT PRIMARY KEY, title STRING, note STRING);
INSERT INTO items VALUES (1, 'Текст; с ;', 'строка\nвнутри');
SELECT * FROM items WHERE title = 'Текст; с ;';
"""
commands = split_sql(script)
assert len(commands) == 3, commands
tokens = [(kind, "SELECT '-- not comment' 25 -- note"[start:end])
          for kind, start, end in spans("SELECT '-- not comment' 25 -- note")]
assert tokens == [('keyword', 'SELECT'), ('string', "'-- not comment'"),
                  ('number', '25'), ('comment', '-- note')], tokens

with tempfile.TemporaryDirectory() as directory:
    client = ProtocolClient(root / 'bin' / 'db_cli', pathlib.Path(directory) / 'database')
    try:
        for sql in commands:
            result = client.request(sql)
            assert result['ok'], result
        assert result['columns'] == ['id', 'title', 'note'], result
        assert result['rows'] == [[1, 'Текст; с ;', 'строка\nвнутри']], result
        assert client.request("INSERT INTO items VALUES (2, NULL, '');")['ok']
        result = client.request('SELECT * FROM items WHERE title IS NULL;')
        assert result['rows'] == [[2, None, '']], result
        result = client.request('SELECT id, title FROM items WHERE id = 999;')
        assert result['columns'] == ['id', 'title'] and result['rows'] == [], result
        result = client.request("INSERT INTO items VALUES (1, 'duplicate', NULL);")
        assert not result['ok'] and 'error' in result, result
        assert client.request('GENERATE 510 ROWS FOR items WITH id SORTED ASC;')['ok'] is False
        assert client.request('CREATE TABLE many (id INT PRIMARY KEY);')['ok']
        assert client.request('GENERATE 510 ROWS FOR many WITH id SORTED ASC;')['ok']
        result = client.request('SELECT * FROM many;')
        assert result['truncated'] and len(result['rows']) == 500, result
        assert client.request('SELECT * FROM many LIMIT 2;')['rows'] == [[0], [1]]
        first = client.request('SELECT * FROM many;', page_size=100, offset=0)
        counted = client.request('SELECT * FROM many;', page_size=100, include_total=True)
        assert counted['total_rows'] == 510 and len(counted['rows']) == 100, counted
        assert client.request('SELECT * FROM many LIMIT 105;', page_size=100, include_total=True)['total_rows'] == 105
        second = client.request('SELECT * FROM many;', page_size=100, offset=100)
        last = client.request('SELECT * FROM many;', page_size=100, offset=500)
        assert first['rows'][0] == [0] and first['rows'][-1] == [99] and first['has_more']
        assert second['rows'][0] == [100] and second['rows'][-1] == [199] and second['has_more']
        assert len(last['rows']) == 10 and last['rows'][0] == [500] and not last['has_more']
        limited = client.request('SELECT * FROM many LIMIT 105;', page_size=100, offset=100)
        assert limited['rows'] == [[i] for i in range(100, 105)] and not limited['has_more']
        explicit = client.request('SELECT * FROM many LIMIT 3 OFFSET 7;', page_size=2, offset=2)
        assert explicit['rows'] == [[9]] and not explicit['has_more']
        assert client.request('CREATE VIEW v_many AS SELECT * FROM many;')['ok']
        view_page = client.request('SELECT * FROM v_many;', page_size=2, offset=2)
        assert view_page['rows'] == [[2], [3]] and view_page['has_more'], view_page
        assert client.request('CREATE TABLE refs (id INT PRIMARY KEY, many_id INT);')['ok']
        assert client.request('INSERT INTO refs VALUES (10, 0);')['ok']
        assert client.request('INSERT INTO refs VALUES (11, 1);')['ok']
        joined = client.request('SELECT many.id, refs.id FROM many JOIN refs ON many.id = refs.many_id;', page_size=1, offset=1)
        assert joined['rows'] == [[1, 11]] and not joined['has_more'], joined
        assert client.request('CREATE TABLE customers (id INT PRIMARY KEY, name STRING);')['ok']
        assert not client.request('CREATE TABLE wrong_type (id INT, parent_name INT REFERENCES customers(name));')['ok']
        assert not client.request('CREATE TABLE self_ref (id INT PRIMARY KEY, parent_id INT REFERENCES self_ref(id));')['ok']
        assert client.request('CREATE TABLE purchases (id INT PRIMARY KEY, customer_id INT REFERENCES customers(id));')['ok']
        assert not client.request('INSERT INTO purchases VALUES (1, 99);')['ok']
        assert client.request("INSERT INTO customers VALUES (7, 'Ada');")['ok']
        assert client.request('INSERT INTO purchases VALUES (1, 7);')['ok']
        assert client.request('INSERT INTO purchases VALUES (2, NULL);')['ok']
        assert not client.request('UPDATE purchases SET customer_id = 99 WHERE id = 2;')['ok']
        er = client.request('SHOW ER;')
        assert er['ok'] and ['purchases', 'customer_id', 'INT', 'no', 'no', 'customers', 'id'] in er['rows'], er
        assert not client.request('DELETE FROM customers WHERE id = 7;')['ok']
        assert not client.request('UPDATE customers SET id = 8 WHERE id = 7;')['ok']
        assert not client.request('DROP TABLE customers;')['ok']
        assert client.request('DELETE FROM purchases WHERE id = 1;')['ok']
        assert client.request('UPDATE customers SET id = 8 WHERE id = 7;')['ok']
        assert client.request('INSERT INTO purchases VALUES (3, 8);')['ok']
    finally:
        client.close()
    reopened = ProtocolClient(root / 'bin' / 'db_cli', pathlib.Path(directory) / 'database')
    try:
        assert not reopened.request('DELETE FROM customers WHERE id = 8;')['ok']
        assert not reopened.request('INSERT INTO purchases VALUES (4, 7);')['ok']
        assert reopened.request('SHOW ER;')['ok']
    finally:
        reopened.close()
print('gui protocol: OK')
