# AHB SVT VIP real-wave fixture

自建 AHB testbench，master 与 slave agent 都 active，用 VIP 对打产出真实 AHB FSDB。
不复制任何厂商安装内容：编译只通过 `$SVT_AMBA_VIP_HOME`、`$SVT_COMMON_HOME`、
`$DESIGNWARE_HOME` 引用头文件。

结构：

- `ahb_vip_pkg.sv`：包，包含 slave 响应序列、master 序列、env 与 test；
- `tb/ahb_vip_fixture_top.sv`：时钟/复位、`svt_ahb_if`、`run_test()`、FSDB dump；
- `tb/ahb_dut_wrapper.sv`：pin 级 pass-through，把 master 请求接到 slave、把
  slave 响应接回 master；
- `env/ahb_tb_env.sv`：`svt_ahb_system_env` 容器；
- `seq/ahb_slave_mem_response_seq.sv`：接管 slave 响应，内置内存、按地址注入
  0..3 wait state、在 `0xF0` 注入 ERROR；
- `seq/ahb_vip_sequence.sv`：master 定向激励，前几笔为固定功能基线并覆盖
  SINGLE/INCR4/INCR8/WRAP4 与 8/16/32bit size，其余铺满到 5000 笔，
  交替 secure/non-secure；
- `tests/ahb_vip_test.sv`：1 master + 1 slave 的 active 配置与序列启动。

编译宏：`SVT_AHB_DISABLE_IMPLICIT_BUS_CONNECTION`、`SVT_AHB_EXCLUDE_BUS_VIP`，
配合 wrapper 做显式连线，避免使用未驱动的 `*_bus` 网络。

产出：`waves.fsdb`、`simv.daidir`、`sim.log`，日志固定行
`AHB VIP fixture completed: writes=2508 reads=2492 errors=27 total=5000`。

环境：`SVT_AMBA_VIP_HOME`、`SVT_COMMON_HOME`、`DESIGNWARE_HOME` 必须设置，
`make check-env` 会在缺失时直接失败。
