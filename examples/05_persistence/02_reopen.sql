-- Новый процесс автоматически открывает ту же базу с диска.
SHOW TABLES;
SHOW INDEXES ON events;
SELECT * FROM events WHERE id = 149;
SELECT * FROM events WITH INDEX(idx_label) WHERE label = 'row149';
EXIT;
