# MiniMaxDB v0.8

[中文代码阅读指引](docs/reading-guide.md) · [双会话事务实验](docs/transactions.md) · [架构与磁盘格式](docs/design.md) · [验证记录](docs/testing.md)

一个用 C++17 编写的教学型关系数据库，支持多会话事务、分组统计、外连接、快照隔离和行级写冲突检测。从 SQL 语法树到磁盘页，可以沿着一条查询读完存储和执行代码。

第一次读源码，建议从[追踪 Alice 这一行](docs/reading-guide.md)开始。跟着一条 SELECT 看数据怎样被筛选、排序、投影，再用一次回滚验证为什么重新打开数据库后分数没有变化。

## 从源码运行

在 Linux 或 Windows 的 WSL Ubuntu 终端运行。需要 Git、CMake 3.16+、支持 C++17 的编译器和 Bash。首次配置会从 GitHub 下载指定版本的 Hyrise SQL Parser。

```bash
git clone https://github.com/Qinruojun/MiniMaxDB.git
cd MiniMaxDB
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
bash examples/walkthrough.sh
```

演示脚本会创建临时数据库，建表、写入、修改数据并创建索引，再展示语法树、两套查询计划及缓存统计。脚本结束后删除这次演示的数据，可以重复运行。

在 Windows PowerShell 中，进入已编译的项目目录也可以直接运行 `wsl.exe -d Ubuntu-22.04 -- bash examples/walkthrough.sh`。

## 使用自己的数据库

```bash
./build/minimaxdb --db data < examples/setup.sql
./build/minimaxdb --db data
```

每个新目录只需执行一次建表脚本。在交互模式中以行尾分号提交 SQL，输入 `.clear` 清空当前输入，输入 `.quit` 退出。默认数据目录为当前目录下的 `data/`。

```sql
SELECT s.name, e.course, s.score
FROM student AS s
JOIN enrollment AS e ON s.id = e.student_id
WHERE s.score >= 60
ORDER BY s.score DESC, e.course ASC;
```

```text
name | course | score
Chen | Algorithms | 92
Alice | Databases | 85
Alice | Systems | 85
(3 rows)
```

单条命令、脚本和语法树查看共用同一个解析入口。`--ast` 只展示解析结果，可以在创建表之前使用。

```bash
./build/minimaxdb --db data -c "SELECT name FROM student WHERE score >= 60;"
./build/minimaxdb --db data < examples/query.sql
./build/minimaxdb --ast < examples/setup.sql
./build/minimaxdb --ast < examples/query.sql
```

## v0.8 课程统计

在 Bash 里用新目录运行五条[报表查询](examples/reports.sql)。它们依次统计各门课成绩、筛选平均分超过 80 的课、计算每人选课数、找出未选课学生、对课程去重分页。

```bash
db=$(mktemp -d)
./build/minimaxdb --db "$db" < examples/setup.sql
./build/minimaxdb --db "$db" -c 'SHOW TABLES; DESCRIBE student;'
./build/minimaxdb --db "$db" --plan < examples/reports.sql
```

下面的查询保留所有学生。没有选课的 Dora 在右侧得到一个 NULL，`COUNT(e.course)` 跳过这个值。

```sql
SELECT s.name, COUNT(e.course) AS courses
FROM student s LEFT JOIN enrollment e ON s.id=e.student_id
GROUP BY s.id, s.name
ORDER BY courses DESC, s.name;
```

| name | courses |
| --- | ---: |
| Alice | 2 |
| Bob | 1 |
| Chen | 1 |
| Dora | 0 |

可以把结果写入一张新表。以下语句在同一个示例库里运行一次。

```sql
CREATE TABLE course_counts (student_id INT, courses INT);
INSERT INTO course_counts (courses, student_id)
SELECT COUNT(e.course), s.id
FROM student s LEFT JOIN enrollment e ON s.id=e.student_id
GROUP BY s.id;
SELECT * FROM course_counts ORDER BY student_id;
```

## 事务与并发

```bash
db=$(mktemp -d)
./build/minimaxdb --db "$db" < examples/transactions.sql
./build/minimaxdb --db "$db" -c 'SELECT * FROM wallet; SELECT * FROM savings;'
```

第一次转账回滚，第二次提交。最后两个余额分别为 90 和 30。按[双会话实验](docs/transactions.md)打开两个终端，可以观察快照、写冲突和重新读取已提交数据的过程。

默认每条语句自动提交。用 `BEGIN;` 开启事务后，提示符变为 `minimax*>`。事务中报错请执行 `ROLLBACK;`，提交时遇到写冲突则已经自动回滚。退出会丢弃未提交的改动，脚本或 `-c` 带未结束事务退出时返回非零状态。

## 比较查询计划

完成上面的建表脚本后，在相同目录运行一次 changes.sql。它会更新 Bob、删除一条选课记录，并给成绩列创建索引。

```bash
./build/minimaxdb --db data < examples/changes.sql
./build/minimaxdb --db data --plan --stats --no-opt < examples/trace.sql
./build/minimaxdb --db data --plan --stats < examples/trace.sql
```

`--plan` 执行查询并打印计划，`--no-opt` 使用全表扫描、嵌套循环和连接后过滤。`--stats` 按每次提交打印缓存命中、缺页、淘汰次数和新生成的日志字节数。`--pages N` 设置缓冲池页数，默认 64 页，每页 4096 字节。

