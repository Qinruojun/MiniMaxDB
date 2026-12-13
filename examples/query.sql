SELECT * FROM student;

SELECT name FROM student
WHERE score >= 60
ORDER BY score DESC;

SELECT s.name, e.course, s.score
FROM student AS s
JOIN enrollment AS e ON s.id = e.student_id
WHERE s.score >= 60
ORDER BY s.score DESC, e.course ASC;
