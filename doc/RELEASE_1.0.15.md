# xverif 1.0.15

发布日期：2026-12-29

## 主题

面向真实芯片验证多套 Synopsys VCS/Verdi 并存环境的**统一分版本编译与 MCP / SDK-free CLI 自动路由体系**，以及 **Verdi 2022~2025 跨版本运行时环境适配**：零 EDA/license 依赖探测 `daidir`/`.fsdb`/`.vf`/`.vdb` 版本，按 `(vcs_version, verdi_version)` 对自动选择对应编译产物与完整自定义环境变量并隔离运行，同时历经三轮独立对抗式评审与 9 批次安全、架构、并发、构建与文档全量加固。未设置 `XVERIF_TOOLCHAINS_CONFIG` 时 100% 保持原单版本默认行为。

## 主要变更

### 1. Verdi 2022~2025 跨版本运行时与 `xloc` 兼容（`1076139c`）

- **链接标签切换为 `DT_RUNPATH`**：`xdebug/Makefile` 增加 `-Xlinker --enable-new-dtags`，使 `xdebug-engine` 编译期 NPI 路径仅作兜底，运行时可通过 `LD_LIBRARY_PATH` 覆盖切换不同版本的 `libNPI.so`/`libnpiL1.so`。
- **`tools/xdebug` 环境拼接加固**：统一对齐 `NOVAS_HOME="$VERDI_HOME"`，并按目录存在性前置 Verdi 2024+ 所需的 `platform/linux64/lib/Qt5/lib` 与 `.../depends/ssl`。
- **`xloc` 延迟注解与合同守卫**：`xloc/xloc/xout.py` 补齐 `from __future__ import annotations` 兼容低版本解释器；新增 `xdebug/tests/static/test_npi_toolchain_contract.py`。

### 2. 统一分版本编译输出与源码/补丁隔离构建

- **统一输出目录与并发隔离**：根 `Makefile` 新增 `XVERIF_DIST_DIR`（默认 `<repo>/dist`，自动 `abspath` 规范化）、`TOOLCHAIN_ID` 与 `dist` / `dist-xdebug` / `dist-xcov` / `dist-clean` / `dist-clean-toolchain` 目标，输出 `<dist_root>/<key>/{xdebug,libexec/xdebug-engine,xcov,build_manifest.json}`；默认单版本 `make` 保持原路径零破坏。`xdebug/Makefile` 在设置 `TOOLCHAIN_ID` 时将生成 `.inc` 写入 `$(BUILD)/api/` 消除并发编译竞态并支持 `XDEBUG_GIT_REVISION_OVERRIDE`；`mk/npi.mk` 自动探测 `LINUX64`/`linux64`。
- **多版本构建编排与安全补丁 staging**：新增 `tools/build_toolchains.py` 与 `xverif_loop.toolchains.staging`，支持按版本配置 `build.{cxx,cxxflags,ldflags,source_dir,patch}`。补丁应用移除 `--unsafe-paths`，严格校验拒绝 `..` 路径穿越、任意 `-p1` 绝对路径、八进制符号链接（`0120000`/`120777`）与 gitlink（`160000`），剥离全部 `GIT_*` 环境变量与外部 gitconfig，在临时隔离 `.git` 边界内应用并在应用后复扫确认零新增符号链接，不污染主工作树。
- **编译期 UCAPI ABI 预检与诊断工具**：新增 `xcov/tools/check_ucapi_abi.py`（纯编译期 `static_assert` 校验全部 98 项 UCAPI 常量，零 `/tmp` 执行，免疫 `noexec /tmp` 加固主机）与 `tools/xverif-toolchain-doctor`（支持 `--check-abi` 尊重 `source_dir`/`patch`/`cxxflags`、`--probe` 样本探测与 `urg` 模式校验）。

### 3. 共享多版本自动路由层（MCP + SDK-free CLI）与三轮对抗加固

