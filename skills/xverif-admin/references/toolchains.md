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
  - 在条目的 `build` 字段配置 `cxx`、`cxxflags`、`ldflags`、`source_dir`（独立适配 `git worktree`）或 `patch`（在临时隔离副本中打补丁编译，不污染主工作树）。
  - `make clean` 不删除 `dist/`；仅显式 `make dist-clean` 或 `make dist-clean-toolchain TOOLCHAIN_ID=<key>` 清理。
  - `xcov` 构建会自动执行 `xcov/tools/check_ucapi_abi.py` 对照目标 `$VCS_HOME/linux64/include/covdb_user.h` 校验常量，若老版本 VCS enum 漂移立即暴露。
  - 运行时读取 `build_manifest.json` 仅作溯源展示，不强卡不同版本必须来自同一 git commit。

## 2. 配置与路由规则

环境变量 `XVERIF_TOOLCHAINS_CONFIG` 接受 JSON 文件路径（推荐）或 inline JSON 字符串（`schema_version: "xverif-toolchains.v1"`）：
- 条目 key 为版本号或项目组 profile 名；省略 `vcs_version`/`verdi_version` 时默认都等于 key；省略 `xdebug_bin`/`xcov_bin` 时默认取 `<dist_root>/<key>/{xdebug,xcov}`。
- 探测（纯 Python、零 EDA/license 依赖）：
  - `daidir`：`debug_dump/.version`、`kdbresolverLog/compiler.log`、`*.kdb`、`.vcs.timestamp`；
  - `.fsdb`/`.vf`：解析 `.vf` 首个成员后仅读 `.fsdb` 前 16KB 未压缩头；
  - `.vdb`：`.vdb_version` 与 `vcmArguments.xml`（支持 zstd）；纯功能覆盖率 `.vdb` 无版本号时发 warning 并使用 `default`。
- 路由优先级：
  1. 显式 `toolchain` 参数（仅 MCP/UDS `session_open` 支持）直接命中；
  2. 同时提供 `daidir` 与 `fsdb` 时以 `daidir` 为准（若 `fsdb` 版本不同附加 warning）；
  3. 精确匹配 `(vcs_version, verdi_version)` 对；
  4. 若该版本对不在配置内，发出 `warning` 并尝试按 `vcs_version` 匹配打开，打开失败按正常错误返回且保留 `warning`；
  5. 未命中任何配置或二进制缺失时立即 fail-fast 报错，不静默回退宿主机未知环境。
- 环境隔离：子进程自动剥离宿主机旧 `VERDI_HOME`/`VCS_HOME`/`NOVAS_HOME` 与旧 `LD_LIBRARY_PATH`/`PATH` 段，前置目标 NPI/Qt5/SSL 与 `bin` 路径；LSF 下自动启用 `-env all` 并按该 session 实际环境做 `remote_env` 指纹校验；SDK-free CLI 将 warning 写日志并输出到 `stderr`（不污染 `stdout`）。

## 3. 诊断与现场验收

```bash
tools/xverif-toolchain-doctor --config /path/to/toolchains.json --check-abi \
  --probe /path/to/simv.daidir --probe /path/to/waves.fsdb --probe /path/to/simv.vdb
```
