-- Внешние соединения показывают NULL, когда пара отсутствует.
CREATE TABLE authors (id INT PRIMARY KEY, name STRING);
CREATE TABLE books (id INT PRIMARY KEY, author_id INT, title STRING);
INSERT INTO authors VALUES (1, 'Anna');
INSERT INTO authors VALUES (2, 'Boris');
INSERT INTO books VALUES (10, 1, 'SQL');
INSERT INTO books VALUES (11, 3, 'C++');
SELECT * FROM authors LEFT JOIN books ON authors.id = books.author_id;
SELECT * FROM authors RIGHT JOIN books ON authors.id = books.author_id;
SELECT * FROM authors FULL OUTER JOIN books ON authors.id = books.author_id;
-- Представление каждый раз выполняет сохранённый SELECT.
CREATE VIEW named_authors AS SELECT id, name FROM authors WHERE id >= 1;
SELECT * FROM named_authors;
-- Процедура хранит одну команду без параметров.
CREATE PROCEDURE add_author AS INSERT INTO authors VALUES (3, 'Clara');
CALL add_author;
SELECT * FROM named_authors;
DROP PROCEDURE add_author;
DROP VIEW named_authors;
EXIT;
