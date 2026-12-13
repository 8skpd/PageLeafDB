-- Каждая ошибка ниже ожидаема; после неё консоль продолжает работу.
CREATE TABLE constraints_demo (id INT PRIMARY KEY, code STRING);
INSERT INTO constraints_demo VALUES (1, 'A');
INSERT INTO constraints_demo VALUES (1, 'B');
INSERT INTO constraints_demo VALUES ('wrong type', 'B');
CREATE UNIQUE INDEX idx_code ON constraints_demo(code) USING BTREE;
INSERT INTO constraints_demo VALUES (2, 'A');
DROP INDEX pk_constraints_demo_id ON constraints_demo;
SELECT * FROM constraints_demo;
EXIT;
