# xdebug 排障

## 状态目录

- 当前 xdebug 状态统一位于 `~/.xverif/xdebug`（含 `sessions/`、`engine/`、`waveform/`、
  `tmp/`、`work/`）；xcov 位于 `~/.xverif/xcov`。
- 旧版 `~/.xdebug` 不再读取，也不会自动迁移。升级前先停止旧 xdebug 会话和守护进程，之后
  可将旧目录作为遗留垃圾手工删除。

## 日志位置

- public actions：`~/.xverif/xdebug/sessions/<session_prefix>_<hash>/owners/*/logs/actions.ndjson`
- stdio-loop：同目录 `stdio.ndjson`
- engine lifecycle/transport/crash：`~/.xverif/xdebug/engine/sessions/<hashed-session>/owners/*/logs/`
- NPI startup：同目录 `npi_startup.log`，保存 init/load/open 阶段的原始 diagnostic
- health：各 logs 目录下的 `log_health.ndjson`

常用命令：

```bash
xdebug log doctor --session <id> --json
xdebug log tail --session <id> --lines 40
xdebug log bundle --session <id> --out debug_bundle.redacted.tgz --redact
```

## 定位顺序

1. 看 `actions.ndjson`：action、target、elapsed_ms、最终 error。
2. stdout/ready/invalid JSON 问题看 `stdio.ndjson`。
3. `session.open`、`SESSION_UNHEALTHY`、`INTERNAL_ENGINE_FAILED` 看 engine `lifecycle.ndjson`。
   若为 `NPI_INIT_FAILED`、`NPI_LOAD_DESIGN_FAILED` 或 `NPI_FSDB_OPEN_FAILED`，
   再用 `xdebug log tail --session <id>` 查看 `npi_startup.log`。
4. socket/TCP/ping/daemon 连接问题看 `transport.ndjson`。
5. crash 或异常退出看 `crash_marker.ndjson` 和 `log_health.ndjson`。

## 常见错误

- `SESSION_DEAD` / `SESSION_UNHEALTHY`：session 不可复用，先 close/gc，再重新 open。
- `INTERNAL_ENGINE_FAILED`：看 lifecycle 是否 NPI init、design load、FSDB open 或 daemon ready 失败。
- `socket.connect.failed`：确认 socket_path、transport、namespace、文件是否存在。
- `socket.read.timeout`：检查查询是否过大、daemon 是否卡住、timeout 是否过短。
- `REQUEST_TOO_LARGE`：根据 `received_bytes/max_bytes` 确认边界，并结合 `transport/phase` 定位拒绝位置；按 `next_actions` 拆分 batch、减少内联配置或使用有界 export。不要通过提高环境上限、截断 JSON 或切换 transport 绕过门禁。
- `INVALID_CONFIG`：根据 `config_key/config_source/expected` 修正配置后启动新进程；不要在当前进程重试或静默采用默认值。`received_redacted=true` 只表示敏感原值已隐藏，不影响配置键和来源的诊断。
- invalid JSON / stdout pollution：看 `stdio.ndjson` 的 `stdout.pollution`、`ready.stdout_non_json`。
- license/NPI 连接失败：在沙箱外复跑，确认 Verdi/NPI 环境和 license server。
- `LICENSE_ENV_NOT_EXPLICIT`：`SNPSLMD_LICENSE_FILE` 和 `LM_LICENSE_FILE` 都没有显式
  传入 engine；检查 MCP server 的 `env`，但不要据此排除 site 的其它 licensing mechanism。
- **Verdi 跨版本 / Qt5 / Novas resource 不一致**：`xdebug/libexec/xdebug-engine` 需以
  `DT_RUNPATH` 链接（`readelf -d` 应显示 `RUNPATH` 而非 `RPATH`），并经 `tools/xdebug`
  启动。`tools/xdebug` 要求显式设置 `VERDI_HOME`，统一对齐 `NOVAS_HOME="$VERDI_HOME"`
  并按存在性前置 `platform/linux64/lib/Qt5/lib` 与 `.../depends/ssl`。若出现
  `libQt5Script.so.5` 缺失、Novas resource 版本告警或切换 `VERDI_HOME` 无效，优先检查是否
  绕过 `tools/xdebug` 或残留旧 `RPATH` 产物。
- **FSDB 版本不兼容**：NPI 可在较旧 Verdi 编译后经 `VERDI_HOME` 兼容更新版 Verdi（2022–2025），
  但 FSDB 文件受当前 Verdi reader 版本限制——高版本生成的 FSDB 不能保证被低版本打开，
  应将 `VERDI_HOME` 切到与 FSDB 版本匹配或更新的 Verdi（不静默降级或更换数据源）。

## 路径脱敏

对外共享日志默认使用：

```bash
xdebug log bundle --session <id> --out debug_bundle.redacted.tgz --redact
```

原始 `npi_startup.log` 可能包含 site/license diagnostic，只进入普通 bundle；redacted
bundle 会排除它并保留结构化 lifecycle 摘要。

可用 `XDEBUG_LOG_PATH_MODE=basename|hash` 或 `XDEBUG_LOG_REDACT=1` 控制路径字段。
