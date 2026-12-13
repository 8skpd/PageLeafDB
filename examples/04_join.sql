-- INNER JOIN двух таблиц; индекс на правой колонке ускоряет поиск совпадений.
CREATE TABLE authors (id INT PRIMARY KEY, name STRING);
CREATE TABLE books (id INT PRIMARY KEY, author_id INT, title STRING, year INT);
INSERT INTO authors VALUES (1, 'Толстой');
INSERT INTO authors VALUES (2, 'Чехов');
INSERT INTO books VALUES (10, 1, 'Война и мир', 1869);
INSERT INTO books VALUES (11, 1, 'Анна Каренина', 1877);
INSERT INTO books VALUES (12, 2, 'Вишневый сад', 1904);
CREATE INDEX idx_author ON books(author_id) USING BTREE;
SELECT authors.name, books.title FROM authors INNER JOIN books ON authors.id = books.author_id;
SELECT authors.name, books.title FROM authors JOIN books ON authors.id = books.author_id WHERE books.year >= 1900;
SELECT * FROM authors JOIN books ON authors.id = books.author_id LIMIT 2;
EXIT;
