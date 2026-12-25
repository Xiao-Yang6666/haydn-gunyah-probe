# 离线分析：haydn（SM8350）5.4 haven 驱动如何与 Gunyah RM 通信

依据（只读参考）：`E:\dev\bot-6\haydn-lxc\work\ksrc\kernel-src`（LineageOS 23.2 haydn，5.4.302-qgki-g7ede20c8692e）
与 `ref/UniXNU-Gunyah/kext`（SM7675 上的 UniXNU 参考实现）。

## 1. 5.4 内核里的 haven 驱动（CONFIG_HAVEN_DRIVERS=y）

- 配置：`HH_CTRL=y HH_MSGQ=y HH_RM_DRV=y HH_DBL=y QCOM_GUESTVM=y`，`MODVERSIONS=y`，`# CONFIG_MODULE_SIG is not set`，
  `# CONFIG_DEBUG_FS is not set`（所以探针用 `/proc`）。
- 设备树节点（bootloader 提供，不在内核 dts 里）：`/hypervisor` 下的 `qcom,resource-manager-1-0`（RM msgq 的 reg/irq 与 caps），
  以及 `qcom,haven-vm-id-1.0`（`qcom,vmid` → HH_PRIMARY_VM 的 vmid；有 `qcom,owner-vmid` 时表示自己是 HH_TRUSTED_VM）。
- `hh_rm_drv_probe()`（`drivers/virt/haven/hh_rm_core.c`）：
  1. `hh_msgq_probe(pdev, HH_MSGQ_LABEL_RM)` 从 DT 取 RM msgq 的 caps/irq；
  2. `hh_msgq_register(HH_MSGQ_LABEL_RM)`；
  3. 起 kthread `hh_rm_recv_task` 不停 `hh_msgq_recv()`；
  4. `hh_vm_probe()` 读 `qcom,haven-vm-id-1.0` 填 `hh_vm_table[HH_PRIMARY_VM].vmid`。
  → **RM 通道（msgq + doorbell 中断）由驱动开箱即用，不需要自己重新实现。**
- RPC：`hh_rm_call(message_id, req, req_size, &resp_size, &rm_error)`（**未导出**，声明在 `hh_rm_drv_private.h`）。
  - 头 `struct hh_rm_rpc_hdr { u8 version:4, hdr_words:4; u8 type:2, fragments:6; u16 seq; u32 msg_id; } __packed`，
    首字节 0x21（version=1, hdr_words=2），type 1=REQ / 2=RPLY / 3=NOTIF / 0=CONT。
  - 回复头 = 8 字节 hdr + `u32 err_code`（12 字节），之后是 payload。
  - `HH_MSGQ_MAX_MSG_SIZE_BYTES=240`，`HH_RM_MAX_MSG_SIZE_BYTES=232`。
  - 原版 `hh_rm_call` 用 `wait_for_completion_interruptible()`，**无超时**；`hh_rm_send_request()` 对 0 字节 payload
    会把 `num_fragments` 减成 0xffffffff → `-E2BIG`。探针补丁两处都修（`hh_rm_call_timeout()` + `if (req_buff_size)` 判断）。

## 2. HVC 调用约定

- 5.4：`_hh_hcall(fnid, args, resp)` 发 `hvc #imm16`，x0..x7 传参，返回 x0（resp0）。
  identify = `hvc #0x6000`，dbl_bind `0x6010`，dbl_send `0x6012`，msgq_bind_send `0x6017`，msgq_send `0x601B`，
  msgq_recv `0x601C`，msgq_flush `0x601D`，vcpu_affinity_set `0x603d`，trace `0x603f`，vpm `0x6045`。
  `hh_hcall_hyp_identify()` 把 x0→api_info，x1..x3→flags[0..2]，恒返回 0。
  `hh_ctrl.c` 检查 `HH_API_INFO_API_VERSION(api_info)==1`（bit0-13 version，bit14 BE，bit15 64 位，bit56-63 variant）。
  flags0：bit0 cspace，bit1 doorbell，bit2 msgqueue，bit3 vic，bit4 vpm，bit5 vcpu，bit6 memextent，bit7 trace_ctrl，
  bit16 rootvm_channel，bit28-31 scheduler。
