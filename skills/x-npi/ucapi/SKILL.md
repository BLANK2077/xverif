---
name: x-npi-ucapi
description: 当需要通过 Synopsys UCAPI/C++ 直接读取 VCS/Verdi coverage VDB、验证 condition/FSM/toggle/functional 对象树、检查 strict exclusion 或构建 xcov UCAPI 后端 probe 时使用。适合大批量、重复查询和排除语义验证；普通 Python pynpi 波形/协议分析仍使用上层 x-npi。
---

# x-npi UCAPI

这个目录是 x-npi 下的 **UCAPI/C++ coverage probe 独立子技能**。xcov 的默认
`XVERIF_XCOV_BACKEND=ucapi` 就是这条 C++ 直读路径；x-npi 的 Python URG helper 是离线脚本路径，
两者不要混用。它不再通过 URG
summary/text 或 Python pynpi 全树扫描读取 coverage，而是直接打开 VDB，用
`libucapi.so` 的对象树读取 coverage、exclusion 和 EL 状态。

## 优势

1. **速度**：同一 VDB、同一请求集实测：
   - 小 fixture 查询约 **0.08s vs URG 1.0s**（约 12x，冷启动约 20x）；
   - `large_summary` 约 **2.2s vs 3.6s**（约 1.6x 热、3.4x 冷）；
   - export 小 fixture 约 10–25x，`large_summary` functional 约 3.5x。
   原因是不生成/解析 URG report，直接读取 VDB。
2. **原生对象语义**：`covdb_get_object_type` 可区分
   `CondSpecDefault/ExprMonitored`、`FsmState/FsmTransition`、
   `LineStatement/LineBasicBlock`、`TglNode/TglVector`、
   `CoverPointCovDef/Inst`、`CrossPointCovDef/Inst`，避免用名称字符串猜类型。
3. **正确的 condition/FSM/toggle**：
   - condition 原生树：edge fixture **17 个 gap-bearing group、23 gaps、0 unattributed**；
   - FSM 分数只按 transitions，gap 清单包含 states；
   - toggle 用 `TGLBIT_NAME`/`select_string` 固定 signal+bit，按 signal 输出
     `missing_edges`。
4. **strict 可验证**：`covdb_qualified_configure(design, covdbExcludeMode, "strict")`
   真正生效；`covdb_save_attempted_file` 可检测 covered attempted 对象，避免
   strict→EL→default 的二次加载旁路。
5. **functional 语义可复核**：variant→instance→coverpoint/cross 遍历可做
   weighted union、zero-weight 过滤、cross `covdbComponents` 组合身份，以及
   每个 Coverage Instance 的 score。
6. **EL 可操作**：`covdb_save_exclude_file`/`covdb_load_exclude_file` 原生保存/加载；
   loaded EL 的 reason 不能从 UCAPI 查询，需保留 source EL 或解析文本，这是已知边界。

## 关键 API 结论

| 需求 | 正确做法 | 不要做 |
|---|---|---|
| 非 FSM deep 聚合 | metric-qualified region + `covdbDeepCovered/DeepCoverable` | 把 instance handle 当 deep region |
| FSM 计分 | `covdb_get_object_type == FsmTransitionObject` 求和 | 用 `covdbDeep*`（含 states）或名称 `transitions` |
| condition group | `CondSpecDefault/ExprMonitored` 节点，direct cross arms | 把父 group deep 计数与子 group 相加 |
| cross 组合身份 | `covdb_iterate(bin, covdbComponents)` 的 name/low/high 或 child `covdbName` | 只用父 bin 名 `missing`/`auto` |
| toggle edge | edge `TGLBIT_NAME` + bit `select_string` | 去掉 bit 后做 parent 子串匹配 |
| strict | `covdb_qualified_configure(design, covdbExcludeMode, "strict")` | 全局 `covdb_configure`（load 后 no-op） |
| loaded EL reason | 解析 EL `ANNOTATION` 或保留 source EL | 期待 `covdb_get_annotation` 在 load 后返回 |

## 构建与运行

`probe_functional.cpp` 直接链接 UCAPI 头文件/lib：

```bash
VCS_HOME=${VCS_HOME:?}
g++ -std=c++17 -O2 -I"$VCS_HOME/linux64/include" \
  -o build/ucapi_probe skills/x-npi/ucapi/probe_functional.cpp \
  -L"$VCS_HOME/linux64/lib" -lucapi -Wl,-rpath,"$VCS_HOME/linux64/lib" \
  -ldl -lpthread
```

`probe_traversal.cpp` 复用 xcov 的 loader 对象，需先构建 xcov：

```bash
make -C xcov -j8
g++ -std=c++17 -O2 -Ixcov/src -I"${VCS_HOME}/linux64/include" \
  -o build/ucapi_traversal skills/x-npi/ucapi/probe_traversal.cpp \
  xcov/build/src/coverage/ucapi_loader.o xcov/build/src/core/errors.o \
  -L"${VCS_HOME}/linux64/lib" -lucapi -Wl,-rpath,"${VCS_HOME}/linux64/lib" \
  -ldl -lpthread
```

先确认 VDB 版本由 fixture 的 `current.json` 决定，不要按目录名猜：

```bash
build/ucapi_probe dumpfunc <vdb>
build/ucapi_probe funcagg  <vdb>
build/ucapi_traversal metrics <vdb>
build/ucapi_traversal cond <vdb> 'route_matrix.u_only.g_lane[0].u_leaf'
build/ucapi_traversal tgl  <vdb> 'route_matrix.u_only.g_lane[0].u_leaf'
```

最终本次审计的原始证据在 [results/](results/)：

- [condition-edge.txt](results/condition-edge.txt)
- [functional-large.txt](results/functional-large.txt)
- [functional-complex.txt](results/functional-complex.txt)
- [timings.txt](results/timings.txt)

## 何时不用

- 只有 Python pynpi 环境、没有 UCAPI/Verdi runtime 时，使用上层 x-npi 的 pynpi/URG 路径。
- 只需要一次 URG summary、不想维护 C++ 二进制时，URG 更简单。
- EL 的 reason 需要跨机器移动、source EL 不存在时，不能依赖本 probe 的路径回灌；
  应保留 EL sidecar/原始文件。
- 不要把这个子技能当作 xdebug 实时 active-driver 工具；那是 xdebug/C++ NPI 的职责。

## 事实边界

- 仓库不内嵌、不分发 UCAPI 头文件或 `libucapi.so`；需要本机 VCS/Verdi 安装。
- `covdb_get_exclusions()` 在 X-2025.06-SP1 上返回退化/自引用容器树，不能当 EL reader。
- `covdb_get_annotation`/`durable` 在 loaded EL 上不暴露 reason；只能解析 EL 文本或保留 source path。
- functional group 的 covered/coverable 多 instance 语义需按 URG Group Summary union
  或显式产品合同处理，不能直接取第一个 instance 或求和。
- `covdbDeep*` 只对非 FSM metric 与 qualified region 等价；FSM 必须 transitions-only。
