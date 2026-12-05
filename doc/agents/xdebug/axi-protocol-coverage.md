# AXI 协议覆盖审计

本文记录 xdebug 当前 AXI 波形分析能力与 AXI3/AXI4 协议字段的对照关系。
审计对象是 `xdebug/src/waveform/axi/` 下的实现与 `axi.*` action 合同，
不包含 VIP 或 RTL 侧行为。

## 结论

当前实现覆盖"地址 + 长度 + 大小 + burst + ID + 数据 + 写选通 + 响应"主数据通路，
以及 AXI4 侧带属性（AxPROT/AxCACHE/AxLOCK/AxQOS/AxREGION/AxUSER 与
WUSER/BUSER/RUSER），足以支撑传输重建、乱序判定、outstanding 统计、延迟、
通道停顿与安全/缓存/独占维度分析。**仅 AXI3 WID 写交织与 AXI5/ACE5 扩展未建模**。

## 已覆盖字段

| 协议字段 | config 键 | 事务投影 | 说明 |
|---|---|---|---|
| AWADDR / ARADDR | `awaddr` / `araddr` | `addr` | 地址 |
| AWID / ARID | `awid` / `arid` | `id` | 事务 ID，用于乱序与按 ID 统计 |
| AWLEN / ARLEN | `awlen` / `arlen` | `len` | burst 长度 |
| AWSIZE / ARSIZE | `awsize` / `arsize` | `size` | 每 beat 字节数 |
| AWBURST / ARBURST | `awburst` / `arburst` | `burst` | burst 类型 |
| AWVALID/AWREADY | `awvalid`/`awready` | 握手与 `valid_begin_time` | 地址通道握手 |
| WDATA | `wdata` | `data[]` | 逐 beat 写数据 |
| WSTRB | `wstrb` | `wstrb[]` | 逐 beat 写选通 |
| WLAST | `wlast` | `data_complete` | 写最后一拍 |
| WVALID/WREADY | `wvalid`/`wready` | 握手 | 写数据通道 |
| BID/BRESP/BVALID/BREADY | `bid`/`bresp`/`bvalid`/`bready` | `resp`、写完成 | 写响应通道 |
| RDATA | `rdata` | `data[]` | 逐 beat 读数据 |
| RRESP | `rresp` | `data_resp[]` | 逐 beat 读响应 |
| RLAST | `rlast` | `data_complete` | 读最后一拍 |
| RVALID/RREADY | `rvalid`/`rready` | 握手 | 读数据通道 |

派生分析：

- 乱序判定（`is_out_of_order`）、相位顺序（`phase_order`）；
- outstanding 峰值与逐 ID 峰值（`outstanding_timeline`）；
- 请求/响应配对（`request_response_pair`）；
- 通道停顿（`channel_stall`）与延迟离群（`latency_outlier`）；
- 逐 beat 数据完整性与响应依赖违例标记。

## 未覆盖字段（缺口）

| 协议字段 | 影响 |
|---|---|
| WID（AXI3） | 不支持 AXI3 写数据交织，`wid` 未采集 |
| AxNSE / MECID / PBHA / SUBSYSID / AxIDUNQ / AxATOP | AXI5 特性未建模 |
| AxSNOOP 等 ACE/CHI 侧带 | 不在本 action 家族范围内 |

## 后续建议

1. AXI3 `WID` 与写交织：需要引入"写交织"分析模型，改动面比单纯增加字段大。
2. AXI5 特性按需增加。
3. 行级属性过滤目前只在 `axi.statistics` 提供，若需在 `axi.query`/`axi.export`
   按属性筛选，需要新增基于扫描的过滤通道。
