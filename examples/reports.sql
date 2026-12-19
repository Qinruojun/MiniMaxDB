SELECT e.course, COUNT(DISTINCT s.id) AS students,
       MIN(s.score) AS lowest, MAX(s.score) AS highest,
       SUM(s.score) AS total_score, AVG(s.score) AS mean_score
FROM student s JOIN enrollment e ON s.id=e.student_id
GROUP BY e.course
ORDER BY mean_score DESC, e.course;

SELECT e.course, AVG(s.score) AS mean_score
FROM student s JOIN enrollment e ON s.id=e.student_id
GROUP BY e.course
HAVING AVG(s.score) > 80 AND COUNT(*) >= 1
ORDER BY mean_score DESC;

SELECT s.name, COUNT(e.course) AS courses
FROM student s LEFT JOIN enrollment e ON s.id=e.student_id
GROUP BY s.id, s.name
ORDER BY courses DESC, s.name;

SELECT s.name FROM student s LEFT JOIN enrollment e ON s.id=e.student_id
WHERE e.student_id IS NULL;

SELECT DISTINCT course FROM enrollment
WHERE student_id IN (1, 2, 3)
ORDER BY course LIMIT 2 OFFSET 1;
