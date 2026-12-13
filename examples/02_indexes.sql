-- Индекс B+ дерева: точный поиск, диапазон, принудительный выбор и удаление.
CREATE TABLE products (id INT PRIMARY KEY, name STRING, price DOUBLE, stock INT);
INSERT INTO products VALUES (1, 'Book', 450.0, 12);
INSERT INTO products VALUES (2, 'Pen', 35.0, 80);
INSERT INTO products VALUES (3, 'Bag', 1200.0, 5);
INSERT INTO products VALUES (4, 'Notebook', 180.0, 25);
CREATE INDEX idx_price ON products(price) USING BTREE;
SHOW INDEXES ON products;
SELECT * FROM products WHERE price = 180.0;
SELECT name, price FROM products WHERE price BETWEEN 100.0 AND 500.0;
SELECT * FROM products WITH INDEX(idx_price) WHERE price BETWEEN 30.0 AND 200.0;
DROP INDEX idx_price ON products;
SELECT * FROM products WHERE price = 180.0;
EXIT;
