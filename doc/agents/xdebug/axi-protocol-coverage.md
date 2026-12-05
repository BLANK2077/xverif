# AXI 协议覆盖审计

本文记录 xdebug 当前 AXI 波形分析能力与 AXI3/AXI4 协议字段的对照关系。
审计对象是 `xdebug/src/waveform/axi/` 下的实现与 `axi.*` action 合同，
不包含 VIP 或 RTL 侧行为。

## 结论

当前实现覆盖"地址 + 长度 + 大小 + burst + ID + 数据 + 写选通 + 响应"这条
主数据通路，足以支撑传输重建、乱序判定、outstanding 统计、延迟与通道
停顿分析。**侧带属性（PROT/CACHE/LOCK/QOS/REGION/USER）与 AXI3 写交织
未建模**，属已知缺口，列为后续项。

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
| AWPROT / ARPROT | 无法区分 secure/non-secure、privileged、instruction 访问 |
| AWCACHE / ARCACHE | 无法判定 cacheable/bufferable/allocate 语义 |
| AWLOCK / ARLOCK | 无法识别 exclusive/locked 访问序列 |
| AWQOS / ARQOS | 无 QoS 维度统计 |
| AWREGION / ARREGION | 无 region 维度统计 |
| AWUSER / WUSER / BUSER / ARUSER / RUSER | 无 user sideband 投影 |
| WID（AXI3） | 不支持 AXI3 写数据交织，`wid` 未采集 |
| AxSNOOP 等 ACE/CHI 侧带 | 不在本 action 家族范围内 |

## 后续建议

1. 先补 `AWPROT/ARPROT` 与 `AWCACHE/ARCACHE`：它们是安全与缓存语义的最小集，
   且与 APB/AHB 已有的 `security` 维度可以统一表述。
2. 再补 `AWLOCK/ARLOCK` 与 `WID`：需要引入"锁序列"和"写交织"的分析模型，
   改动面比单纯增加字段大。
3. `QOS/REGION/USER` 按需增加，主要影响过滤与分组统计，不影响事务重建。
