-- id и title обязательны; rating можно оставить NULL.
CREATE TABLE books (id INT PRIMARY KEY, title STRING NOT NULL, rating DOUBLE);
INSERT INTO books VALUES (1, 'SQL', NULL);
INSERT INTO books VALUES (2, 'C++', 4.5);
SELECT * FROM books WHERE rating IS NULL;
SELECT * FROM books WHERE rating IS NOT NULL;
UPDATE books SET rating = 5.0 WHERE id = 1;
UPDATE books SET rating = NULL WHERE id = 2;
SELECT * FROM books;
DESCRIBE books;
EXIT;
