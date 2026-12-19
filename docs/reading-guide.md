# MiniMaxDB v0.8 代码阅读指引

## 第一次读，先弄懂 Alice 这一行

先用一条只涉及单表的 SQL，把命令行、执行器和存储连起来。读完这节，可以直接进入下面的双表查询，也可以按兴趣跳到页格式、事务或聚合。

在仓库根目录打开 Linux 或 WSL 的 Bash。Windows 用户可以先在项目目录的 PowerShell 里输入 `wsl.exe -d Ubuntu-22.04`，再执行下面的命令。首次编译见 [README](../README.md#从源码运行)。这里创建独立的临时数据库，不会改动你的 `data/`。

```bash
demo=$(mktemp -d)
bin=./build/minimaxdb
"$bin" --db "$demo" < examples/setup.sql
sql='SELECT name FROM student WHERE score >= 80 ORDER BY score DESC;'
"$bin" --ast -c "$sql"
"$bin" --db "$demo" --plan -c "$sql"
```

先看最后一次输出。表里有四个人，结果只有两人，而且成绩这一列没有显示。

```text
Plan: TableScan(student) -> Filter -> Sort -> Project
name
Chen
Alice
(2 rows)
```

### 打开哪些文件

在 VS Code 里用 `Ctrl+P` 打开文件，用 `Ctrl+G` 跳到行号。第一遍只看下表中的位置。可以暂时跳过 `build/_deps/` 里的第三方解析器源码。

| 顺序 | 在哪里停下 | 需要看懂的事 |
| --- | --- | --- |
| 1 | [main.cpp · submit](../src/main.cpp#L61) | `--ast` 打印语法树后返回。正常执行时，SQL 字符串交给 `engine->execute(sql)` |
| 2 | [engine.cpp · Engine::execute](../src/engine.cpp#L274) | [parse](../src/engine.cpp#L16) 调用 Hyrise 生成语法树。这条语句的类型是 `kStmtSelect`，经 [execute_one](../src/engine.cpp#L261) 进入查询 |
| 3 | [engine.cpp · query](../src/engine.cpp#L190) | `fields` 按顺序记录 id、name、score。`indexes` 是 `[1]`，排序使用下标 2，方向为降序 |
| 4 | [planner.cpp · plan_sources](../src/planner.cpp#L104) | 此时还没建索引，先生成 TableScan，再接 Filter。回到 query 后依次加上 Sort、Project |
| 5 | [operators.cpp · Filter::next](../src/operators.cpp#L16) | 观察 `source_->next(row)` 取来的完整行和 `test_(row)` 的真假。想知道具体从哪个页读，跟进 [Cursor::next](../src/storage.cpp#L293) |
| 6 | [engine.cpp · 结果循环](../src/engine.cpp#L253) | 第一次拿到的是 `["Chen"]`，第二次是 `["Alice"]`。最后由 [print_result](../src/main.cpp#L11) 打印 |

### 一行数据如何通过四个算子

| 阶段 | 行的内容或顺序 | 为什么 |
| --- | --- | --- |
| TableScan | Alice、Bob、Chen、Dora | 每次读出一整行，第一行是 `[1, "Alice", 85]` |
| Filter | Alice、Chen | 读取下标 2，55 和 72 都小于 80 |
| Sort | Chen、Alice | 完整行里仍有 score，可以比较 92 和 85 |
| Project | `["Chen"]`、`["Alice"]` | 只保留下标 1，丢掉 id 和 score |

**调试时留意调用方向。** 执行计划按数据流向从左往右读。代码里，下游会调用上游的 `next()` 请求一行。本例中 [Sort 的构造函数](../src/operators.cpp#L125) 会提前读完 Filter 的输出。想看 Bob 如何被过滤，请在 Filter 里打断点。如果只停在最后的结果循环，排序早已完成。

**动手验证。** 保持刚才的 Bash 窗口打开。先预测输出行数，再运行下面两条语句。

```bash
"$bin" --db "$demo" --plan -c 'SELECT name, score FROM student WHERE score >= 80 ORDER BY score DESC;'
"$bin" --db "$demo" --plan -c 'SELECT name FROM student WHERE score >= 80 LIMIT 1;'
```

第一条显示 Chen 的 92 和 Alice 的 85。第二条在这份初始数据和全表扫描计划下会返回 Alice。去掉 ORDER BY 后，LIMIT 取的是执行器交付的第一行。要保证拿到最高分，需明确指定降序排序。

### 再追踪一次写入

```bash
"$bin" --db "$demo" -c 'BEGIN; UPDATE student SET score=score+1 WHERE id=1; SELECT score FROM student WHERE id=1; ROLLBACK;'
"$bin" --db "$demo" -c 'SELECT score FROM student WHERE id=1;'
```

事务内看到 86，新进程看到 85。跟读 [begin](../src/transaction.cpp#L88) → [update_rows](../src/engine.cpp#L129) → [Storage::rewrite](../src/storage.cpp#L187) → [rollback](../src/transaction.cpp#L94)。留意事务工作区和正式目录的路径。回滚只需丢弃私有版本，原始表仍保存 85。

把 ROLLBACK 换成 COMMIT 之前，先找出 [prepare_table](../src/mvcc.cpp#L167) 检查行版本的位置，以及 [wal::commit](../src/wal.cpp#L278) 发布日志的位置。后面的转账实验会检验这两步。

## 进阶路线 · 双表查询、存储与事务

接下来的演示单独建库，和上面的 `$demo` 相互独立。打开 [查询脚本](../examples/trace.sql)、[engine.cpp](../src/engine.cpp#L190) 和 [operators.cpp](../src/operators.cpp#L91)，运行下面的命令。

```bash
bash examples/walkthrough.sh
```

脚本使用临时数据库，退出后自动清理。它先把 Bob 改为 Bob Lee，成绩由 55 改为 65，删除 Alice 的 Systems 选课记录，再为成绩创建索引。脚本第 3、4 步使用同一条连接查询，对比关闭和开启优化的结果。

```sql
SELECT s.name, e.course, s.score
FROM student AS s JOIN enrollment AS e ON s.id = e.student_id
WHERE s.score >= 80 AND s.score < 95
ORDER BY s.score DESC, e.course;
```

```text
name | course | score
Chen | Algorithms | 92
Alice | Databases | 85
(2 rows)
```

**读完第一遍，试着解释 Chen 为什么先输出，Alice 为什么只出现一次，以及成绩列在连接前后的位置。** 下面的时间是建议阅读节奏。每个链接都指向这个版本里对应的函数或类型。

## 0–5 分钟 · 认清数据长什么样

| 名字 | 看哪里 | 在这条查询里代表什么 |
| --- | --- | --- |
| Value、Row、Schema | [storage.h](../src/storage.h#L18) | 一个值、一行值、一组列定义。Alice 对应的行是 `[1, "Alice", 85]` |
| Field、Fields | [planner.h](../src/planner.h#L7) | 为列补上表名或别名，区分来自不同表的列 |
| Predicate | [storage.h](../src/storage.h#L60) | 接收一行、返回真假的可调用对象，例如检查第三个值是否至少为 80 |
| Operator、Plan | [operators.h](../src/operators.h#L9) | 每个算子用 `next(row)` 交付一行。Plan 是独占这个算子的智能指针 |
| RowId | [btree.h](../src/btree.h#L7) | 一条记录在表文件中的页号和槽号。表重写后位置可能改变 |
| Result | [engine.h](../src/engine.h#L6) | 列名、结果行、状态消息和可打印的执行计划 |

## 5–15 分钟 · 跟着查询走一遍

```mermaid
flowchart TD
    A["main.cpp · submit"] --> B["Engine::execute → parse → Engine::run → execute_one"]
    B --> C["query · 字段绑定、排序键、投影下标"]
    C --> D["plan_sources · 拆分条件和选择算子"]
    D --> E["左输入 · IndexScan → Filter × 2"]
    D --> F["右输入 · TableScan"]
    E --> G["HashJoin"]
    F --> G
    G --> H["Sort → Project → Result"]
```

1. 在 [run](../src/main.cpp#L34) 找到 `submit`。带 `--ast` 时只打印 Hyrise 生成的语法树。带 `--plan` 时会执行语句并显示查询计划。
2. 跳到 [Engine::execute](../src/engine.cpp#L274)，跟进 [Engine::run](../src/transaction.cpp#L114) 看它选择哪个存储目录，然后读 [execute_one](../src/engine.cpp#L261) 的 switch。每个 SQL 语句只有一个入口，先跟进 `kStmtSelect`。
3. 在 [query](../src/engine.cpp#L190) 的两次 `bind_table` 后暂停。左表有 3 列，所以 `split = 3`。下表是拼接行的字段布局。
4. 看 [resolve](../src/binder.cpp#L22) 如何把名字变为下标，再看 [bind_predicate](../src/binder.cpp#L177) 如何把比较表达式变成函数。可以理解为先确定每次去哪里取值，再对每行重复调用。
5. 跳过内部细节，先看 [plan_sources](../src/planner.cpp#L104) 最终交给 `query` 的算子。回到 `query` 末尾，看排序、投影和收集结果的循环。

| 下标 | 0 | 1 | 2 | 3 | 4 |
| --- | --- | --- | --- | --- | --- |
| 字段 | s.id | s.name | s.score | e.student_id | e.course |
| 连接后的 Alice | 1 | Alice | 85 | 1 | Databases |

连接键在拼接行内是 0 和 3。构建右表哈希桶时只有右表这一行，所以右键下标为 `3 - split = 0`。排序键为 `[2 降序, 4 升序]`。最后投影取 `[1, 4, 2]`，得到 `["Alice", "Databases", 85]`。Chen 的 92 分排在 85 分前，Alice 的另一次选课已在准备阶段删除。

## 15–25 分钟 · 比较两套执行计划

```text
--no-opt
[TableScan(student)] + [TableScan(enrollment)]
  → NestedLoopJoin → Filter → Filter → Sort → Project

默认
[IndexScan(student.by_score, 80..94) → Filter → Filter] + [TableScan(enrollment)]
  → HashJoin → Sort → Project
```

- [conjuncts 与 sources](../src/planner.cpp#L13) 把顶层 AND 拆成两项。两项都只用 s.score，就可以在连接前筛选学生。跨表 OR 要保留整体，否则可能把满足另一分支的记录提前丢掉。
- [choose_index](../src/planner.cpp#L46) 把两个整数条件求交为闭区间 80 到 94。范围使用 64 位边界，能表示超出 INT 最大值的空区间。索引先挑出候选行，Filter 再核对原条件。
- [join_keys](../src/planner.cpp#L31) 找跨表等值键。找到时进入 [HashJoin](../src/operators.cpp#L91)，先把右表记录按键放入桶，再逐行用左键探测。每次输出都保留桶内游标，所以下次调用还能返回同键的其他记录。完整 ON 条件会复查其余限制。
- 对照 [NestedLoopJoin](../src/operators.cpp#L52)。本例 4 个学生和 3 条选课产生 12 对候选行。提前过滤后只有两个学生探测哈希桶，各找到一个匹配。把等号改成小于号，观察优化器回退到嵌套循环。

实测基线计划有 4 次缓存缺页，优化计划有 5 次。两个小表各有一个表头页和一个数据页，索引额外占一页。两名学生又都落在同一个数据页，所以索引减少了连接候选数，却多访问了一个页。当前优化器按规则选计划，耗时还取决于数据分布、缓存和实现开销。

**留意真正开始读数据的时刻。** [Sort](../src/operators.cpp#L125) 在构造时收集全部输入，HashJoin 也在构造时读完右表。单步调试时，在 `plan->next(row)` 才打断点会错过前面的读表过程。先在 `HashJoin` 构造函数和 `Sort` 构造函数停一次。

## 25–35 分钟 · 看清一条记录怎样落盘

下面几段命令在同一个 Bash 终端运行。新目录会保留，方便反复检查文件。

```bash
db=$(mktemp -d)
bin=./build/minimaxdb
"$bin" --db "$db" < examples/setup.sql
od -An -tx1 -j 4096 -N 14 "$db/student.tbl"
od -An -tx1 -j 8177 -N 15 "$db/student.tbl"
```

第一页数据从文件偏移 4096 开始。对照 [record::append](../src/record.cpp#L44) 和 [decode](../src/record.cpp#L81) 读这两行十六进制。

```text
53 4c 54 32 04 00 f1 0f e4 0f d6 0f c8 0f
01 00 00 00 05 00 41 6c 69 63 65 55 00 00 00
```

- 首行前四字节是 SLT2，接着的 04 00 是行数。槽 0 的 f1 0f 按小端读取为 4081。加上该页起点 4096 就得到 8177。
- 第二行是 Alice 的 15 字节。4 字节学号为 1，2 字节长度为 5，随后 5 字节是 Alice，最后四字节为成绩 85。VARCHAR(32) 在这里用掉 7 字节。
- 读 [Cursor::next](../src/storage.cpp#L293) 的两条路径。顺序扫描递增槽号，索引扫描从命中列表取 RowId，二者都把页和槽号交给 decode。

## 35–45 分钟 · 从写入追到索引和缓存

```bash
"$bin" --db "$db" < examples/changes.sql
"$bin" --db "$db" --plan --stats < examples/trace.sql
"$bin" --db "$db" -c 'UPDATE student SET score=score+1 WHERE id=1;'
ls "$db"
"$bin" --db "$db" --plan -c 'SELECT name FROM student WHERE score=86;'
ls "$db"
```

1. [update_rows](../src/engine.cpp#L129) 在每行的旧值上计算 SET。进入 [Storage::rewrite](../src/storage.cpp#L187)，观察匹配的行如何更新或跳过，保留的行如何重新打包。整数溢出会在发布临时文件前抛出异常。
2. 重排后旧 RowId 可能指向其他行。第一次 ls 只见表文件，索引定义还在第 0 页。[index_scan](../src/storage.cpp#L270) 检查索引文件，缺失就重建。第二次 ls 能看到 `student.tbl.by_score.idx`。
3. [BPlusTree::build](../src/btree.cpp#L20) 将键和 RowId 排序后写叶页，再自底向上写内部页。根在文件最后一页。[search](../src/btree.cpp#L69) 按孩子的最大键向下找，再沿叶链走到上界。这里只有一页索引，想看三级树可在 [tree_and_cache_test](../tests/engine_tests.cpp#L189) 里打断点。

```bash
q='SELECT name FROM student WHERE score=86; SELECT name FROM student WHERE score=86;'
"$bin" --db "$db" --stats --pages 1 -c "$q"
"$bin" --db "$db" --stats --pages 64 -c "$q"
```

这两次运行都返回两次 Alice。容量 1 页时实测为 4 次命中、6 次缺页、5 次淘汰。容量 64 页时为 7 次命中、3 次缺页、0 次淘汰。

[BufferPool::read](../src/buffer_pool.cpp#L35) 依据文件名和页号查找，命中即移到链表头。看 [remember](../src/buffer_pool.cpp#L53) 如何在容量不足时淘汰尾部。每次启动程序都有独立的缓存，上面每条命令内部的两次查询共享缓存。统计按整次提交汇总，miss 只说明需要向文件系统取页，操作系统仍可能命中自己的缓存。

## 45–60 分钟 · 追踪一次转账

运行[转账脚本](../examples/transactions.sql)，再做[双终端实验](transactions.md)。先在 [begin](../src/transaction.cpp#L88) 记下钱包的表版本，再让第二个会话修改余额。第一个会话的查询仍从自己的目录读到旧值。停在 [commit](../src/transaction.cpp#L101)，比较 `current[name]` 和 `tx->snapshot[name]`，再进入 [merge](../src/mvcc.cpp) 看被修改的旧行版本是否还存在。

接下来单步跟进一次成功提交，观察 [wal::commit](../src/wal.cpp#L278) 里 pending 何时改名为 wal。试着回答一个问题。如果两个表只替换了一个，为什么重启后不会重复扣款？用 [recovery](../tests/transaction_tests.cpp#L217) 的四个崩溃点核对答案。

## 60–75 分钟 · 为什么 Dora 的选课数是 0

用 [setup.sql](../examples/setup.sql) 初始化新库，再运行 [reports.sql](../examples/reports.sql)。

```bash
reports=$(mktemp -d)
./build/minimaxdb --db "$reports" < examples/setup.sql
./build/minimaxdb --db "$reports" --plan < examples/reports.sql
```

第三条查询的关键路径为 `LeftJoin → GroupAggregate → Sort → Project`。

1. 在 [NestedLoopJoin](../src/operators.cpp#L52) 的 `unmatched_` 分支停下。Dora 没有匹配的选课，右侧两列补 NULL。分别把 `AND e.course='Systems'` 加在 ON 条件末尾、把 `WHERE e.course='Systems'` 放在 GROUP BY 前，观察哪一种写法会保留没有选这门课的学生。
2. [Grouping::bind](../src/aggregate.cpp#L84) 给组键和聚合函数分配位置。第三条语句的内部行依次保存学号、姓名和计数。输出只取后两列。
3. [GroupAggregate](../src/aggregate.cpp#L43) 从输入逐行更新每个组的 State。把 `COUNT(e.course)` 改为 `COUNT(*)` 再运行一次。Dora 的结果从 0 变为 1，因为连接已经输出了补空的一行。
4. 第二条查询中 `HAVING COUNT(*) >= 1` 用到的计数没有出现在 SELECT 中。观察 [Grouping::apply](../src/aggregate.cpp#L137) 如何先过滤分组，再排序和投影。
5. 对照 [reporting_test](../tests/engine_tests.cpp#L79) 验证空集、重复值、64 位求和和跨表写入失败时的行为。

## 改代码时从哪里开始

| 想验证的行为 | 先看实现 | 对照测试 |
| --- | --- | --- |
| 更新到一半溢出，原来的数据还在吗 | [assignment](../src/binder.cpp#L181) 和 [rewrite](../src/storage.cpp#L187) | [mutation_test](../tests/engine_tests.cpp#L128) |
| 打开索引或换连接算法后会少行吗 | [plan_sources](../src/planner.cpp#L104) | [index_test](../tests/engine_tests.cpp#L152) |
| 重复键跨越多个叶页时能找全吗 | [search](../src/btree.cpp#L69) | [tree_and_cache_test](../tests/engine_tests.cpp#L189) |
| 老版本的文件怎么读 | [record::decode](../src/record.cpp#L81) | [legacy_test](../tests/engine_tests.cpp#L208) |

需要逐行调试时用 `cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug` 和 `cmake --build build-debug -j 4`。将调试程序设为 `build-debug/minimaxdb`，工作目录设为仓库根目录，参数中的 `--db` 使用 `echo "$db"` 打印的目录。复现上面 86 分的索引查询时，建议的断点路线是 `query → plan_sources → BPlusTree::search → Cursor::next → record::decode`。

## 自测 · 能否独立说明这三个结果

| 先预测 | 到哪里验证 | 核对答案 |
| --- | --- | --- |
| 查询一张空表的未知列会报错吗？ | [resolve](../src/binder.cpp#L22) 和 [错误测试](../tests/engine_tests.cpp#L228) | 会。绑定列名时就能发现错误，无须先读出一行 |
| 同一行先被改动再被改回，旧事务能直接覆盖吗？ | [merge](../src/mvcc.cpp#L123) 和 [事务测试](../tests/transaction_tests.cpp) | 不能。值相同，旧行版本号已经失效 |
| 没选课的学生用 `COUNT(*)` 和 `COUNT(e.course)` 各得多少？ | [聚合测试](../tests/engine_tests.cpp#L79) | 分别为 1 和 0。前者计入补空行，后者跳过 NULL |

完成一次自己的修改后，在仓库根目录运行 `cmake --build build -j 4` 和 `ctest --test-dir build --output-on-failure`。三个测试组分别覆盖事务、引擎和命令行。
