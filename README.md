# haydn-gunyah-probe

Redmi K40 Pro（haydn / SM8350）Gunyah RM 探针（阶段 0）。

问题：**SM8350（haydn）的 Gunyah RM 固件是否允许 Android HLOS（primary VM）自己创建 VM？**

做法：在 LineageOS 23.2 官方 haydn 内核（5.4.302-qgki-g7ede20c8692e，commit 7ede20c8692e）里内置一个探针
`CONFIG_HH_PROBE`（`probe/hh_probe.c`），复用内核已有的 haven RM msgq/doorbell 通道，在开机后自动：

1. `hh_hcall_hyp_identify()`（`hvc #0x6000`）打印 api_info / flags；
2. 经 RM 通道发 `VM_GET_VMID`(0x56000024)、`VM_GET_HYP_RESOURCES`(0x56000020，分别查 vmid 0 / 3 / 0x3f)、
   `VM_ALLOCATE`(0x56000001)、`VM_GET_STATE`(0x56000017)、`VM_DEALLOCATE`(0x56000002)、`GET_IDENT`/`GET_FEATURES`，
   每条都打印原始 err / rm_error / resp_len / 十六进制响应；
3. 结果写 dmesg（前缀 `haydn-gunyah-probe:`）和 `/proc/haydn_gunyah_probe`（读 = 日志，写 = 额外命令）。

## 目录

- `probe/hh_probe.c` — 探针源码（放到 `drivers/virt/haven/hh_probe.c`）
- `scripts/apply_probe.py` — 给内核树打补丁：`hh_rm_core.c`（修 0 字节 payload 的 num_fragments 下溢 + 新增带超时的
  `hh_rm_call_timeout()`）、`hh_rm_drv_private.h`、`Kconfig`、`Makefile`，并拷入探针
- `scripts/build_boot.py` — 用官方 boot.img 的 v3 header + ramdisk 拼出 `boot_probe.img`
- `config/stock-haydn-23.2-20261201.config` — LineageOS 23.2 haydn 原厂内核配置（构建时 + `CONFIG_HH_PROBE=y`，关 `DEBUG_INFO`）
- `base/boot_header.bin`、`base/ramdisk.bin` — 从 LineageOS 23.2 boot.img 提取的 v3 header（4KB）与 ramdisk
- `.github/workflows/build.yml` — GitHub Actions 构建（ubuntu-24.04，clang-r563880c，`-j1 Image`）
- `notes/analysis.md` — 离线分析（5.4 haven 驱动、HVC 映射、UniXNU 流程、haydn 调用序列）
- `REPORT.md` — 结论（先写结论）

## 测试

构建产物 `boot_probe.img` 只通过 `fastboot boot` 临时启动，不写任何分区：

```
fastboot boot boot_probe.img
adb shell cat /proc/haydn_gunyah_probe
adb shell dmesg | grep haydn-gunyah-probe
adb shell 'echo runall > /proc/haydn_gunyah_probe'
adb shell 'echo smccc > /proc/haydn_gunyah_probe'   # 可选，SMCCC 风格 identify
adb reboot                                           # 恢复
```

## 安全

不刷任何分区（boot_a/boot_b/vbmeta/abl/xbl/hyp 等），不碰 modem/persist/devinfo，不锁 BL。
