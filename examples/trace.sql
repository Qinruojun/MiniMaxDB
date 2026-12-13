SELECT s.name, e.course, s.score
FROM student AS s JOIN enrollment AS e ON s.id = e.student_id
WHERE s.score >= 80 AND s.score < 95
ORDER BY s.score DESC, e.course;
