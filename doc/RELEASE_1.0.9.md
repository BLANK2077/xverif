# xverif 1.0.9

发布日期：2026-12-14

## 主题

统一运行时状态目录到 `~/.xverif`，并集成 xdebug 不可解析采样契约、FSDB 时基修复、
旧版 NPI 兼容、xcov 功能覆盖率/缓存与排除持久化修复，以及 xverif-admin skill 同步修正。

## 主要变更

### 运行状态目录

- xdebug 默认状态根目录由 `$HOME/.xdebug` 迁移到 `$HOME/.xverif/xdebug`，内部布局保持
  `sessions/`、`engine/`、`waveform/`、`tmp/`、`work/`；`XVERIF_TEST_TMPDIR` 覆盖语义保留。
- xcov 继续使用 `$HOME/.xverif/xcov`、工作区 `.xverif/xcov/cache` 与 `.xverif/xcov_exports`，
  不生成 `~/.xcov` 或工作区 `.xcov`。
- 旧 `~/.xdebug` 不会被读取或自动迁移，也不会自动删除；升级前需先停止旧会话/守护进程，
  之后可手工清理旧目录。
- xverif-admin skill 首段明确异常时清理 `~/.xverif` 的流程，并同步了 MCP/SDK-free 日志路径、
  远端 `mcp_ssh` 状态位置与实际 `xverif_debug_session_close(mode="force")` 工具名。

### xdebug

- 区分不可解析采样与真实 X/Z：点级 action 对不可解析值返回 `status="invalid_value"`，
  必须携带值对象的位置使用 `valid=false` + `error`，`has_x/has_z` 不误报为真实未知值。
- 修复 FSDB 文件时基跨导出与渲染的精度问题，覆盖非 1 ps tick、manifest 时基字段与
  uint64 边界；新增 `xdebug.time_scale` fixture 与回归。
- 反编译调用改为兼容旧版 NPI 的三参数形式；NPI C++ ABI 兼容性调整为通过 C primitives
  实现相关 helper，并补充 engine 构建验证。

### xcov 与 xwaveform

- 修复纯功能覆盖率报告校验与缓存逻辑，补齐 `xcov.coverage_matrix` 等回归覆盖。
- 按实际包目录与厂商 CPython ABI 校验 PyNPI；修复排除状态跨会话持久化、现有 EL 原生导出
  遗漏排除项，以及工作 EL 与 URG 摘要失效时机。
- 根构建与 clean 纳入 xcov 原生程序；xwaveform 增加已采样 TSV 离线首差对拍能力与回归。

### MCP 与工具

- xdebug 会话 `next_actions` 统一指向实际存在的 `xverif_debug_session_close`
  （`mode="force"`）。
- `mcp_ssh` 转发与隔离测试补齐本地共享库场景；远程 session 状态路径文档同步为
  `$HOME/.xverif/xdebug`。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、
  `xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.9`。

## 验证

- `xdebug.static`：124 passed
- `xdebug.cpp_unit`：通过
- `xdebug.session`：54 passed
- `xdebug.contract`：121 passed
- `xcov.unit`：195 passed
- `xverif_mcp.unit`：322 passed
- `skills.xverif_admin`：7 passed；`skills.xverif`：20 passed；`skills.public_docs`：5 passed
- `python3 xdebug/tools/sync_help_text.py --check` 通过；xdebug engine/CLI 构建通过
- 本次发布未执行完整 regression/nightly gate。
