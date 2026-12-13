UPDATE student SET score = score + 10, name = 'Bob Lee' WHERE id = 2;
DELETE FROM enrollment WHERE student_id = 1 AND course = 'Systems';
CREATE INDEX by_score ON student (score);
