-- UPDATE создаёт новую версию строки; DELETE помечает старую удалённой.
CREATE TABLE tasks (id INT PRIMARY KEY, title STRING, priority INT);
INSERT INTO tasks VALUES (1, 'Read', 1);
INSERT INTO tasks VALUES (2, 'Write', 2);
INSERT INTO tasks VALUES (3, 'Review', 3);
CREATE INDEX idx_priority ON tasks(priority) USING BTREE;
UPDATE tasks SET title = 'Read database documentation', priority = 2 WHERE id = 1;
SELECT * FROM tasks WHERE priority = 2;
DELETE FROM tasks WHERE id = 2;
SELECT * FROM tasks;
INSERT INTO tasks VALUES (2, 'Rewrite', 4);
SELECT * FROM tasks WHERE id = 2;
EXIT;
