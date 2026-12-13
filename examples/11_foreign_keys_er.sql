-- Внешний ключ указывает на первичный ключ существующей таблицы.
CREATE TABLE authors (id INT PRIMARY KEY, name STRING NOT NULL);
CREATE TABLE books (id INT PRIMARY KEY, author_id INT REFERENCES authors(id), title STRING NOT NULL);
INSERT INTO authors VALUES (1, 'Пушкин');
INSERT INTO authors VALUES (2, 'Гоголь');
INSERT INTO books VALUES (10, 1, 'Капитанская дочка');
INSERT INTO books VALUES (11, 2, 'Ревизор');
INSERT INTO books VALUES (12, NULL, 'Без автора');
SHOW ER;
DESCRIBE books;
SELECT * FROM books;
UPDATE books SET author_id = 1 WHERE id = 11;
DELETE FROM authors WHERE id = 2;
SELECT * FROM authors;
