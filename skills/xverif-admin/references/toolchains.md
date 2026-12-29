# 多版本 VCS/Verdi 工具链构建与路由

当站点存在多套 VCS/Verdi 安装且不同历史 `daidir`/`.fsdb`/`.vdb` 存在跨版本兼容限制时，使用统一分版本编译产物目录 + `XVERIF_TOOLCHAINS_CONFIG` 为 MCP（direct/LSF/Slurm/`mcp_ssh`）和 SDK-free CLI（`xdebug_lsf`/`xcov_lsf`/`xdebug_slurm`/`xcov_slurm`）启用按 session 隔离路由。

未设置 `XVERIF_TOOLCHAINS_CONFIG` 时，全部入口 100% 保持原有单版本行为。

## 1. 统一编译输出目录与源码适配

- 产物目录默认 `<XVERIF_HOME>/dist/<version_key>/`（可通过 `XVERIF_DIST_DIR` 或 JSON `dist_root` 指向 NFS 共享路径，供 LSF/Slurm 计算节点访问）：
  - `xdebug`、`libexec/xdebug-engine`、`xcov`、`build_manifest.json`
- 单版本隔离构建：
  ```bash
  make dist TOOLCHAIN_ID=X-2025.06-SP1 XVERIF_DIST_DIR=/shared/xverif/dist
  ```
- 批量构建（读取 `toolchains.json`）：
  ```bash
  python tools/build_toolchains.py --config /path/to/toolchains.json
  python tools/build_toolchains.py --config /path/to/toolchains.json --only V-2023.12-SP2
  ```
- **不同版本需改源码/编译器时**：
  - 在条目的 `build` 字段配置 `cxx`、`cxxflags`、`ldflags`、`source_dir`（独立适配 `git worktree`；若其包含 `xdebug/specs/actions/actions.yaml` 且未显式设 `XVERIF_HOME`，运行时自动将其作为该版本的 `XVERIF_HOME`）或 `patch`（校验拒绝 `..`/绝对路径/符号链接与非普通文件 mode 后，在临时隔离副本中安全打补丁编译，不污染主工作树；注意 `patch` 临时副本构建后即销毁，仅适用于 C++/Makefile 编译适配，若需改动运行时读取的 `xdebug/specs`/`schemas/` 请使用持久化 `build.source_dir`）。
  - `make clean` 不删除 `dist/`，但无 `TOOLCHAIN_ID` 时会连带删除 `xdebug/build` 与 `xcov/build`（含 `build/toolchains/` 中间编译缓存）；仅清理单版本缓存与产物使用 `make dist-clean-toolchain TOOLCHAIN_ID=<key>`，清理全部产物使用 `make dist-clean`。
  - `xcov` 构建会自动执行 `xcov/tools/check_ucapi_abi.py`（纯编译期 `static_assert` 校验 98 项 UCAPI 常量，不在 `/tmp` 生成/运行可执行文件，免疫 `noexec /tmp`），若老版本 VCS enum 漂移立即暴露。
  - 运行时读取 `build_manifest.json` 仅作溯源展示，不强卡不同版本必须来自同一 git commit；分次运行 `--targets xdebug` / `--targets xcov` 会合并保留 `targets`。

## 2. 配置与路由规则

环境变量 `XVERIF_TOOLCHAINS_CONFIG` 接受 JSON 文件路径（推荐）或 inline JSON 字符串（`schema_version: "xverif-toolchains.v1"`）；关闭多版本必须 `unset XVERIF_TOOLCHAINS_CONFIG`（空串 `""` 会 fail-closed 报错）：
- 条目 key 为版本号或项目组 profile 名；省略 `vcs_version`/`verdi_version` 时默认都等于 key；省略 `xdebug_bin`/`xcov_bin` 时默认取 `<dist_root>/<key>/{xdebug,xcov}`；`XVERIF_XCOV_BACKEND=urg` 时固定解析条目 `XVERIF_HOME` 下的 `tools/xcov`。
- 当配置 **2 个及以上** toolchain 时，所有无资源请求（`xverif_tools`、`*_list_actions`、`*_get_schema`、`requires:none` query、`xdebug_lsf -h`、`xverif-lsf-doctor`/`xverif-slurm-doctor`）要求配置顶层 `"default"`，否则 fail-closed 返回 `TOOLCHAIN_DEFAULT_REQUIRED`（仅配置 1 个 toolchain 时自动使用该唯一条目）。
- 探测（纯 Python、零 EDA/license 依赖）：
  - `daidir`：`debug_dump/.version`、`kdbresolverLog/compiler.log`、`*.kdb`、`.vcs.timestamp`（兼容 `Verdi_X-2025.06-SP1` / `vcs_V-2023.12-SP2` 等下划线命名并过滤非版本路径段）；
  - `.fsdb`/`.vf`：按序解析 `.vf` 成员（跳过无版本头分片）并读 `.fsdb` 前 32KB 未压缩头；
  - `.vdb`：`.vdb_version` 与 `vcmArguments.xml`（支持 zstd/gzip 有界解压）；纯功能覆盖率 `.vdb` 无版本号时发 warning 并使用 `default`。
