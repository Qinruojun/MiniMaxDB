# MiniMaxDB v0.5

[中文代码阅读指引](docs/reading-guide.md) · [架构与磁盘格式](docs/design.md) · [验证记录](docs/testing.md)

一个用 C++17 编写的单进程关系数据库原型。从 SQL 语法树到磁盘页，可以沿着一条查询读完存储和执行代码。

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

## 比较查询计划

完成上面的建表脚本后，在相同目录运行一次 changes.sql。它会更新 Bob、删除一条选课记录，并给成绩列创建索引。

```bash
./build/minimaxdb --db data < examples/changes.sql
./build/minimaxdb --db data --plan --stats --no-opt < examples/trace.sql
./build/minimaxdb --db data --plan --stats < examples/trace.sql
```

`--plan` 执行查询并打印计划，`--no-opt` 使用全表扫描、嵌套循环和连接后过滤。`--stats` 按每次提交打印缓存命中、缺页和淘汰次数。`--pages N` 设置缓冲池页数，默认 64 页，每页 4096 字节。

## 当前 SQL 范围

| 操作 | 支持范围 |
| --- | --- |
| 建表 | `INT` 为有符号 32 位整数，`VARCHAR(n)` 的 n 为字节上限。所有列都要写入非空值，允许空字符串 |
| 插入 | 每条 `INSERT INTO t VALUES (...)` 按建表顺序写一行，可在脚本中连续写多条 |
| 更新 | `UPDATE t SET n=n+1, label='new' WHERE id=1`，支持字面量、列引用及单次整数加减，多列赋值都读取原行 |
| 删除 | `DELETE FROM t WHERE id=1`，省略 WHERE 时删除全部记录 |
| 索引 | `CREATE INDEX ix ON t (id)`，单列 INT 非唯一 B+ 树，支持等值和范围查询 |
| 投影 | `*`、`表名.*`、指定列、表别名、输出列别名 |
| 条件 | 同类型的列或字面量比较，支持 `= <> != < <= > >=`、`AND OR NOT` 和括号 |
| 连接 | 两个基表的 `[INNER] JOIN ... ON`，支持自连接和重复匹配 |
| 排序 | 一个或多个输入列，分别指定 `ASC` 或 `DESC`，字符串按字节比较 |

标识符使用英文字母、数字和下划线，首字符为字母或下划线，最多 63 字节，统一转小写。排序键使用原表列名或表别名限定的列名。语法树可表示的 SQL 范围比执行器更广。

同一目录由一个数据库实例独占。v0.5 可读取 v0.1 表，写入新格式后请继续使用新版本。UPDATE 和 DELETE 会整表重写，索引采用批量构建，数据修改后的首次索引访问会重建。查询结果、排序输入、连接右表和建索引时的键值列表需要能放入内存。事务、崩溃恢复、并发写入和 NULL 语义留待扩展。脚本先整体解析，再顺序执行。某条语句执行失败时，前面已成功的写入会保留。

## 代码导航

| 阅读入口 | 内容 |
| --- | --- |
| [main.cpp](src/main.cpp) | 交互输入、脚本模式、命令选项和结果展示 |
| [engine.cpp](src/engine.cpp) | 解析 SQL、分派语句、组装查询结果 |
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
