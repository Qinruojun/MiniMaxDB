# Hyrise 的原始词法规则按 C 的进制读取整数，且部分错误返回 EOF。
# 只调整构建目录中的副本，避免 010 变成 8 或非法字符截断一条写入语句。
set(lexer_path "${hyrise_SOURCE_DIR}/src/parser/flex_lexer.cpp")
file(READ "${lexer_path}" lexer)
string(REPLACE "strtoll(yytext, nullptr, 0)" "strtoll(yytext, nullptr, 10)" lexer "${lexer}")
# 此版本的 Bison 将外部 token 257 映射为未定义符号。
string(REGEX REPLACE "\\{ fprintf\\(stderr, \"\\[SQL-Lexer-Error\\] [^\n]+; return 0; \\}"
    "{ return 257; }" lexer "${lexer}")
string(REGEX REPLACE "return fprintf\\(stderr, \"\\[SQL-Lexer-Error\\] Integer [^\n]+;\n    return 0;"
    "return 257;" lexer "${lexer}")
set(patched_path "${CMAKE_CURRENT_BINARY_DIR}/flex_lexer.cpp")
file(GENERATE OUTPUT "${patched_path}" CONTENT "${lexer}")
list(REMOVE_ITEM parser_sources "${lexer_path}")
list(APPEND parser_sources "${patched_path}")
