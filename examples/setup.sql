CREATE TABLE student (id INT, name VARCHAR(32), score INT);
CREATE TABLE enrollment (student_id INT, course VARCHAR(32));

INSERT INTO student VALUES (1, 'Alice', 85);
INSERT INTO student VALUES (2, 'Bob', 55);
INSERT INTO student VALUES (3, 'Chen', 92);
INSERT INTO student VALUES (4, 'Dora', 72);

INSERT INTO enrollment VALUES (1, 'Systems');
INSERT INTO enrollment VALUES (1, 'Databases');
INSERT INTO enrollment VALUES (2, 'Databases');
INSERT INTO enrollment VALUES (3, 'Algorithms');