- UniXNU（SM7675）：SMCCC 风格 `hvc #0`，x0 = `0xc6008000 | n`（identify `0xc6008000`，dbl_send `0xc6008012`，
  msgq_send `0xc600801b`，msgq_recv `0xc600801c`，vcpu_run `0xc6008065`），vendor hyp uid `0x8600ff01`；也试过 `smc` 回退。
  低 12 位与 5.4 fnid 的 0x?? 位段对应（0x6000 ↔ 0xc6008000）。
  → haydn 上以 5.4 驱动实际在用的 `hvc #0x6000` 为主；SMCCC 风格只做 `/proc` 可选命令 `smccc`，不放进开机默认电池。

## 3. RM 消息 ID 与载荷（5.4 头文件 + UniXNU 常量）

| 名字 | msg_id | 请求 | 回复 |
|---|---|---|---|
| GET_IDENT | 0x00000001 | 空 | 未知（dump raw） |
| GET_FEATURES | 0x00000002 | 空 | 未知（dump raw） |
| VM_ALLOCATE | 0x56000001 | `{u16 vmid; u16 reserved;}` (4B，传 0) | `{u32 vmid;}` |
| VM_DEALLOCATE | 0x56000002 | `{u16 vmid; u16 reserved;}` | — |
| VM_START | 0x56000004 | `{u16 vmid; u16 reserved;}` | — |
| VM_STOP | 0x56000005 | `{u16 vmid; u16 flags; u32 stop_reason;}` | — |
| VM_RESET | 0x56000006 | `{u16 vmid; u16 reserved;}` | — |
| VM_CONFIG_IMAGE | 0x56000009 | UniXNU：vmid, auth=0, mem_handle, image_offset, image_size, dtb_offset, dtb_size | — |
| VM_INIT | 0x5600000b | {vmid,...} | — |
| VM_GET_STATE | 0x56000017 | `{u16 vmid; u16 reserved;}` | 未知（dump raw） |
| VM_GET_HYP_RESOURCES | 0x56000020 | `{u16 vmid; u16 reserved;}` | `{u32 n; entries[]}`；5.4 条目 28B（type u8, rsvd u8, partner_vmid u16, handle u32, label u32, cap_lo u32, cap_hi u32, virq_handle u32, virq u32），UniXNU/SM7675 按 44B 解析（rtype@0, label@8, cap@12）→ 探针 dump 原始 32-bit words，按 `body_bytes/n` 推出条目大小离线解 |
| VM_GET_VMID | 0x56000024 | 空（UniXNU 这样发） | `{u32 vmid;}` 猜测 |
| MEM_LEND / SHARE / RELEASE / RECLAIM | 0x51000012 / 0x51000013 / 0x51000014 / 0x51000015 | — | — |

资源类型：DB_TX 0、DB_RX 1、MQ_TX 2、MQ_RX 3、VCPU 4、VPMGRP 5。
错误码：Haven 标准 errno 在 `include/linux/haven/hh_errno.h`；`hh_remap_error()` 把 RM err_code 映射为 Linux errno。

## 4. UniXNU（SM7675）完整流程（对照）

identify → VM_GET_VMID(0x24, 空) → VM_ALLOCATE(0x01, {0,0}) → SCM assign（把 HLOS 内存块 assign 给 guest，svc 0x0c cmd 0x16，
arginfo 7|(1<<4)|(1<<8)|(1<<12)）→ MEM_LEND(0x12, ACL guest vmid perms 7, SGL) → SCM assign shm → MEM_SHARE(0x13) →
VM_CONFIG_IMAGE(0x09) → VM_INIT(0x0b) → VM_GET_HYP_RESOURCES(0x20) → VM_START(0x04) → `vcpu_run`(0xc6008065)；
拆：VM_STOP(0x05 {vmid, flags=1, reason=1}) → VM_RESET(0x06) → VM_DEALLOCATE(0x02) → MEM_RECLAIM(0x15) → SCM assign 回。
常量：RM_MANAGED_VMID 0x3a，HLOS VMID 3。

