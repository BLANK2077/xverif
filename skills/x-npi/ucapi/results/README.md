# UCAPI probe evidence

这些文件来自 2026-12-02 的独立 C++ UCAPI probe，不是手写摘要：

- `condition-edge.txt`：condition 原生对象树输出；17 个 gap-bearing group，
  direct arms 合计 29/52，missing 23。
- `functional-large.txt`：`large_summary` functional cross 组合
  `[modes_1|active_LOAD]`、`[modes_2|active_EXECUTE]`、
  `[modes_3|active_EXECUTE]`。
- `functional-complex.txt`：`modinfo_complex` variant/instance/cp/cross 树，
  包含 traffic/response 的 15/19、13/23 与两个 instance。
- `timings.txt`：large functional 原生遍历、session open、ref locator 等计时。

复现命令与 API 结论见 [../SKILL.md](../SKILL.md)。
