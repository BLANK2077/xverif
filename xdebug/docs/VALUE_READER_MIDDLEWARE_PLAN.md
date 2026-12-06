# 取值中间件（SignalValueReader）设计与可行性报告

> 状态：已实施（S0–S4 与 S5 收口已落地；1.0.7 修复扫描性能回归，见 `VALUE_READER_EXECUTION_PLAN.md` 与 `doc/agents/xdebug/log.md`）
> 范围：`xdebug` 全部波形取值路径
> 关联：`xdebug/docs/XDEBUG_TIME_HANDLING_REVIEW_AND_TEST_MATRIX.md`、`CLOCK_SAMPLING_BREAKING_MIGRATION_PLAN.md`

---

## 目录

1. [摘要与结论](#1-摘要与结论)
2. [背景与目标](#2-背景与目标)
3. [可行性调查（实测）](#3-可行性调查实测)
4. [机制设计](#4-机制设计)
5. [典型流程](#5-典型流程)
6. [与现有代码的映射](#6-与现有代码的映射)
7. [接口与契约](#7-接口与契约)
8. [执行计划](#8-执行计划)
9. [验证](#9-验证)
10. [风险登记](#10-风险登记)
11. [已知既有缺陷](#11-已知既有缺陷顺带发现)
12. [未验证项](#12-未验证项)
13. [已确认决策](#13-已确认决策)
14. [证据与产物索引](#14-证据与产物索引)

---

## 1. 摘要与结论

把 xdebug 里所有"从 FSDB 读一个值"的路径收敛到一个中间件 `SignalValueReader`，支持 per-signal 时间偏移，**不做值缓存、不用批量 `vec_value_at`**。

6 项实测调查的总结论：

| 调查 | 判定 | 关键数字 |
|---|---|---|
| NPI 语义 | 可行，但有三处反直觉 | `goto_time` 恒返回 1；边沿是电平；`vct_value` 返回共享缓冲 |
| 时钟偏移 | 可行，应自建边沿数组 | 708 次探测 0 mismatch；0.4 µs/沿 |
| 原型对拍 | 可行，语义已跑通 | 520 组随机用例 0 失败 |
| 性能 | 可行，需自适应策略 | 拐点 k≈4–5（每 cell 跨过的变化数） |
| 随机访问 | 可行，乱序代价小 | 反向 `goto_time` 仅 +3%；池化 18× |
| 源码搬迁 | 纯机械可行 | `.o` 哈希一致，191/191 TU 通过 |

**必须按实测修正的 9 处设计**（详见 §3.8）：

| # | 修正 |
|---|---|
| F1 | 默认策略为 **A（每 cell `goto_time`）**；多游标只在 k ≲ 4–5 时启用且必须带回退保护 |
| F2 | `before_first` 用 `vc_time > r` 判定，不能靠返回码 |
| F3 | `r` 必须用**有符号**计算，否则无符号回绕会静默饱和到末尾 |
| F4 | 推进到"最后一个 ≤ r"，不是"第一个 ≥ r"；同一时间戳取最后一条 VC |
| F5 | `vct_value` 返回进程级共享缓冲，**必须立即拷贝**；格式用 `vct_value_format` |
| F6 | EdgeIndex 自建排序数组 + 二分；默认 level1 语义；按沿 rank 不按周期；越界显式返回 |
| F7 | `path → handle` 必须缓存（每次 `sig_by_name` 约 1 µs，会盖过取值开销） |
| F8 | 冷启动必须预热（首遍 5–22 ms，存在惰性解压） |
| F9 | S0 范围：46 行 include / 39 文件；Makefile 7 行 12 处；`server↔export` 环不在本期 |

---

## 2. 背景与目标

### 2.1 现状问题

1. **取值入口分散**：63 个调用点分布在 6 个文件，直接调 NPI 的有 33 处，绕过现有 `fsdb_value_reader` 的 10 处。
2. **两套边沿语义并存**：`ClockEdgeCursor` 用 NPI 电平语义，`ClockSampleScanner` 用跳变比较；同一 `clk_x` 信号上前者 3 个沿、后者 1 个沿。
3. **重复定位**：`prev_before` 每步重做 `goto_time`；`read_current` 用单元素 `vec_value_at`（比标量慢 8.5×）。
4. **无 per-signal 偏移**：所有信号共享同一个采样时刻。
5. **include 方向倒挂**：`waveform/common/clock_sampling.cpp:6` include 了 `waveform/server/fsdb_scan_utils.h`。

### 2.2 目标

1. 所有"读一个值"的路径只有一个入口。
2. 每个信号可有独立时间偏移，且**偏移不改变锚点时间轴**。
3. 单调访问与随机访问同一套接口，调用者无感知。
4. 默认（无偏移）行为与现状**逐字节一致**。
5. 证据可回溯：每个值能回答"它在哪个原始时刻被读到"。

### 2.3 非目标

| 不做 | 原因 |
|---|---|
| 值缓存 / 按拍缓存 / 全窗口 dump | 实测边际收益低，且引入驱逐与预算复杂度 |
| 批量 `npi_fsdb_sig_hdl_vec_value_at` | 实测比标量慢 8.5×（160.4 vs 18.8 µs） |
| 把判沿/分组搬进中间件 | 会改 `events[].time`、事务时间、`stream.cycle`，属 breaking |
| 改 AXI/Stream 状态机 | 锚点不变，状态机不受影响 |
| 改 `analysis_repository` | 那是协议分析结果缓存，与取值无关 |

### 2.4 术语

| 术语 | 含义 |
|---|---|
| 逻辑时间 `t` | 锚点时间：用户请求时刻、事件时刻、时钟沿时刻 |
| 取值时刻 `r` | 中间件实际用于读取波形的时间，`r = R(t, δ)` |
| 值变化时刻 `c` | FSDB 中该信号最后一次值变，`c ≤ r` |
| `origin_time` | 上报给调用者的 `r`（仅 δ≠0 时输出） |
| 锚点 | 由上层产生的时间点序列 |

---

## 3. 可行性调查（实测）

环境：Verdi/NPI `X-2025.06-SP1`，FSDB 6.3/1ps，g++ 8.5.0。
全部结论来自实跑；产物见 §14。

### 3.1 NPI 语义

| API | 实测语义 | 影响 |
|---|---|---|
| `goto_time(q)` | **floor**：落在最后一个 `≤ q` 的 VC | 取值语义 = 保持值 |
| `goto_time(q)` 越界 | 早于首 VC → **clamp 到首 VC**（`t > q`）；晚于末 VC → clamp 到末 VC；**都返回 1** | 不能靠返回码判越界 |
| `vct_value/vct_time` 未定位 | 返回 0，且**不动输出参数** | 未定位时不能读 |
| `goto_*_edge` | **电平检查**，不是跳变：初始值算边沿；`x→1` 算 posedge；`→x/→z` 不枚举；多位信号永不匹配 | 与"跳变沿"语义不同 |
| `goto_time_edge(q)` | 先 `goto_time(q)`，不匹配**只向回扫**；`q` 早于首 VC 时可能返回 `t > q` | "t 之后的下一个沿"需 `goto_time` + `goto_next_edge` |
| 失败后游标 | 停在首/末 VC，**不是原位** | 失败必须重新定位 |
| `vct_value` 字符串 | **进程级共享缓冲区**，读 B 会覆盖 A 的指针内容 | 必须立即拷贝 |

容量与成本：

```
创建 64 / 1024 / 4096 个 VCT：0.057 / 0.272 / 1.223 ms
65536 个仍成功，RSS +9.7 MB —— 未找到硬上限
多句柄完全独立：只推进首尾，其余 4094/4096 位置不变
冷启动：打开后第一轮定位 5–22 ms，之后 0.83 µs/次
goto_next：0.06–0.12 µs/步；goto_time：1.1–4.6 µs/次
```

聚合根：

- 数组根/结构根可建 VCT、可 `goto_time`；值是花括号成员列表 `{m0,m1,...}`
- `npiFsdbSigRangeSize` 不可信（结构体 `pd` 实际 32 bit 却报 1）

### 3.2 时钟偏移

边沿物化：

```
稳态扫描 0.32–0.41 µs/沿（约 2.5 M 沿/s）
1000 沿 ≈ 0.39 ms；10 万沿 44.2 ms；30 万沿 155.6 ms
±512 外延：前向 203–228 µs，后向 196–209 µs
30 万沿内存 ≈ 2.4 MB
```

自建数组 vs NPI 查询：

- **708 次探测 0 mismatch**，前提是语义取 **level1（VC 值 == 1）且含 t0 初始 VC**
- 对齐规则 = `upper_bound(edges, t) − 1`
- 差异只在语义不同处：`clk_x` 上 NPI 认 `x→1` 为 posedge，strict 不认

越界代价不对称：

```
向量：O(1) 下标检查
NPI：逐点走到底，K=150001 时 70 ms（∝ 可走步数而非 K）
```

gated clock（关键）：

```
构造：posedge 95ns → 360ns 停顿，gap = 26.5 个周期
按沿 rank：9 → 10，差 1 拍
按时间/周期换算：26.5 拍，误差 25.5
```

→ **必须按沿 rank，禁止 `(t − t0) / period`。**

X/Z 与双沿：

- `clk_x`：`level1_edges=3`、`strict_edges=1`
- NPI 语义：进入 1 即 posedge，进入 0 即 negedge；`1→x` 不算 negedge
- 单信号同一时间戳不会有两沿（零宽脉冲被丢弃）；跨信号同一时间戳可以有两沿，**不能按时间戳去重**

### 3.3 原型对拍

```
SVA fixture：200/200（seed 7 再 200/200）
APB fixture：60/60（seed 7 再 60/60）
合计 520 组随机 (信号, 锚点, δ)：逐值 / 逐 origin / 逐 status 全一致
专项：dual-entry 60、乱序 seek 83、before-first 7、重复时间戳 24、cycle 边界 17、bench 3200 cells —— 全绿
负向对照（预期失败）：naive advance 121/200、naive before-first 147/200
```

原型踩到的坑（均会导致静默错值）：

1. **负偏移在无符号 `npiFsdbTime` 上回绕** → `goto_time` 静默饱和到 last
2. `goto_time` 是 floor，不是 ceiling
3. `goto_next` 无 peek：`while(pos <= r) next` 会越过，需要回退或记录
4. 同一时间戳可有多条 VC：`goto_time(t)` 取最后一条
5. `vct_value` 必须用 `vct_value_format` 的自然格式；强设 BinStr 对 string 信号返回 0
6. `goto_next` 越过 last 返回 0 但游标停在 last
7. aggregate 返回复合文本（`prdata` 的 16 成员约 2KB）
8. Cycle 的 `K=0` 是"最近上升沿"，不是锚点本身

池化收益：VCT 创建次数从 2580/803 降到 8。

### 3.4 性能

三种策略：

| 策略 | 做法 | 适用 |
|---|---|---|
| **A** | 每信号 1 个 VCT，每 cell `goto_time` | 任意顺序都稳 |
| **B** | 每 `(信号, δ)` 1 个 VCT，单调 `goto_next` | 单调且 k 小 |
| **C** | 共享 1 个 VCT + 队列缓冲 | 同信号多偏移 |

`k` = 每个 cell 平均跨过的变化数。

主结果（AXI fixture，无偏移，稳态中位数，µs/cell）：

| 信号×锚点 | A | B | C |
|---|---:|---:|---:|
| 8×500 | **0.85** | 7.01 | 29.75 |
| 8×5000 | 0.90 | 1.09 | 2.68 |
| 32×500 | **0.60** | 1.54 | 8.68 |
| 32×5000 | 0.83 | **0.70** | 1.00 |
| 128×500 | 0.68 | **0.52** | 2.69 |
| 128×5000 | 0.67 | **0.37** | **0.31** |

拐点：

```
k≈33 / 14 → A 快 3–8× / 2–3×
k≈3.7 / 5.1 → 打平
k≈3.2 / 0.9 → B 快 1.5–2×
```

同信号多偏移：

```
N=8 ：A 315 / C 122 ms
N=16：A 488 / B 647 / C 81 ms   ← C 唯一决定性胜出的场景
```

乱序：

```
朴素 B：194.7 µs/cell（比 A 慢约 200×）
B + "回退即转 goto_time"保护：1.06–1.80 µs/cell，与 A 持平
```

原语成本：

```
goto_time 0.66–0.83 µs（与跨越变化数无关）
goto_next 0.089 µs / goto_prev 0.102 µs
vct_value：1-bit 0.06 / 8-bit 0.19 / 1024-bit 1.67–1.72 µs
create+release 0.24 µs/对
sig_by_name 1.03 µs  ← 每 cell 解析名字会盖过一切
首遍遍历有惰性解压：rdata 首遍 23.6 ms vs 热 1.17 ms
```

### 3.5 随机访问

```
goto_time 正向 404.7 ns / 反向 415.9 ns / 随机 451.2 ns —— 方向代价平坦
value.at 池：升序 0.850 µs/点、乱序 0.947 µs/点（+11.4%），仍比 one-shot 快 16.5×
one-shot：15.56 µs/点
乱序回退次数 2112/4096 ≈ M*(N-1)/2
```

真正的浪费不在乱序：

| 问题 | 实测 | 位置 |
|---|---|---|
| `read_current` 用单元素 `vec_value_at` | 160.4 µs vs 标量 18.8 µs | `clock_sampling.cpp:214` |
| `prev_before` 每步重做 `goto_time` | 511 次/92 µs vs 257 次/23 µs | `fsdb_scan_utils.cpp:91-101` |
| `@±Kcycle` 是 O(K) 逐边步进 | K=1/10/100 → 2.3/6.3/39.8 µs | `context.cpp:190-213` |

排序要求：

- 必须内部排序：`value.at` 的 `times`（唯一多时间点 action）
- 不能排序：`trace.active_driver_chain` / `trace.x_origin`（时间单调不增，池必须支持反向）
- 单点 action（`verify.conditions`、`expr.eval_at`、`trace.active_driver`）：池几乎零收益

### 3.6 源码搬迁

机械可行：

```
4 文件搬到 src/waveform/io/：内容零改动
新旧位置 .o 的 SHA-256 完全一致
影子树 191/191 个 .cpp 语法检查通过（基线也是 191/191）
make -n all：416 条命令、0 错误
最小 TU 只 include 新路径即可链接运行，0 个 server 符号
```

依赖闭包：NPI + `core/value/logic_value.h` + `third_party/json.hpp`（需要 `-isystem third_party`）。

实际改动面：

| 项 | 数量 |
|---|---|
| include 行 | **46 行 / 39 文件**（44 行路径限定 + `server_internal.h:3,4` 两行同目录） |
| Makefile | **7 行 / 12 处**（2 个源 + 5 个单测链接行） |
| 不要改 | `waveform_exporter.cpp:5`（不是 fsdb 头） |

环：

- 文件级 `#include` 图本来 0 个环
- 搬走两个 fsdb 头可切断 server↔analyzer/common 的回边
- **`server ↔ export` 环仍在**：`value_scope.cpp:2` → `waveform_exporter.h`；`waveform_exporter.cpp:5` → `server_internal.h`。删后者会缺 `format_time`/`read_signal_changes`，**超出本期范围**
- `{ahb,apb,axi,cache,common,event,stream}` 7 目录自成一环，与本次无关

CI：无阻塞。唯一相关静态契约是 `logic_value.h` 必须以 `core/value/logic_value.h` 形式 include。

### 3.7 调查结论

六项全部可行。真正需要改变设计的是 §3.8 的 9 条；其中 F1（默认策略）与 F3（有符号偏移）**不修正会直接产生错误结果或 200× 性能退化**。

### 3.8 设计修正（F1–F9）

| # | 修正 | 依据 |
|---|---|---|
| F1 | 默认 A；B 条件启用（k ≲ 4–5 + 回退保护）；C 仅 N≥8 | 性能矩阵 |
| F2 | `before_first` 用 `vc_time > r` | NPI 语义 |
| F3 | `r` 有符号；负偏移先判范围 | 原型负向对照 |
| F4 | 推进到"最后一个 ≤ r"；同刻取最后一条 | 原型 |
| F5 | 取值立即拷贝；用自然格式 | NPI 语义 |
| F6 | 自建边沿数组 + 二分；level1；按 rank；显式越界 | 时钟偏移调查 |
| F7 | 句柄缓存 | 原语成本 |
| F8 | 冷启动预热 | 冷启动实测 |
| F9 | S0 范围修正 | 搬迁调查 |

---

## 4. 机制设计

### 4.1 总体架构

```
┌──────────────────────────────────────────────────────────────────┐
│ 上层逻辑层（完全不感知偏移）                                        │
│  event 表达式求值 · APB/AXI/stream 解码 · verify 条件 · list 导出   │
└───────────────────────────▲──────────────────────────────────────┘
                            │ Row{ time=t, cells[{value, origin_time, status}] }
┌───────────────────────────┴──────────────────────────────────────┐
│ SignalValueReader（门面）                                          │
│  ┌────────────────┐  ┌────────────────┐  ┌───────────────────┐   │
│  │ OffsetResolver │  │  CursorPool    │  │ ValueFormatter    │   │
│  │ Cycle / Time   │  │ (path,δ) → VCT │  │ binstr/hex/dec    │   │
│  └───────┬────────┘  └───────┬────────┘  └───────────────────┘   │
│  ┌───────▼────────┐  ┌───────▼────────┐                          │
│  │  EdgeIndex     │  │ SignalHandles  │                          │
│  │ 每 clock 边沿表 │  │ path→handle    │                          │
│  └───────┬────────┘  └───────┬────────┘                          │
└──────────┼───────────────────┼───────────────────────────────────┘
           │                   │
┌──────────▼───────────────────▼───────────────────────────────────┐
│ NPI：create_vct / goto_time / goto_next / goto_prev / vct_value    │
└──────────────────────────────────────────────────────────────────┘
```

组件职责：

| 组件 | 负责 | 不负责 |
|---|---|---|
| `OffsetResolver` | `(t, Offset) → r`；单位换算；范围检查 | 不产生锚点、不判数据信号沿 |
| `EdgeIndex` | 每 clock 边沿数组；`index_of(t)`；`edge_time(i)`；gap 标记 | 不读数据信号 |
| `CursorPool` | `(path, offset_key) → VCT`；懒创建；advance/seek/value | 不做时间换算 |
| `SignalHandles` | `path → handle`；宽度；聚合根判定（**必须缓存**） | 不读值 |
| `ValueFormatter` | 原始串 → 规范值；`logic_value` 归一化 | 不做真值语义 |
| `SignalValueReader` | 编排；状态码；deadline；证据字段 | 不做条件求值 |

依赖方向：

```
core/  ←  waveform/io/  ←  waveform/{common, server, ahb, apb, axi, stream, event, export}
                        ←  engine/service/actions/**
                        ←  combined/
```

硬约束：

- `waveform/io/` 只能依赖 `core/`
- `waveform/io/` 不得 include `waveform/common/time_spec.h`（否则成环）
- 时间换算只能走 `xdebug_core::convert_time`（合同测试禁止直接调 `npi_fsdb_convert_time_in/out`）

### 4.2 时间模型

```
        锚点 t ──────────────► 逻辑时间轴（上层可见）
          │ R(t, δ)
          ▼
      取值时刻 r ────────────► 实际读取波形用的时间
          │ 最后一次值变
          ▼
      变化时刻 c ≤ r ────────► 值的真实来源
```

| 名称 | 含义 | 是否新增 |
|---|---|---|
| `time` | 逻辑时间 / 采样边沿（现有语义，保持不动） | 否 |
| `origin_time` | 取值时刻 `r`，仅 δ≠0 输出 | **新增** |
| `value_time`（既有，仅 trace） | 变化时刻 `c` | 否 |

> `origin_time` 是 `r`，不是 `c`，也不是 `time`。三者不得混用。

### 4.3 偏移模型

```cpp
struct Offset {
    enum class Unit { Cycle, Time };
    Unit unit = Unit::Cycle;
    long long cycles = 0;        // Cycle：拍数（可负）
    std::string duration;        // Time："5ns" / "-2ns"
    std::string clock;           // Cycle 必填
    EdgeKind edge = Posedge;     // Cycle 必填
};
```

**符号约定（D1）**：`δ > 0` 表示"取比锚点更晚的时刻"，`r = t + δ`。

> 例：锚点 100ns、周期 10ns、`δ = +2 拍` → `r = 120ns`。
> 表达"信号延迟 2 拍"需写 `-2`。

Cycle 解析细则：

1. 基准沿：`t` 恰在沿上取该沿，否则取 `≤ t` 的最后一个沿（`index_of`）
2. `K > 0`：基准之后第 K 个沿；`K < 0`：基准之前第 |K| 个沿
3. **gated clock 按沿计数**，不按周期换算（实测误差可达 25.5 拍）
4. 越界：低于首沿 → `not_found`；高于末沿 → `not_found`，**不静默 clamp**
5. 护栏：`|K| ≤ 512`（D5 只对 Cycle 生效）

Time 解析细则：

1. `r = t + Δ`，允许负值
2. **必须用有符号 64 位计算**，再与 `[file_min, file_max]` 比较
3. 越界：夹取并标 `clamped`
4. 护栏（D5）：**不设硬上限**
5. 提示（D6）：`unit == Time` **且** 请求中有 clock 上下文时，响应附 `discouraged: true`；无 clock 不提示

### 4.4 EdgeIndex

**实现方式（F6）**：自建排序时间数组 + 二分，不用 NPI edge 游标做批量定位。

```
每个 (signal, edge_kind, semantics) 一份 chunked 数组（页 4096，页首时间 + 全局 rank）
edges[] = {t0, t1, ...}         // 物化窗口 [begin − Kmax·T, end + Kmax·T]
只在同一 clock 被两种语义同时引用时才建第二份（引用计数懒建）
index_of(t) = upper_bound(edges, t) − 1
edge_time(i) = edges[i]
```

| 对比 | 自建数组 | NPI `goto_time_edge` |
|---|---|---|
| 单次查询 | 二分 ≈ 19 步（30 万沿） | 1.1 µs（复用）/ 2.1 µs（新建） |
| 越界代价 | O(1) | **O(K) 逐点走**（K=150001 时 70 ms） |
| 语义 | 可显式声明 | 固定电平语义 |

语义必须显式声明：

| 语义 | 定义 | 与 NPI | 与现有 xdebug |
|---|---|---|---|
| `strict`（默认） | 仅 `0→1` / `1→0` 跳变；X/Z 不算 | 不一致（`clk_x` 上 3 vs 1 个沿） | 与 `ClockSampleScanner` 及 8 个扫描类 action 一致 |
| `level1` | VC 值 == 1 即 posedge，含初始值；`x→1` 算，`1→x` 不算 | 一致 | 与 `ClockEdgeCursor` / `@±Kcycle` 一致 |

**语义由 `ClockSampleSpec.edge_semantics` 显式选择**（见 §4.7），不再由各调用点各自隐式决定。

> 选 `strict` 为默认的理由：8 个扫描类 action（event / APB / AHB / AXI / stream / statistics / window.verify / handshake.inspect）已经全部是 strict，`level1` 只影响 `ClockPointSampler` 与 `@±Kcycle` 两处。默认 strict 让"多数派不动"，`level1` 保留为可选兼容模式。

成本与约束：

```
稳态物化 0.32–0.41 µs/沿；30 万沿 ≈ 155.6 ms；±512 外延 ≈ 0.2 ms/方向
30 万沿内存 ≈ 2.4 MB
按沿 rank 计数；EdgeIndex 记录 gap 区间
```

- 生命周期：per-request；同一 `(clock, kind)` 被多个条目引用时共享一份
- 它缓存的是**时序表**，不是信号值

### 4.5 CursorPool

```cpp
struct CursorKey { std::string path; std::string offset_key; };
// offset_key 规范化："cycle:top.clk:pos:+2" / "time:+5ns"

class CursorPool {
    std::map<CursorKey, OffsetCursor> cursors_;
    OffsetCursor& get(const std::string& path, const Offset&);
};
```

- **按 `(path, δ)` 建**：同一信号多个偏移需要各自独立位置；`offset` 不进 key 必然串列
- **懒创建**：首次访问才 `create_vct`
- **容量**：实测 1024 个句柄 0.27 ms；4096 个 1.2 ms；65536 个仍成功
- **独立性**：多句柄完全独立，`goto_time` 不影响其他句柄
- **生命周期**：per-request，析构统一 `release_vct`
- **不跨请求复用**

### 4.6 读取路径与策略选择

```cpp
Cell read_one(entry, t) {
    // F3：有符号计算，禁止无符号回绕
    int64 r = resolve_signed(t, entry.offset);

    Cursor& cur = pool.get(entry.path, entry.offset);   // F7：句柄已缓存
    if (!cur.valid()) return {status: signal_not_found};

    cur.prime();                                        // F8：预热

    // F2：越界靠 vc_time 比较，不靠返回码
    if (r < cur.first_change_time) return {status: before_first};

    if (r >= cur.pos) {
        // F4：推进到"最后一个 ≤ r"
        while (cur.pos <= r && cur.goto_next()) cur.remember_if_le(r);
    } else {
        cur.seek(r);                                    // 回退：goto_time
    }

    if (mode == Before && cur.pos == r) cur.goto_prev();

    // F5：立即拷贝（vct_value 返回进程级共享缓冲）
    return {value: format(cur.value_copy()), origin_time: r, status: ok};
}
```

策略选择（F1）：

```
k = 相邻两次取值之间该信号平均跨过的变化数
k ≲ 4–5  → B（多游标单调推进）
k ≳ 10   → A（每次 goto_time）
乱序锚点 → 立即退回 A（B 必须带"回退即转 seek"保护）
```

| 策略 | 每 cell 成本 | 适用 |
|---|---|---|
| A | 0.60–0.90 µs | 默认，任意顺序 |
| B | 0.37–7.01 µs（取决于 k） | 单调且 k 小 |
| C | 0.31–29.75 µs | 同信号多偏移 N≥8 |

### 4.7 采样点模型（三根轴）与 ReadMode

采样点由三根**正交**的轴共同决定，三者不可混为一谈：

| 轴 | 决定什么 | 现有实现 | 状态 |
|---|---|---|---|
| **位置轴** | 在哪个时刻取：上一个沿 / 请求时刻 / 下一个沿 | `find_previous_sample` / `requested_time` / `find_next_sample` | 设计正确 |
| **侧轴** | 在该时刻取"沿前值"还是"沿时值" | `read_before` vs `read_current`（`edge_sample_before`） | 设计正确，negedge 忽略 `sample_point` |
| **检测轴** | 什么算一个沿 | prev 用 level、next/mid 用 strict | **待统一，见下** |

#### 4.7.1 现有实现的错位

`ClockPointSampler::sample` 的三列各自找锚点：

```
before 列 ← find_previous_sample → previous_single_edge_sample → ClockEdgeCursor      → level
middle 列 ← requested_time       → 是否算沿由 is_target_edge_at → read_edge_at        → strict
after  列 ← find_next_sample     → next_single_edge_sample     → clock_edge_transition → strict
```

即 **before 列的锚点用 level 检测，middle/after 用 strict 检测**。

一个可直接观察的矛盾（`clk_x`，`x→1` 在 50ns）：

```
t = 50000 时：
  is_clock_edge_at(50000)      → strict → false  → target_edge_hit = false
  find_previous_sample(50000)  → level  → 50000 是 posedge → prev_point.sample_time = 50000
```

结果：`before` 列与 `middle` 列取同一个时刻 50000 的值，但 `target_edge_hit` 说"这里没有沿"。
同一个请求里，三列对"此处是否存在沿"给出两种答案。

该错位只在时钟出现 `X/Z`、或 `t0` 即高电平时显形；普通 0/1 时钟上 level 与 strict 完全一致（AXI fixture 上二者都是 301351 个沿），所以现有测试未暴露。

#### 4.7.2 统一方案

- `ClockSampleSpec` 新增字段 `edge_semantics`（默认 `strict`）
- 三列共用同一个 `EdgeIndex(semantics)`，锚点集合一致
- 位置轴与侧轴**保持不变**：三列结构、`read_before`/`read_current` 的选择、`missing_edge` 处理都不动
- `@±Kcycle` 从 level 改为 strict（唯一有意的行为变更，需 x/z 基线测试）

#### 4.7.3 ReadMode

| 模式 | 语义 | 实现 | 使用方 |
|---|---|---|---|
| `Current` | `≤ r` 的生效值 | `goto_time(r)` | `value.at`、`verify.conditions`、`expr.eval_at`、协议解码 |
| `Before` | `< r` 的最后一个值 | `goto_time(r)`，若 `pos==r` 再 `goto_prev` | `active_trace` 的"是否变化"判断 |

现有 `ClockValueReader::read_current` / `read_before` 即这两种模式，迁移后保留语义、统一入口。

#### 4.7.4 待确认

`sample_point` 在 **negedge 下被有意忽略**（`clock_sampling.cpp:140-147` 注释；`edge_sample_before` 要求 `edge != Negedge`）。若这是当初的刻意设计，应写死进文档；若属历史遗留，则与检测轴一并处理。

### 4.8 边界与状态码

| 场景 | 处理 | 状态 |
|---|---|---|
| `r < first_change` | 用 `vc_time > r` 判，不采信返回码 | `before_first` |
| `r > last_change` | 取最后值 | `ok` |
| `r` 超出 `[file_min, file_max]` | 夹取 | `clamped` |
| `K` 越界 | 返回状态，不 clamp | `not_found` |
| 信号不存在 | 不创建游标 | `signal_not_found` |
| 聚合根 | 复用现有判定 | `aggregate_root` |
| 聚合根值 | 返回 `{m0,m1,...}` 复合串 | `aggregate_value` |
| 同一时刻多条 VC | `goto_time(t)` 取最后一条；顺序推进停第一条 | `ok`（需文档声明） |
| 值含 X/Z | 原样返回字符串，不解释真值 | `ok` |
| 空值（无值变） | 与"首次变化前"同处理 | `before_first` |

> 缺值策略**不在中间件统一**：APB/AXI 丢弃整拍、Stream 补 `x`、Event 补 `0` 是各协议既有语义，保留在上层。

### 4.9 不变式

| # | 不变式 | 违反后果 |
|---|---|---|
| I1 | 每个逻辑 t 只产出一行 | AXI 重复建事务、stream cycle 漂移 |
| I2 | `r` 随 `t` 单调不减 | 游标反复回退，性能退化 |
| I3 | 锚点时间不偏移；时钟 δ=0 | 协议解码语义改变 |
| I4 | 同 path 多偏移各自独立游标 | 值串台 |
| I5 | δ≠0 时必带 `origin_time` | 证据不可回溯 |
| I6 | 每次推进检查 `request_deadline_checkpoint()` | 长扫描不可取消 |
| I7 | 同一 `(path, δ)` 每请求只建一个游标 | 句柄泄漏 |
| I8 | `r` 的解析与游标推进共用同一 `OffsetResolver` | 不同 action 结果不一致 |

### 4.10 取消、并发、生命周期

- 单次 NPI 调用不可中断；可取消粒度是"每个值变步进"
- 在 `advance` 循环体、`seek` 前后、每行输出前调用 `request_deadline_checkpoint()`
- 超时后返回已完成部分 + `truncated`（沿用现有语义）
- 一个 reader 绑定一个 FSDB handle，不跨会话
- NPI 句柄是进程级状态；假设 engine 单线程串行执行 action。若并发，需每线程独立 reader（**待验证**）
- reader 与游标均 per-request

---

## 5. 典型流程

### 5.1 `value.at` + 时钟偏移

```
请求: { signal: "/top/data", time: "100ns",
        offset: { unit:"cycle", cycles:2, clock:"top.clk", edge:"posedge" } }

① SignalHandles: "/top/data" → handle（缓存命中）
② EdgeIndex(top.clk, posedge): 物化 [100ns−2T, 100ns+2T] 的沿
③ OffsetResolver: index_of(100ns) → i ; r = edge[i+2] = 120ns
④ CursorPool: 取 (data, "cycle:top.clk:pos:+2") 的游标
⑤ seek/advance 到 120ns → 立即拷贝 vct_value
⑥ 输出: { time:"100ns", value:"0x1f", origin_time:"120ns", status:"ok" }
```

### 5.2 `value.at` + 绝对时间偏移（触发提示）

```
请求: { signal:"/top/data", time:"100ns", clock:"top.clk",
        offset: { unit:"time", duration:"5ns" } }

① unit=Time 且请求中有 clock → 标记 discouraged
② r = 105ns
③ 取值同上
④ 输出额外带：
   "offset": { "unit":"time", "value":"5ns", "discouraged":true,
               "suggestion":"prefer cycle offset with an explicit clock" }
```

### 5.3 `list.export`：每信号不同偏移

```
list: [ {path:"/top/data", alias:"data",    offset:"0"},
        {path:"/top/data", alias:"data_d1", offset:"+1cycle(clk)"},
        {path:"/top/data", alias:"data_d2", offset:"+2cycle(clk)"} ]

① 为 3 个条目建 3 个游标（同 path，不同 offset_key）
② 逐锚点 t：r0=t, r1=edge[i+1], r2=edge[i+2]，各自 advance
③ 输出 3 列，行时间均为 t
④ 该场景 N=3，走策略 B（多游标）；N≥8 时切 C
```

### 5.4 `event.find`：锚点由 scanner 产生

```
ClockSampleScanner（保留不动）
  └─ 用原始时间判沿、分组 → 每沿产出锚点 t
        │
        ▼
SignalValueReader（新增职责）
  └─ 给每个数据信号按各自 δ 取 r = t + δ 的值
        │
        ▼
  条件求值（不动）→ 记录（带 origin_times）
```

要点：**判沿只看 clock，取值才用偏移**，因此 `events[].time` 仍是边沿时间。

### 5.5 游标书签 `@c-100cycle(clk)`

```
旧：每次 prev_before = goto_time + goto_prev → 约 2K 次定位
新：EdgeIndex 一次 index_of，r = edge[i−K] → 1 次定位
```

---

## 6. 与现有代码的映射

### 6.1 调用点分组（63 处）

| 组 | 数量 | 迁移方式 |
|---|---:|---|
| `fsdb_scan_utils` 内部游标原语 | 16 | 成为 CursorPool / EdgeIndex 的实现 |
| 点查类（value.at / trace / verify / expr） | 10 | 改调 `read_one` |
| 多信号迭代器 `TimeBasedVcIterGuard` | 7 | 保留迭代器产锚点，取值改走 reader |
| 单信号流式（signal_analysis ×3） | 3 | 换成 `stream()` |
| 其余间接调用 | 27 | 随中间层迁移自动跟随 |

其中 4 处 high（多信号迭代器）：`fsdb_value_reader.cpp:167`、`:230`、`clock_sampling.cpp:310`、`:461`。

**active trace 系列（`trace.active_driver`、`trace.active_driver_chain`、`trace.x_origin`）的特殊性**：

- 归类为"点读类"，但用的是**值变语义**，不是边沿语义
- 时间来源是 `xdebug_core::parse_time`（`core/npi/time_contract.cpp:245-296`，`strtod` + 单位），**不支持 `@cursor`，也不支持 cycle 偏移**
- 取值来源：`npi_fsdb_sig_hdl_value_at`（点读）、`goto_time` + `goto_prev`（值变回溯，`active_trace_common.h:118-123`）、`read_before` / `read_current`（侧轴，`active_trace_chain.cpp:167-169`）
- 三条路径中**没有** `ClockEdgeCursor` / `ClockSampleScanner` / `npi_fsdb_goto_*_edge`

因此 R10（边沿语义二义）**不涉及 active trace**：`edge_semantics` 与三列检测器统一对它们没有任何影响。实测见 §9 V12。

> 若将来要让 active trace 支持 per-signal 偏移（例如 `value_map` 中每个信号带 δ），那才会引入偏移与边沿语义，届时需要显式声明 `edge_semantics`。

### 6.2 五套 `ClockSampleSpec` 解析

| 位置 | 归属 |
|---|---|
| `clock_point_query.cpp:84` | value.at / verify.conditions |
| `config_support.cpp:60` | APB/AHB/AXI/event 配置 |
| `stream_config.cpp:217` | stream 配置 |
| `event_export.cpp:108` | event 内联配置 |
| `signal_analysis.cpp:10` | 旧 server 路径（多 action 复用） |

S4 合成一套，**只统一解析与校验，不改编排**。

### 6.3 多信号迭代器

`TimeBasedVcIterGuard` 的"同刻分组"保留给锚点生成；组内**取值**改为 reader 按 δ 取。这样：

- AXI 的"每拍一次"由迭代器保证
- 每个信号的值可能来自不同时刻
- 组内位置向量（`values[i]` ↔ `signals[i]`）不变

### 6.4 死代码

`SampleCache`（`fsdb_scan_utils.h:74` / `.cpp:121`）全仓无调用者，S0 删除。

---

## 7. 接口与契约

### 7.1 数据结构

```cpp
struct Entry {
    std::string alias;
    std::string path;
    Offset      offset;
};

struct Cell {
    std::string alias;
    std::string value;
    std::string origin_time;   // 仅 δ≠0 填充
    Status      status;
};

struct Row {
    npiFsdbTime time;          // 逻辑时间，永远是锚点
    std::vector<Cell> cells;
};
```

### 7.2 API

```cpp
struct ClockSampleSpec {
    std::string clock;
    EdgeKind edge = Negedge;
    SamplePointKind sample_point = Before;
    bool has_sample_point = false;
    EdgeSemantics edge_semantics = EdgeSemantics::Strict;   // 新增（D9）
    bool has_edge_semantics = false;
};

class SignalValueReader {
public:
    SignalValueReader(npiFsdbFileHandle file, npiFsdbValType format);

    bool read_row(npiFsdbTime t, std::span<const Entry> entries,
                  Row& out, std::string& error);

    bool stream(std::span<const Entry> entries,
                npiFsdbTime begin, npiFsdbTime end,
                const std::function<bool(const Row&)>& on_row,
                std::string& error);

    bool read_one(const Entry& entry, npiFsdbTime t,
                  Cell& out, std::string& error);
};
```

### 7.3 响应字段（均为可选，默认不输出）

单信号 cell：

```json
"cells": [
  { "key": "data", "status": "ok", "value": "0x1f", "origin_time": "120ns" }
],
"offset": { "unit": "cycle", "cycles": 2, "clock": "top.clk", "edge": "posedge" }
```

绝对时间时：

```json
"offset": {
  "unit": "time", "value": "5ns",
  "discouraged": true,
  "suggestion": "prefer cycle offset with an explicit clock"
}
```

event 与协议事务（D3）：

```json
"events": [ { "time": "120ns", "origin_times": {"vld": "120ns", "data": "125ns"} } ]
"transactions": [ { "time": "120ns",
                    "origin_times": {"awaddr": "120ns", "wdata": "122ns"} } ]
```

规则：

1. `origin_time` 仅 δ≠0 输出
2. `offset.discouraged` 仅 `unit=time` 且存在 clock 上下文（D6）
3. 多信号行用 `origin_times: {alias: time}`（D7：键为 alias）
4. `origin_times` 只列**实际参与偏移**的信号；未偏移的不出现（控制 AXI 45 路体积）
5. 默认（无偏移）响应与现状逐字节一致

### 7.4 schema 改动

| 文件 | 改动 |
|---|---|
| `tools/sync_runtime_request_schemas.py:34,204-480,747-784` | 新增 `offset` 参数模板 + consumer contract |
| `schemas/v1/actions/*.request.schema.json` | 生成物重算 |
| `schemas/v1/internal/actions/*`、`engine.request.manifest.json` | 生成物重算 |
| `tools/sync_response_schemas.py:2069-2112,1445-1453,1899-1957,2317-2329` | cell/row/event/handshake/window 加 `origin_time(s)`、`offset` |
| `schemas/v1/actions/*.response.schema.json` | 生成物重算 |
| `schemas/v1/actions/batch.response.schema.json` | 生成物重算（内联全部 action schema） |
| `specs/non_sampling_response_contracts.py` | 手工 schema 同步：event、APB/AHB/AXI transaction、stream row |

约束：

- 只做**新增可选字段**，不改现有 `time` 语义
- 新增字段必须被 handler `consume`，否则 engine 报 unconsumed（`server.cpp:782-791`）
- `schema_revision` 只随 `actions.yaml` 变化；若只改生成器，需同步更新 `actions.yaml` 描述

### 7.5 文档改动

| 文件 | 改动 |
|---|---|
| `xdebug/docs/XDEBUG_TIME_HANDLING_REVIEW_AND_TEST_MATRIX.md` | 增加"逻辑时间 / origin / 变化时间"三层语义 |
| `xdebug/help.txt` | value.at 示例补 offset；说明默认不输出 |
| `xdebug/README.md` | 同上 |
| `xdebug/docs/JSON_API.md` | 同上 |
| `skills/xverif/references/xdebug/response-fields.md` | origin 与 offset 语义 |
| `skills/xverif/references/capabilities/xdebug.md` | 何时该读 origin |
| `skills/xverif/references/xdebug/action-reference.md` | offset 参数说明 + 推荐 cycle |
| `skills/xverif/references/core/evidence-contract.md` | 证据需保留 origin |
| `doc/agents/xdebug/architecture.md:246-247` | 新增 io 层 |

### 7.6 统一提示文案

> 绝对时间偏移在不同时间精度/单位的 FSDB 之间不可移植，也无法保证落在采样点上。
> **推荐使用时钟偏移**（`cycles` + `clock` + `edge`）；绝对时间偏移仅在没有 clock 上下文时使用。

出现位置：响应 `offset.suggestion`、上述全部文档、`help.txt`。

---

## 8. 执行计划

> 规模标记：S = 少量文件；M = 跨模块；L = 跨层且需基线。

### S0｜搬迁与断环

| 项 | 内容 |
|---|---|
| 范围 | 新建 `src/waveform/io/`；平移 `fsdb_scan_utils.*`、`fsdb_value_reader.*`（符号名不变）；删除 `SampleCache` |
| 改动 | **46 行 include / 39 文件**；`Makefile` **7 行 / 12 处** |
| 交付 | 编译通过；42 个单测通过；行为逐字节不变 |
| 验收 | `pytest --xverif-gate regression --xverif-suite xdebug.cpp_unit` 全绿；`.o` 哈希与搬迁前一致 |
| 风险 | `waveform_exporter.cpp:5` 的 `server_internal.h` **不冗余**，`server↔export` 环本期不处理 |
| 规模 | M |

### S1｜游标池 + 双单位偏移 + 提示字段

| 项 | 内容 |
|---|---|
| 新建 | `io/offset.*`、`io/edge_index.*`、`io/cursor_pool.*`、`io/value_reader.*` |
| 能力 | `read_row` / `stream` / `read_one`；策略 A/B 自动选择；Before 模式 |
| 必须落实 | F2–F8 全部修正 |
| 新增字段 | `ClockSampleSpec.edge_semantics`（默认 `strict`）；三列共用同一 `EdgeIndex(semantics)` |
| 行为变更 | `@±Kcycle` 由 level 改为 strict（唯一有意变更，需 x/z 基线） |
| 交付 | 单测：均匀/异质/正负偏移、before_first、clamped、同刻多 VC、乱序、deadline |
| 验收 | δ=0 与旧实现逐值一致；负偏移不出现饱和错值 |
| 规模 | L |

### S2｜点查类 action 接线

| 项 | 内容 |
|---|---|
| 范围 | `value.at`、`verify.conditions`、`expr.eval_at`、`trace.x_origin`、`trace.active_driver(_chain)`、`list.export`、`list.first_change` |
| 关键改动 | `value_at.cpp:283-296,335,365,391,394` 的 observed 键由 path 改为 `(path, δ)`；`parse_times` 内部排序 + 原序回填 |
| 交付 | 上述 action 支持 `args.offset`；δ=0 时响应逐字节不变 |
| 验收 | 同信号两偏移出两条不同值；旧用例全绿 |
| 规模 | L |

### S3｜游标书签 + cycle resolver

| 项 | 内容 |
|---|---|
| 范围 | `waveform/cursor/cursor_manager.*`、`server/service/context.cpp:159-217`、`waveform_cursor_{set,get,use}.cpp` |
| 改动 | `@name±Kcycle(clk)` 改用 `EdgeIndex`；负向偏移由 2K 次定位降为 1 次定位 + K 次单步 |
| 验收 | 现有 cursor 用例全绿；定位次数可打点验证 |
| 规模 | S |

### S4｜采样点参数统一

| 项 | 内容 |
|---|---|
| 范围 | 5 套 `ClockSampleSpec` 解析合成 1 套 `io/sample_spec` |
| 约束 | **只统一解析与校验**，不改编排、不改分组、不改判沿 |
| 验收 | value.at / verify / APB / AXI / stream / event 配置用例全绿 |
| 排期 | D8：纳入里程碑，S2 之后启动，与 S3 可并行 |
| 规模 | M |

依赖与顺序：

```
S0 ──► S1 ──► S2 ──┬─► S3
                   └─► S4
```

每期独立可合并；开关 `XDEBUG_VALUE_READER=legacy|new`，默认 `legacy`，S2 完成后切 `new`。

---

## 9. 验证

| # | 项 | 方法 |
|---|---|---|
| V1 | `goto_time` 语义（floor、饱和、恒返回 1） | 单测固化 |
| V2 | 多游标独立性 | 单测固化（256/1024/4096） |
| V3 | δ=0 逐字节一致 | 旧实现 vs 新实现 diff |
| V4 | 同信号两偏移 | fixture 用例 |
| V5 | 乱序 times | 打点统计 seek 次数 |
| V6 | 负向 cycle | `@c-Kcycle` 定位次数打点 |
| V7 | 负偏移不饱和 | 负向对照用例（期望 `before_first`） |
| V8 | schema 一致 | `sync_response_schemas.py --check` 退出 0 |
| V9 | 门禁 | `pytest --xverif-gate fast` + `xdebug.cpp_unit` |
| V10 | 协议基线 | APB/AXI/stream 的 sample_count / transaction / cycle 逐值一致 |
| V11 | 边沿语义基线 | `clk_x` / gated fixture 上逐 action 记录边沿数；`strict` 与 `level1` 分别断言；三列锚点一致性 |
| V12 | active trace 基线 | `xdebug.active_driver` fixture 上 `trace.active_driver`/`_chain`/`x_origin` 结果不变。已取得基线：`active_driver_tb.q @50ns` → `active_time=45ns`、5 条驱动路径、`termination=assignment` |

---

## 10. 风险登记

| # | 风险 | 影响 | 缓解 |
|---|---|---|---|
| R1 | `observed` 键改为 `(path,δ)` 影响表达式求值 | value.at 结果错 | 先加维度、表达式仍按 path 查 |
| R2 | 多信号迭代器替换导致每 T 多次投递 | AXI 重复建事务 | 锚点保留在上层；单测断言每 T 一次 |
| R3 | `goto_time` 饱和导致 before_first 误判 | 静默错值 | F2：显式 `vc_time` 判定 |
| R4 | 配置存储严格字段集合 | 旧会话恢复失败 | offset 只走 action 参数，不进存储 |
| R5 | include 搬迁遗漏 | 编译失败 | 全量编译 + `grep 'waveform/server/'` 清零 |
| R6 | schema/batch 未重生成 | response 校验失败 | CI 强制 `--check` |
| R7 | 绝对时间偏移被滥用 | 语义漂移 | 响应提示 + 文档（D5 无硬上限） |
| R8 | `origin_times` 与 `handshake_time`/`value_time` 混淆 | agent 误读 | 文档单列语义表；不复用现有字段名 |
| R9 | 协议事务 `origin_times` 体积膨胀 | response 变大 | 仅 δ≠0 输出；未偏移信号不出现 |
| R10 | 边沿语义二义（`level1` vs `strict`） | 同一 action 换入口结果变 | **已定方案**：`ClockSampleSpec.edge_semantics` 默认 strict，三列共用检测器；`@±Kcycle` 改为 strict 并加 x/z 基线 |
| R11 | 宽信号（≥1024 bit）取值 1.7 µs | 吃掉多游标收益 | 按位宽选择策略 |

---

## 11. 已知既有缺陷（顺带发现）

不在本期范围，但值得单独修：

| 位置 | 问题 | 量级 |
|---|---|---|
| `clock_sampling.cpp:214` | 单元素 `vec_value_at` 代替标量读 | 慢 **8.5×**（160.4 vs 18.8 µs） |
| `fsdb_scan_utils.cpp:91-101` | `prev_before` 每步重做 `goto_time` | `trace.x_origin` 2× 定位、4× 时间 |
| `context.cpp:190-213` | `@±Kcycle` 逐边步进 | K=100 时 39.8 µs |
| `value_at.cpp:252-278` | `times` 只去重不排序 | 池化收益被吃掉 11% |
| `fsdb_value_reader.cpp:22-41` | 位宽 static 缓存不清空 | 跨 FSDB 返回陈旧位宽 |
| `clock_sampling.cpp:563/565` | `is_clock_edge_at` 每次算两遍 | 每点 2 次多余定位 |
| `combined/active_trace_service.cpp:108-112` | 时间解析失败只 push limitation 后返回空对象，handler 仍返回成功 | 无法解析的时间（如 `@c1+2cycle(...)`）得到 `ok=true, returned_count=0, termination=unresolved`，易被误判为"该信号无驱动" |

---

## 12. 未验证项

- 0 个 VC 的信号、零宽 glitch、dump-off / gap 区间
- 时间单位 1ns / 1fs / 亚 ps；负时间
- real / analog / power / force-deposit；strength / port；SVA 语义
- aggregate 成员级 origin
- negedge / dual-edge / 多 clock 的 period 语义
- NPI 线程安全；`vct_exact_value` 与 `vct_value` 的差异
- 与 fsdbreport `-shift` 同数据对拍（已对照 usage 文本，未跑数据）

---

## 13. 已确认决策

| # | 决策 | 结论 |
|---|---|---|
| D1 | 偏移符号 | `δ > 0` = 取更晚的时刻，`r = t + δ` |
| D2 | 参数形状 | 结构化：`args.offset = {unit, cycles\|duration, clock, edge}` |
| D3 | `origin_time` 范围 | 点查类 **以及** event / 协议事务 |
| D4 | S4 排期 | 纳入里程碑，S2 之后启动 |
| D5 | Time 护栏 | 不设上限，只给提示 |
| D6 | 提示触发 | 仅 `unit=time` 且请求中有 clock 时提示 |
| D7 | `origin_times` 键 | alias |
| D8 | S4 时机 | 与 S3 可并行，不阻塞 S2 验收 |
| D9 | 边沿语义字段 | `ClockSampleSpec.edge_semantics`，默认 `strict`，纳入 S1 |
| D10 | 采样点三轴 | 位置轴 / 侧轴 / 检测轴正交；三列共用同一检测器，位置与侧轴不变 |

---

## 14. 证据与产物索引

调查产物不随本文件提交，按调查项归档，索引如下：

| 归档项 | 内容 |
|---|---|
| 可行性调查报告 | 本文件 §3 的完整版本，含逐条结论与证据编号 |
| 语义调查 | 55 条 NPI 语义结论、probe 源码、受控 fixture、33 份原始输出 |
| 时钟调查 | 边沿结论、边沿 probe、受控 fixture（gated / x / z / 双时钟） |
| 原型 | reader 原型、对拍 harness、520 组随机用例、两组负向对照 |
| 性能 | 6 组参数矩阵、原始 CSV、复现脚本、成本模型 |
| 随机访问 | 访问模式实测、各 action 风险表 |
| 搬迁 | 影子树、46 行 include 表、make dry-run 记录 |

环境与复现要点：

```
Verdi/NPI X-2025.06-SP1
FSDB 6.3 / 1 ps
g++ 8.5.0
编译：-std=c++17，include NPI 头（share/NPI/inc 与 share/NPI/L1/C/inc），
      链接 -lNPI -lnpiL1 -ldl -lrt -lz，rpath 指向 share/NPI/lib/LINUX64
运行前设置 license 环境变量（SNPSLMD_LICENSE_FILE / LM_LICENSE_FILE）
```
