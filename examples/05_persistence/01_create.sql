-- Первый процесс создаёт таблицу и индекс. В файл попадут несколько страниц.
CREATE TABLE events (id INT PRIMARY KEY, label STRING);
GENERATE 250 ROWS FOR events WITH id SORTED ASC;
CREATE INDEX idx_label ON events(label) USING BTREE;
SELECT * FROM events WHERE id BETWEEN 147 AND 150;
EXIT;