## 当前 SQL 范围

| 操作 | 支持范围 |
| --- | --- |
| 事务 | `BEGIN`、`COMMIT`、`ROLLBACK`，均可带 `TRANSACTION`，覆盖建表、建索引和数据读写 |
| 建表 | `INT` 为有符号 32 位整数，`VARCHAR(n)` 的 n 为字节上限。所有列都要写入非空值，允许空字符串 |
| 查看结构 | `SHOW TABLES`、`DESCRIBE t`、`SHOW COLUMNS t`，展示列名、类型和索引名 |
| 插入 | `INSERT INTO t VALUES (...)`、指定完整目标列顺序、`INSERT INTO t SELECT ...`，任一行失败则整条写入不生效 |
| 更新 | `UPDATE t SET n=n+1, label='new' WHERE id=1`，支持字面量、列引用及单次整数加减，多列赋值都读取原行 |
| 删除 | `DELETE FROM t WHERE id=1`，省略 WHERE 时删除全部记录 |
| 索引 | `CREATE INDEX ix ON t (id)`，单列 INT 非唯一 B+ 树，支持等值和范围查询 |
| 投影 | `*`、`表名.*`、指定列、表别名、输出列别名 |
| 条件 | 同类型的列或字面量比较，支持 `= <> != < <= > >=`、`AND OR NOT`、`IN` 列表、`BETWEEN`、`LIKE`、`IS NULL` 和括号 |
| 连接 | 两个基表的 `[INNER] JOIN ... ON` 或 `LEFT JOIN ... ON`，支持自连接和重复匹配 |
| 分组 | 多列 `GROUP BY`、`HAVING`、`COUNT(*)`、`COUNT/SUM/AVG/MIN/MAX(列)`，支持聚合内 DISTINCT |
| 去重和分页 | `SELECT DISTINCT`、`LIMIT n OFFSET m`，先对投影结果去重再分页 |
| 排序 | 输入列、输出别名或聚合函数，分别指定 `ASC` 或 `DESC`，字符串按字节比较 |

标识符使用英文字母、数字和下划线，首字符为字母或下划线，最多 63 字节，统一转小写。LIKE 中 % 匹配任意长度，_ 匹配一个 UTF-8 码点。语法树可表示的 SQL 范围比执行器更广。

多个 v0.8 会话可以打开同一目录。旧版表可直接读取，避免和旧版程序混写。备份时保留隐藏目录 `.minimax`。脚本整体解析后顺序执行，执行失败前已经提交的事务仍保留。

显式事务在 BEGIN 时固定快照，按行版本检测写冲突。自动提交语句串行执行。修改仍会重写表或复制文件，WAL 记录有变化的页。查询结果、分组、排序、连接右表和同表并发合并受内存限制。当前提供快照隔离，可能发生写偏差。

NULL 用于外连接和空集聚合结果，表列仍只接受非空 INT 和 VARCHAR。COUNT 和 SUM 产生 64 位整数，写回 INT 时检查范围。AVG 产生浮点数，不能直接存入 INT。当前连接限两张表，不支持子查询或窗口函数。

## 代码导航

| 阅读入口 | 内容 |
| --- | --- |
| [main.cpp](src/main.cpp) | 交互输入、脚本模式、命令选项和结果展示 |
| [engine.cpp](src/engine.cpp) | 解析 SQL、分派语句、组装查询结果 |
| [aggregate.cpp](src/aggregate.cpp) | 分组键、聚合状态、HAVING 与空集结果 |
| [mvcc.cpp](src/mvcc.cpp) | 行版本追踪、同表写入合并和冲突回滚 |
| [transaction.cpp](src/transaction.cpp) | 事务生命周期、快照、写冲突检测和缓存更新 |
| [wal.cpp](src/wal.cpp) | 文件锁、日志发布和重放 |
| [binder.cpp](src/binder.cpp) | 名称和类型检查、条件与赋值表达式 |
| [planner.cpp](src/planner.cpp) | 谓词下推、索引范围、连接算法选择 |
| [operators.cpp](src/operators.cpp) | TableScan、Filter、Project、NestedLoopJoin、HashJoin、Sort |
| [storage.cpp](src/storage.cpp) | 表文件、扫描游标、整表重写和索引维护 |
| [record.cpp](src/record.cpp) | 变长记录、页内槽目录和旧格式解码 |
| [buffer_pool.cpp](src/buffer_pool.cpp) | 写穿缓存、LRU 淘汰和统计 |
| [btree.cpp](src/btree.cpp) | 磁盘 B+ 树的批量构建与范围查找 |
| [设计文档](docs/design.md) | 数据流、文件格式、接口约定和扩展位置 |
| [验证记录](docs/testing.md) | 实测结果、复现步骤与演示顺序 |

词法和语法分析使用 [Hyrise SQL Parser](https://github.com/hyrise/sql-parser/tree/ccd3f68b50bb2b96ce69afa7b956b3bd826643cc)（MIT）。[构建适配](cmake/HyriseLexer.cmake) 在构建目录生成词法器副本，将带前导零的整数按十进制读取，并让非法字符、未闭合字符串及整数溢出触发解析错误。
