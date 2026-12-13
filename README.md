# MiniMaxDB

一个用 C++17 编写的单进程关系数据库原型。从 SQL 语法树到磁盘页，可以沿着一条查询读完存储和执行代码。

## 从源码运行

在 Linux 或 Windows 的 WSL Ubuntu 终端运行。需要 Git、CMake 3.16+、支持 C++17 的编译器和 Bash。首次配置会从 GitHub 下载指定版本的 Hyrise SQL Parser。

```bash
git clone https://github.com/Qinruojun/MiniMaxDB.git
cd MiniMaxDB
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
bash examples/demo.sh
```

演示脚本会创建临时数据库，打印查询语法树、建表并插入数据，再启动新进程查询。脚本结束后删除这次演示的数据，可以重复运行。

在 Windows PowerShell 中，进入已编译的项目目录也可以直接运行 `wsl.exe -d Ubuntu-22.04 -- bash examples/demo.sh`。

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

## 当前 SQL 范围

| 操作 | 支持范围 |
| --- | --- |
| 建表 | `INT` 为有符号 32 位整数，`VARCHAR(n)` 的 n 为字节上限。所有列都要写入非空值，允许空字符串 |
| 插入 | 每条 `INSERT INTO t VALUES (...)` 按建表顺序写一行，可在脚本中连续写多条 |
| 投影 | `*`、`表名.*`、指定列、表别名、输出列别名 |
| 条件 | 同类型的列或字面量比较，支持 `= <> != < <= > >=`、`AND OR NOT` 和括号 |
| 连接 | 两个基表的 `[INNER] JOIN ... ON`，支持自连接和重复匹配 |
| 排序 | 一个或多个输入列，分别指定 `ASC` 或 `DESC`，字符串按字节比较 |

标识符使用英文字母、数字和下划线，首字符为字母或下划线，最多 63 字节，统一转小写。排序键使用原表列名或表别名限定的列名。语法树可表示的 SQL 范围比执行器更广。

同一数据目录按单进程使用。当前实现提供正常退出后的持久化，查询结果、排序输入和连接右表需能放入内存。事务、崩溃恢复、并发写入、索引、UPDATE、DELETE 和 NULL 语义留待扩展。脚本先整体解析，再顺序执行。某条语句执行失败时，前面已成功的写入会保留。

## 代码导航

| 阅读入口 | 内容 |
| --- | --- |
| [main.cpp](src/main.cpp) | 交互输入、脚本模式、命令选项和结果展示 |
| [engine.cpp](src/engine.cpp) | 解析 SQL、绑定列名、检查类型、组装执行计划 |
| [operators.cpp](src/operators.cpp) | TableScan、Filter、Project、NestedLoopJoin、Sort |
| [storage.cpp](src/storage.cpp) | 表文件、页布局、行编解码、扫描游标 |
| [设计文档](docs/design.md) | 数据流、文件格式、接口约定和扩展位置 |
| [验证记录](docs/testing.md) | 实测结果、复现步骤与演示顺序 |

词法和语法分析使用 [Hyrise SQL Parser](https://github.com/hyrise/sql-parser/tree/ccd3f68b50bb2b96ce69afa7b956b3bd826643cc)（MIT）。[构建适配](cmake/HyriseLexer.cmake) 在构建目录生成词法器副本，将带前导零的整数按十进制读取，并让非法字符、未闭合字符串及整数溢出触发解析错误。
