# AHB SVT VIP real-wave fixture

本 fixture 通过厂商安装目录自带的 AHB UVM 测试平台产出真实 AHB FSDB，
运行 `directed_test`。

本目录不复制任何厂商安装内容，只保留 Makefile、config 和 manifest，
仿真源固定为 `$SVT_AMBA_VIP_HOME` 下的安装内容。

环境包含：

- 1 个 active AHB master + 1 个 active AHB slave（VIP 默认 example 拓扑）；
- `directed_test` 的定向读写序列，固定 seed 11；
- 200 笔写 + 200 笔读，共 400 笔 completed transfer，0 error，0 wait cycle；
- 真实 VCS FSDB（`+define+WAVES_FSDB`）和仿真日志。

依赖 `DESIGNWARE_HOME`、`SVT_AMBA_VIP_HOME`、`SVT_COMMON_HOME`。

```bash
pytest --xverif-gate nightly --xverif-suite xdebug.ahb_vip
```

也可以只生成波形：

```bash
pytest --xverif-prepare xdebug.ahb_vip
```

`manifest.json` 定义固定 seed、资源路径和预期 transfer 数。
