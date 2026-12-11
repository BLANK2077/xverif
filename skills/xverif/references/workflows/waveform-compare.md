# 在两份已采样 TSV 中查第一笔差异

从项目归档准备两份表，每一行代表一个合格样本。把两侧采样规则、独立来源和比较范围写入 spec。执行 `tools/xwaveform compare --spec <spec.json>`，按退出码及 stdout 的 JSON 取证。工具按原顺序从第一对开始，遇到第一处无法通过的样本即作出判决。

## 可复制示例

在仓库根目录执行下列命令。参考向量保留原行号，实际记录保留完成 tick，两边都有采集时获得的事务号。期望退出 `1`，`matched_prefix` 为 `1`，第二对 `payload` 的原值为 `08` 与 `5'h09`，有效差异位为 `0x01`。

```bash
sample_dir=$(mktemp -d)
printf 'vector_line\tid\twant\n40\tA\t07\n41\tB\t08\n' > "$sample_dir/ref.tsv"
printf "tick\tbeat\tobserved\n9007199254740993\tA\t5'h07\n9007199254740995\tB\t5'h09\n" > "$sample_dir/pins.tsv"
cat > "$sample_dir/spec.json" <<'JSON'
{
  "version": 1,
  "expected": {
    "path": "ref.tsv", "source": "预先冻结的两条有效参考向量",
    "sampling": "复位释放后的事务 A 到 B，每个有效事务取一行五位无符号编码",
    "key": "id", "coords": {"original_line": "vector_line"}
  },
  "actual": {
    "path": "pins.tsv", "source": "本次采集的完成沿数据",
    "sampling": "同一复位释放后，按有效完成沿取五位数据，保留原 tick 和事务号",
    "key": "beat", "coords": {"complete_tick": "tick"}
  },
  "fields": [
    {"name": "payload", "type": "logic", "width": 5,
     "expected": {"column": "want", "format": "hex"},
     "actual": {"column": "observed", "format": "sv"}}
  ],
  "window": {"mode": "full", "count": 2}
}
JSON
rc=0
PYTHON="$PWD/.conda-xverif/bin/python" tools/xwaveform compare --spec "$sample_dir/spec.json" || rc=$?
test "$rc" -eq 1
```

## 输入合同 v1

- 顶层必填 `version`（整数 `1`）、`expected`、`actual`、`fields`、`window`。spec 须为 UTF-8 JSON，同一对象中的属性名唯一，各层仅接受本文列出的属性。
- 每侧必填非空字符串 `path`、`source`、`sampling`。相对 `path` 从 spec 所在目录解析。`source` 标识原件和运行，`sampling` 记录该表生成时用过的复位锚、有效条件、沿、相位、取值编码和起止边界。筛选和变码由项目生成表时完成。可从同一张多列表分别投影参考列和实现列。
- 可选 `coords` 为逻辑坐标名到本侧列名的对象，例如原件行、通道、向量索引、地址接受时间、数据完成时间。两侧可用不同坐标。值逐字保留，带单位时间和超过 uint64 的 tick 均按字符串输出。参与相等判决的坐标还应映射为 `key` 或 `fields`。
- 可选 `key` 是本侧稳定身份列名，须双侧同时配置。按文本逐对比较，包括前导零。身份来自采集或冻结的项目向量，事后删除行再重编号会丢失身份。省略键时，连续重复载荷的删除只能定位到**首次可观察到差异**的对序号。
- TSV 使用 UTF-8，支持 LF 和 CRLF。首行是唯一、非空的列名，之后每个物理行恰有同样数目的单元格。制表符分列，换行分行，引号是普通字符。采集缺测用空单元格表示。行号 `table_line` 含表头，序号 `ordinal` 从 1 起。

### 字段、进制与掩码

`fields` 为非空数组，每项的 `name` 唯一。`type` 约定如下。

| `type` | 两侧映射与比较规则 |
| --- | --- |
| `text` | 两侧各有 `column`。严格逐字比较非空值，适用于 `read/write`、通道名等。 |
| `bool` | 两侧各有 `column`。`true`、`1` 为真，`false`、`0` 为假，区分大小写。 |
| `logic` | 必填正整数 `width`，两侧各有 `column` 与 `format`。允许按各自编码表示同一宽度的无符号值。 |

