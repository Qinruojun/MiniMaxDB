# 验证记录与演示流程

首版验证环境为 Windows 的 WSL Ubuntu 22.04，GCC 11.4.0，CMake 3.22.1，C++17，Release 构建。CTest 的 engine 和 cli 两组测试均已通过。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j 4
ctest --test-dir build --output-on-failure
bash examples/demo.sh
```

## 自动验证

| 覆盖点 | 实际检查 | 结果 |
| --- | --- | --- |
| 解析 | 从建表、插入和查询脚本打印 AST，检查只解析时不会创建表文件 | 通过 |
| 跨页存储 | 用 C++ 接口写入 11 行，每行 1006 字节。重开后逐行核对，文件共 4 页、16384 字节 | 通过 |
| 持久化 | 一个进程建表写入，另一个进程从同一目录执行查询，逐行对照预期输出 | 通过 |
| 过滤与投影 | 测试 INT 上下界、负数、中文、空字符串、字符串内分号、前导零、布尔组合及空结果 | 通过 |
| 连接与排序 | 核对空右表、自连接、两侧重复键的 4 条结果、多列升降序和按未投影列排序 | 通过 |
| 拒绝错误输入 | 检查歧义列、未知列、重复列、类型错误、过长字符串、整数溢出和非法字符，核对失败写入后的行数 | 通过 |
| 文件异常 | 将测试表截短 1 字节，重新打开时必须报告不完整页 | 通过 |

[引擎测试](../tests/engine_tests.cpp) 直接调用 C++ 接口。[命令行测试](../tests/cli.sh) 调用编译出的程序，使用临时目录隔离每次运行，验证进程退出码和输出内容。

## 五分钟内的演示顺序

| 时间 | 演示内容 |
| --- | --- |
| 0:00–0:40 | 用 `./build/minimaxdb --ast < examples/setup.sql` 展示表结构和插入语法树 |
| 0:40–1:30 | 在 Bash 中执行 `db=$(mktemp -d)`，再运行 `./build/minimaxdb --db "$db" < examples/setup.sql` 和 `ls -l "$db"`，说明每个文件包含一个表头页和一个数据页 |
| 1:30–2:30 | 执行 `./build/minimaxdb --db "$db" < examples/query.sql`，说明新进程读到了数据，演示按成绩过滤及排序 |
| 2:30–3:40 | 结合最后一条查询解释 Alice 为什么出现两次、Bob 为什么被过滤、Dora 为什么没有连接结果 |
| 3:40–4:15 | 执行 `./build/minimaxdb --db "$db" -c "SELECT missing FROM student;"`，展示绑定阶段的报错 |
| 4:15–4:45 | 运行 CTest，说明跨页验证、当前适用范围和后续优化方向 |

以上为功能验证。这里的行数和页数用于核对正确性，未进行吞吐量或延迟基准测量。