- **纯 Python 零 EDA/license 版本探测**：新增 `xverif_loop/toolchains/{config,detector,resolver,env_builder,doctor,staging}.py`。支持 `daidir`（`debug_dump/.version`、`kdbresolverLog/compiler.log`、`*.kdb`、`.vcs.timestamp`，兼容 `Verdi_X-2025.06-SP1` 等下划线命名并过滤非版本噪声路径）、`.fsdb`/`.vf`（读前 32KB 未压缩头、多 slice 顺延与软链环容错）与 `.vdb`（`.vdb_version`、流式有界 `zstd`/`gzip` 解压 `vcmArguments.xml`）。
- **版本匹配与透明降级警告**：支持 MCP/UDS `session_open` 可选 `toolchain` 显式覆盖；`daidir + fsdb` 冲突以 `daidir` 为准、缺失维度由 `fsdb` 补全；优先精确匹配 `(vcs_version, verdi_version)` 对，不在配置内时发 warning 并按 `vcs_version` 尝试匹配打开（后端失败原样返回并保留 warning 与 `toolchain` 上下文）；纯功能覆盖率 `.vdb` 回退 `default` 并附 warning；SDK-free CLI 将 warning 写日志并输出到 `stderr` 不污染 `stdout`。
- **完整环境变量透传与并发隔离**：将命中条目 `env` 中声明的所有自定义环境变量全部传递至 `xdebug`/`xdebug-engine`/`xcov`，按 `normpath` 与 `realpath` 剥离宿主旧 EDA/`XVERIF_XCOV_*`/`PYTHON` 及 `LD_LIBRARY_PATH`/`PATH`/`PYTHONPATH` 旧段，显式路径优先于自动推导，`tools/xcov` 提升 `XVERIF_XCOV_PYTHON` 优先级高于通用 `PYTHON`；`xdebug/src/engine/server.cpp` 让每个 `xdebug-engine` session daemon 在 `npi_init` 前切换到专属 `sessions/<session_dir>/work`，消除多版本并发争抢共享 `npiLog`/`novas.rc`。
- **LSF / Slurm / `mcp_ssh` 架构边界与安全收口**：严格遵守 MCP LSF 不扩展 `-env all` 或 `remote_env.py` 合同（仅已加载 `xverif_lsf.env.json` 的 SDK-free LSF 更新 per-session 指纹，且 `XVERIF_TOOLCHAINS_CONFIG`/`XVERIF_DIST_DIR` 保留不被冻结覆写）；`McpSessionManager.open_session` 全程 `BaseException` 清理 `_opening` 锁；`mcp_ssh` 递归拦截 inline 配置中的敏感键名、畸形 JSON 与超 120 KiB 单 `argv` 载荷；`xverif-lsf-doctor` / `xverif-slurm-doctor` 接入多版本路由。
- **文档与 Skill 同步**：同步更新 `README.md`、`README.zh-CN.md`、`xverif_mcp/README.md`、`doc/agents/xdebug/{sessions,log}.md`、`skills/xverif` 与 `skills/xverif-admin`（新增 `references/toolchains.md`）并完成本地三处 agent skill 目录同步验收。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、`xloc`、`mcp_ssh` 以及 `xdebug` tool version 共 13 处版本号统一升级至 `1.0.15`。

## 验证

- 前置提交 `2ea4c737` 已于宿主机（`XVERIF_TEST_EXECUTION_ENV=host`）完成：
  - 12 套关联回归套件（`testinfra.unit`、`skills.{xverif,xverif_admin,public_docs}`、`xdebug.{static,session}`、`xverif_mcp.{unit,process,runtime_package,sdk_free_lsf_real_data,sdk_free_slurm_real_data,action_smoke}`）：**919 passed, 0 failed**。
  - Layer 3 双版本影子树真实 C++ 编译（含安全补丁隔离、`$(BUILD)/api/*.inc`、`check_ucapi_abi.py` 98/98 编译期检查、`toolchain-doctor --check-abi --probe` 及污染宿主环境下的真实 NPI/UCAPI 实测）：**ALL CHECKS PASSED**。
  - 前置提交 `1076139c` 已于宿主机完成 `fast` 门禁（33 套件 1,437 passed）与 `DT_RUNPATH` 覆盖实测。
- 本次发布提交仅升级版本号与发布说明（按用户指令不再重复回归）。
