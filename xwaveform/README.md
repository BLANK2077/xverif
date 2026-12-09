# xwaveform

`compare` 从两份已按项目规则采样的 TSV 找出第一处可证实的差异。`render` 把 xdebug
`list.export` 导出的波形渲染成一张 JPG 和一份 stats JSON，展示长窗口内多个信号的
burst、stall 分布和状态阶段。图片用于选择值得精查的时间区间，随后用 `value.at`、
`event.find`、`window.verify` 或 `trace.active_driver` 验证。

## 入口

```bash
tools/xwaveform compare --spec <spec.json>
tools/xwaveform render --manifest <manifest> --output <image>.jpg [--stats-file <stats>.json]
```

`<manifest>` 来自 xdebug 的 `list.export`：先 `list.load` 建立列表，再 `list.export` 得到
manifest 和逐信号数据。完整流程见
[`skills/xverif/references/workflows/waveform-render.md`](../skills/xverif/references/workflows/waveform-render.md)。

## compare

在 JSON spec 中为两侧分别指定表路径、来源、已执行的采样规则、坐标和字段列。相对表路径从
spec 所在目录解析。`prefix` 只签收指定笔数，`full` 签收完整输入并可附精确笔数。逐对判定后
stdout 输出一个 JSON 对象，包含已匹配笔数、最后一致样本、首个事件、两侧原始值与前后文。
退出码为 `0` 完整匹配、`1` 已证实首差、`2` 输入错误、`3` 证据不足。
原生 `ahb.export` TSV 可直接作为实采表。可复制例子、spec 属性、掩码、未知位和 EOF 语义见
[已采样 TSV 对拍工作流](../skills/xverif/references/workflows/waveform-compare.md)。

## render

| 参数 | 默认 | 说明 |
| --- | --- | --- |
| `--manifest` | 必填 | `list.export` 产出的 manifest 路径 |
| `--output` | 必填 | 输出 JPG 路径 |
| `--stats-file` | `<output>.stats.json` | stats JSON 路径 |
| `--width` | `4096` | 图像宽度（像素） |
| `--height-per-signal` | `24` | 每个信号行高 |
| `--cursor-count` | `32` | 时间游标刻度数量，最小按 2 处理 |
| `--quality` | `95` | JPEG 质量 |
| `--json` | 关 | 以 JSON 输出结果，而不是 `image_file=`/`stats_file=` 两行文本 |

输出：`image_file`（JPG）与 `stats_file`（JSON）。两者都由本命令创建。

## 环境要求

- Python >= 3.10（`xwaveform/pyproject.toml` 的 `requires-python`）。wrapper 取 `PATH` 上的
  `python3`，可用 `PYTHON=<path>` 覆盖；未激活仓库 conda 环境且 `python3` 过旧时会报
  `SyntaxError: future feature annotations is not defined`。
- 依赖 `numpy` 与 `Pillow`（`matplotlib` 为可选 `plot` extra，`render` 不需要）。
- 只需要文件系统，不需要 NPI、Verdi、license 或 FSDB。

## 测试

```bash
pytest --xverif-gate fast --xverif-suite xwaveform.unit
```