- 路由优先级：
  1. 显式 `toolchain` 参数（仅 MCP/UDS `session_open` 支持）直接命中；
  2. 同时提供 `daidir` 与 `fsdb` 时冲突以 `daidir` 为准（附 warning），若 `daidir` 缺失某一维度（如非 `-kdb` 编译缺 Verdi 版本）则由 `fsdb` 补全；
  3. 精确匹配 `(vcs_version, verdi_version)` 对（多个自定义 profile 共享同一版本对时 fail-closed 报 `TOOLCHAIN_AMBIGUOUS`）；
  4. 若该版本对不在配置内，发出 `warning` 并尝试按 `vcs_version` 匹配打开，打开失败按正常错误返回且保留 `warning`；
  5. 未命中任何配置或二进制缺失时立即 fail-fast 报错，不静默回退宿主机未知环境。
- 环境隔离与调度器边界：
  - 子进程自动按 `normpath` 与 `realpath` 剥离宿主机旧 `VERDI_HOME`/`VCS_HOME`/`NOVAS_HOME`/`XVERIF_XCOV_VERDI_HOME`/`XVERIF_XCOV_BACKEND`/`XVERIF_XCOV_PYTHON`/`XVERIF_XCOV_UCAPI_LIB`/`XVERIF_XCOV_UCAPI_HOME`/`XVERIF_XCOV_SCHEMA_DIR`、宿主 `PYTHON` 与旧 `LD_LIBRARY_PATH`/`PATH`/`PYTHONPATH` 段；将条目中显式配置的 `LD_LIBRARY_PATH`/`PATH` 置于自动推导的 NPI/Qt5/SSL、`$VCS_HOME/linux64/lib` 与 `bin` 之前；条目 `env` 中声明的所有自定义站点变量全部透传到 `xdebug`/`xdebug-engine`/`xcov`；每个 `xdebug-engine` session daemon 在独立工作目录 `sessions/<session_dir>/work` 中启动，避免并发多版本争抢共享 `npiLog`/`novas.rc`。
  - **MCP LSF** 与 **Slurm** 仅通过子进程环境传递该 session 清洗后的 `child_env`，**不**启用 `-env all` 或 `remote_env` 指纹校验；仅当 **SDK-free LSF** 已加载 `xverif_lsf.env.json` 时才为该 session 更新 `remote_env` 指纹（且 `XVERIF_TOOLCHAINS_CONFIG`/`XVERIF_DIST_DIR` 属于保留变量，不会被 `xverif_lsf_env_capture` 冻结进 `xverif_lsf.env.json`）。SDK-free CLI 将 warning 写日志并输出到 `stderr`（不污染 `stdout`）。
  - **`mcp_ssh` 远端模式**：推荐在远端 EDA 主机保存 `0600` JSON 配置文件并将 `XVERIF_TOOLCHAINS_CONFIG` 设为该**远端绝对路径**；`mcp_ssh` 本地会拦截包含敏感变量名（如 `TOKEN`/`PASSWORD`/`SECRET`/`KEY`）或超过 120 KiB 单参数安全上限的 inline JSON。

## 3. 诊断与现场验收

```bash
tools/xverif-toolchain-doctor --config /path/to/toolchains.json --check-abi \
  --probe /path/to/simv.daidir --probe /path/to/waves.fsdb --probe /path/to/simv.vdb
```

`--check-abi` 尊重每个条目的 `build.source_dir`/`patch`/`cxxflags`（NPI 探针使用 `-std=c++11`，UCAPI 探针使用编译期 `static_assert`）；`XVERIF_XCOV_BACKEND=urg` 条目校验仓库 `tools/xcov` 而不强求 C++ `xcov` 二进制。
