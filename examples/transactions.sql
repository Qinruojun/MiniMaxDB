BEGIN;
CREATE TABLE wallet (balance INT);
CREATE TABLE savings (balance INT);
INSERT INTO wallet VALUES (100);
INSERT INTO savings VALUES (20);
COMMIT;

BEGIN;
UPDATE wallet SET balance=balance-10;
UPDATE savings SET balance=balance+10;
SELECT balance AS private_balance FROM wallet;
ROLLBACK;
SELECT balance AS after_rollback FROM wallet;

BEGIN;
UPDATE wallet SET balance=balance-10;
UPDATE savings SET balance=balance+10;
COMMIT;
SELECT balance AS wallet_balance FROM wallet;
SELECT balance AS savings_balance FROM savings;
