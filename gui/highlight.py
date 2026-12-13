"""Лексическая подсветка SQL без зависимости от Tk."""

import re


KEYWORDS = {
    'SELECT', 'FROM', 'WHERE', 'AND', 'BETWEEN', 'IS', 'NOT', 'NULL',
    'CREATE', 'DROP', 'TABLE', 'VIEW', 'PROCEDURE', 'INDEX', 'UNIQUE',
    'PRIMARY', 'KEY', 'INSERT', 'INTO', 'VALUES', 'UPDATE', 'SET',
    'DELETE', 'JOIN', 'INNER', 'LEFT', 'RIGHT', 'FULL', 'OUTER', 'ON',
    'WITH', 'USING', 'BTREE', 'LIMIT', 'OFFSET', 'AS', 'CALL',
    'SHOW', 'TABLES', 'INDEXES', 'ER', 'REFERENCES', 'DESCRIBE', 'BENCHMARK', 'GENERATE',
    'ROWS', 'FOR', 'SORTED', 'ASC', 'DESC', 'RANDOM', 'HELP', 'EXIT',
    'QUIT', 'INT', 'INTEGER', 'DOUBLE', 'REAL', 'FLOAT', 'STRING',
    'TEXT', 'VARCHAR',
}

TOKEN = re.compile(r"--[^\n]*|'(?:''|[^'])*'?|\b\d+(?:\.\d+)?\b|\b[A-Za-z_][A-Za-z_0-9]*\b")


def spans(sql: str):
    """Возвращает (вид, начало, конец) для комментариев, строк, чисел и слов SQL."""
    for match in TOKEN.finditer(sql):
        value = match.group()
        if value.startswith('--'):
            kind = 'comment'
        elif value.startswith("'"):
            kind = 'string'
        elif value[0].isdigit():
            kind = 'number'
        elif value.upper() in KEYWORDS:
            kind = 'keyword'
        else:
            continue
        yield kind, match.start(), match.end()
