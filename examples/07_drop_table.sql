-- Удаление таблицы стирает её файлы; затем имя можно использовать снова.
CREATE TABLE scratch (id INT PRIMARY KEY, note STRING);
INSERT INTO scratch VALUES (1, 'temporary');
SHOW TABLES;
DROP TABLE scratch;
SHOW TABLES;
CREATE TABLE scratch (id INT PRIMARY KEY, value INT);
INSERT INTO scratch VALUES (1, 42);
SELECT * FROM scratch;
EXIT;