## 5. haydn 阶段 0 探针的调用序列（开机默认电池）

1. `hh_hcall_hyp_identify`（hvc #0x6000）→ api_info、flags、解码位；
2. `VM_GET_VMID`(0x56000024, 空)；
3. `VM_GET_HYP_RESOURCES`(0x56000020) 查 vmid 0（自己）、3（HLOS）、0x3f（非法，取错误码）；
4. `VM_ALLOCATE`(0x56000001, {0,0})，超时 3s：
   - 成功 → 解析 vmid → 对该 vmid 发 `VM_GET_HYP_RESOURCES`、`VM_GET_STATE` → `VM_DEALLOCATE`(0x56000002)；
   - 再 `VM_ALLOCATE` 一次 → `VM_DEALLOCATE`，看 vmid 分配规律；
   - 失败 → 打印 err / raw rm_error；
5. `GET_IDENT`(0x1)、`GET_FEATURES`(0x2)（各 1.5s 超时，拿不到回复即超时）。

可选（`/proc/haydn_gunyah_probe` 写入）：`identify`、`smccc`、`getvmid`、`hypres <vmid>`、`alloc`、`dealloc <vmid>`、
`state <vmid>`、`start <vmid>`、`stop <vmid>`、`reset <vmid>`、`raw <hex_msgid> [hex_payload]`、`runall`、`clear`。

## 6. 构建

- 工具链：clang-r563880c（android-16.0.0_r4 sparse checkout，与官方 23.2 内核编译器 ID 一致）。
- 内核：LineageOS `android_kernel_xiaomi_sm8350` @ 7ede20c8692e0e0fc044754429e33cfd1d75c40d，`.scmversion=-g7ede20c8692e`
  → `kernel.release = 5.4.302-qgki-g7ede20c8692e`（与手机现运行内核 vermagic 一致，vendor 模块可加载）。
- 配置：原厂配置 + `CONFIG_HH_PROBE=y`，关 `DEBUG_INFO`（只影响调试信息，加速链接）。
- `make ... -j1 Image` → `build_boot.py` 用官方 boot.img 的 v3 header（kernel_size/ramdisk_size 更新）+ 原 ramdisk 拼 `boot_probe.img`。
- 测试：`fastboot boot boot_probe.img`（临时内核，不写分区），读 `/proc/haydn_gunyah_probe` 和 dmesg，`adb reboot` 恢复。

## 7. 其他开口

- `drivers/soc/qcom/guestvm_loader.c`（`CONFIG_QCOM_GUESTVM=y`，DT `qcom,guestvm_loader`，image_to_be_loaded="trustedvm"）：
  sysfs `/sys/kernel/load_guestvm/boot_guestvm` 写 1 → `hh_rm_vm_alloc_vmid(HH_TRUSTED_VM)` → `subsystem_get("trustedvm")`（PIL 加载
  trustedvm 固件）→ `hh_rm_vm_start(vmid)`。这是内核里**已有的**"RM 分配 VMID + 启动 VM"路径，可作 VM_ALLOCATE 不通时的替代验证
  （它用的是 `hh_rm_vm_alloc_vmid` 导出符号，走同一个 RM VM_ALLOCATE 消息）。
- 导出符号：`hh_rm_vm_alloc_vmid`、`hh_rm_vm_start`、`hh_rm_get_vmid`、`hh_rm_populate_hyp_res`、`hh_rm_mem_lend/share/...`、`hh_msgq_*`。