`format` 可取 `hex`、`bin`、`dec` 或 `sv`。前三种为裸数字，`08` 在 `hex` 下表示十六进制 8。`sv` 为显式同宽的 `b`、`h`、`d` 字面量，可用 `32'h00000004`、`4'd14` 或 `1'dX`。进制和数字中的字母可用大写。数字串连续书写，十进制可用一个 `x` 或 `z` 表示整体未知，二进制和十六进制可逐位、逐数码含 `x/z`。短值左补零，最高数码为 `x/z` 时向左扩展未知。超出字段宽度的有效数值报错；十六进制最高数码只比较实际存在的位。

逻辑字段缺省比较全部位。`mask` 可指定同宽、各位已知的 SV 常量，如 `"48'h000000ffffff"`。逐行变化时可改用 `mask_column` 指定**参考侧**掩码列，其非空单元格须为已知位的裸十六进制。两种设置互斥。掩码 `1` 指定必比位，`0` 忽略该位，全零表示本字段本行无比较义务，即使单元格为空也可继续。

每对先校验两行的结构与编码。有键时先确认身份，任一键为空时证据不足。身份确定后逐项检查必比位，有已知异位或文本、布尔值不同即可证明首差。多字段均可证实差异时，报告 `fields` 中最先列出的字段。同一行其他字段为空或其他必比位未知仍保留这项首差。只剩空必比值、空动态掩码或未知必比位时，停在该对并返回证据不足。

### 窗口与结果

| `window` | 签收条件与 EOF 判决 |
| --- | --- |
| `{"mode":"prefix","count":N}` | `N` 为正整数，前 `N` 对全部通过即签收。任一侧提前结束为证据不足，窗口外的行不参与读取。 |
| `{"mode":"full"}` | 两侧均读至 EOF，非空、等长且全对一致才通过。一侧多行是长度差，双侧均只有表头是证据不足。 |
| `{"mode":"full","count":N}` | 除 `full` 条件外还要求各恰有 `N` 行。同短为证据不足，单侧多行或第 `N+1` 对存在为长度差。 |

| 退出码 / `status` | `reason` 与证据 |
| --- | --- |
| `0 match` | `complete`。`matched_prefix` 是本窗口已签收的对数，`first_event` 为 `null`。 |
| `1 mismatch` | `key`、`value` 或 `length`。看 `first_event.ordinal`、`field` 和两侧原值。逻辑值差异另有 `difference_mask`，以 `0x` 加足宽十六进制数码表示已知异位。 |
| `2 error` | `usage` 或 `invalid_input`。查看 `message` 中的调用、文件、表头、行或字段错误。 |
| `3 insufficient` | `missing_key`、`missing`、`unknown`、`empty` 或 `short`。在 `first_event` 可定位最早缺证的一对，已耗尽的一侧为 `null`。 |

`window` 和 `sources` 回显签收范围、输入路径、来源、采样规则与坐标映射。`last_match` 给出最后已确认一致的样本，零对时为 `null`。`first_event` 两侧含 `table_line`、`key`、`coords`、`raw`（字段名到原 token）；参考侧的动态掩码另存 `mask_raw`。`context.before`、`context.after` 在窗口内各最多两对；后视遇损坏只记录 `context.read_error`。内存随单行和字段宽度变化。将 spec、原表、项目转换依据和结果一起保存，以便按原始坐标复核。

## 对接现有项目

- **AHB-Lite**。`ahb.export` 输出的原生 TSV 可直接用于 `actual.path`。例如 `direction` 用 `text`，`addr/data/size/burst` 用各自信号宽度的 `logic/sv`，`has_error` 用 `bool`。`addr_time` 用于定位地址接受，`time` 用于定位数据完成。把 `ahb.config.load` 采用的时钟、复位、沿、相位、导出范围写入 `sampling`，用 `.meta.json` 核对采集完整性。`beat_index` 是 burst 内的索引，若要用事务键对拍，应在采集侧保留可与参考独立对应的原始事务 ID。
- **项目投影**。混合事件保留原行号、通道、通道内序号，按参考和实采各自的采样相位选列。引脚向量按项目编码逐对输出，保留原向量索引、捕获偏移及合格沿。形式 trace 以导出拍号为坐标、按对应列投影，在 `fields` 中选取需签收的输入、内部状态或边界。历史窗口已知应有 `N` 对时应显式给出 `count`，使双侧共同截短也能被发现。
