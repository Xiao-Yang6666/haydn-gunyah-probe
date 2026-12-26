# K40 Pro（haydn / SM8350）Gunyah VM 探针 — 阶段 0 报告

日期：2026-12-26　设备：Redmi K40 Pro（haydn，SM8350），LineageOS 23.2（userdebug），内核 5.4.302-qgki-g7ede20c8692e，槽位 b
测试方式：`fastboot boot boot_probe.img`（临时内核，未写任何分区），测完 `adb reboot` 已恢复官方内核。

## 结论：**通**

SM8350 的 Gunyah RM 固件允许 Android HLOS 自己通过 RM RPC 创建 VM：

- `hh_hcall_hyp_identify`（`hvc #0x6000`）正常返回，haven 特性全开（cspace / doorbell / msgqueue / vic / vpm / vcpu / memextent / trace_ctrl / rootvm_channel / scheduler）。
- `VM_ALLOCATE`（0x56000001）成功：RM 回复 `rm_error=0`，分配得到 **vmid=45（0x2d）**。
- 对新 vmid 的 `VM_GET_STATE`（0x56000017）成功返回 `state=2`；`VM_GET_HYP_RESOURCES`（0x56000020）对该 vmid 回复 OK（0 条资源）。

不是"部分通"：核心问题"HLOS 能不能让 RM 建 VM"答案是能。但完整 VMM 还有不少工作（见下文），且 `VM_DEALLOCATE` 本次返回 `-EINVAL`（未查明原因，见"未决问题"），下一轮要先解决它。

## 原始返回码（开机自动电池，完整日志 `build/test1/dmesg_probe.txt`）

| 调用 | 请求 (hex) | 内核 err | raw rm_error | 回复 (hex) | 解读 |
|---|---|---|---|---|---|
| `hh_hcall_hyp_identify` hvc #0x6000 | — | ret=0 | — | api_info=0x4800000000008001, flags[0]=0x00000000100100ff, flags[1..2]=0 | api_version=1, 64bit, 小端, variant=0x48；特性位全 1（低 8 位 ff 及 0x10000000/0x1000/0x100/0x1） |
| `VM_GET_VMID` 0x56000024 | 空 | -110 (-ETIMEDOUT) | -1（未设置） | 无回复 | RM 不回应这个 msg_id（5.4 头文件里也没有此 ID；UniXNU 的 SM7675 RM 才有） |
| `VM_GET_HYP_RESOURCES` 0x56000020 | vmid=0 | -22 (-EINVAL) | **13** | — | RM 明确拒绝；13 不在 5.4 `hh_errno.h` 里（未知名） |
| `VM_GET_HYP_RESOURCES` 0x56000020 | vmid=3 (HLOS) | 0 (OK) | 0 | `00000000` | n_resource_entries=0（HLOS 自己没注册资源条目，或格式不同） |
| `VM_GET_HYP_RESOURCES` 0x56000020 | vmid=0x3f | -22 | **13** | — | 非法 vmid 同样返回 13 |
| **`VM_ALLOCATE` 0x56000001** | `00000000` `{vmid=0,rsvd=0}` | **0 (OK)** | **0** | `2d000000` | **vmid=45 (0x2d)** |
| `VM_GET_HYP_RESOURCES` 0x56000020 | vmid=45 | 0 | 0 | `00000000` | n=0（刚分配的 VM 还没资源） |
| `VM_GET_STATE` 0x56000017 | vmid=45 | 0 | 0 | `02000000` | state=2 |
| `VM_DEALLOCATE` 0x56000002 | vmid=45 | -22 (-EINVAL) | -1（未设置） | — | 见"未决问题"：按补丁代码 raw=-1 说明失败发生在 `hh_rm_send_request` 之前/之中，不是 RM 回的错 |
| `VM_ALLOCATE` 0x56000001（第二次） | `00000000` | -22 | **2** | — | RM 立即拒绝，err_code=2（5.4 枚举里是 ARG_SIZE，但更可能是"已有分配/配额"之类的拒绝；未定） |
| `GET_IDENT` 0x00000001 | 空 | -110 (ETIMEDOUT, 1.5s) | -1 | 无回复 | RM 不回应 |
| `GET_FEATURES` 0x00000002 | 空 | -110 (ETIMEDOUT, 1.5s) | -1 | 无回复 | RM 不回应 |

说明：`raw rm_error=-1` 是探针的哨兵值，表示 `hh_rm_call_timeout` 没走到"拿到 RM 回复"那一步（超时、发送失败或参数检查失败），不是 RM 返回 -1。

## dmesg 片段（`build/test1/dmesg_probe.txt` 前 54 行，bugreport 里重复出现两次）

```
haydn-gunyah-probe: probe loaded (kernel 5.4.302-qgki-g7ede20c8692e)
haydn-gunyah-probe: haven RM ready: HH_PRIMARY_VM vmid=3
haydn-gunyah-probe: === battery start (kernel 5.4.302-qgki-g7ede20c8692e) ===
haydn-gunyah-probe: == identify via haven hvc #0x6000: ret=0 api_info=0x4800000000008001
haydn-gunyah-probe: flags[0]=0x00000000100100ff flags[1]=0x0000000000000000 flags[2]=0x0000000000000000
haydn-gunyah-probe: api_version=1 big_endian=0 is_64bit=1 variant=0x48
haydn-gunyah-probe: flags0: cspace=1 doorbell=1 msgqueue=1 vic=1 vpm=1 vcpu=1 memextent=1 trace_ctrl=1 rootvm_channel=1 scheduler=1
haydn-gunyah-probe: -- VM_GET_VMID: msg_id=0x56000024 req_len=0 timeout=2000ms
haydn-gunyah-probe: -> FAIL err=-110 raw_rm_error=-1
...
haydn-gunyah-probe: -- VM_GET_HYP_RESOURCES: msg_id=0x56000020 req_len=4 timeout=2000ms
haydn-gunyah-probe: req: 03000000
haydn-gunyah-probe: -> OK rm_error=0 resp_len=4
haydn-gunyah-probe: resp: 00000000
haydn-gunyah-probe: parsed: n_resource_entries=0 body_bytes=0
...
haydn-gunyah-probe: -- VM_ALLOCATE: msg_id=0x56000001 req_len=4 timeout=3000ms
haydn-gunyah-probe: req: 00000000
haydn-gunyah-probe: -> OK rm_error=0 resp_len=4
haydn-gunyah-probe: resp: 2d000000
haydn-gunyah-probe: parsed: VM_ALLOCATE ok vmid=45 (raw=0x0000002d, resp_len=4)
haydn-gunyah-probe: (VM_GET_HYP_RESOURCES for allocated vmid=45)
haydn-gunyah-probe: -- VM_GET_HYP_RESOURCES: msg_id=0x56000020 req_len=4 timeout=2000ms
haydn-gunyah-probe: req: 2d000000
haydn-gunyah-probe: -> OK rm_error=0 resp_len=4
haydn-gunyah-probe: resp: 00000000
haydn-gunyah-probe: parsed: n_resource_entries=0 body_bytes=0
haydn-gunyah-probe: -- VM_GET_STATE(allocated): msg_id=0x56000017 req_len=4 timeout=2000ms
haydn-gunyah-probe: req: 2d000000
haydn-gunyah-probe: -> OK rm_error=0 resp_len=4
haydn-gunyah-probe: resp: 02000000
haydn-gunyah-probe: parsed: resp_len=4 first_u32=0x00000002
haydn-gunyah-probe: (VM_DEALLOCATE vmid=45)
haydn-gunyah-probe: -- VM_DEALLOCATE: msg_id=0x56000002 req_len=4 timeout=2000ms
haydn-gunyah-probe: req: 2d000000
haydn-gunyah-probe: -> FAIL err=-22 raw_rm_error=-1
haydn-gunyah-probe: -- VM_ALLOCATE: msg_id=0x56000001 req_len=4 timeout=3000ms
haydn-gunyah-probe: req: 00000000
haydn-gunyah-probe: -> FAIL err=-22 raw_rm_error=2
haydn-gunyah-probe: parsed: VM_ALLOCATE rejected err=-22 raw_rm_error=2
haydn-gunyah-probe: -- GET_IDENT: msg_id=0x00000001 req_len=0 timeout=1500ms
haydn-gunyah-probe: -> FAIL err=-110 raw_rm_error=-1
haydn-gunyah-probe: -- GET_FEATURES: msg_id=0x00000002 req_len=0 timeout=1500ms
haydn-gunyah-probe: -> FAIL err=-110 raw_rm_error=-1
haydn-gunyah-probe: === battery done ===
```

整份内核日志里没有 haven 驱动自身的 `pr_err`（如 "Failed to send on msgq"、"Failed to get the connection info for seq"），说明失败路径没有走到这些打印。

## 测试过程与限制

- 构建：GitHub Actions（`Xiao-Yang6666/haydn-gunyah-probe`，run 51869155065）→ artifact `build/run2/`：
  - `Image` sha256 `8fddc340661bc2f06d43a858082963d006ff43a3bdd26ed876e0ebc1181e1af7`
  - `boot_probe.img` sha256 `472921564f5e5de7f04f4d8874710beed60e425f0d38af7433e8a75c4158679c`（v3 boot header + 本内核 + 原 ramdisk）
- `fastboot boot boot_probe.img`：Sending 39888KB OKAY / Booting OKAY；内核起来（`5.4.302-qgki-g7ede20c8692e #1 SMP PREEMPT Sat Dec 26 00:17:17 UTC 2026`），adb 回来，`sys.boot_completed=1`。
- 读结果受限：shell 受 SELinux 限制，读 `/proc/haydn_gunyah_probe` 被拒（`avc: denied`），`dmesg` 被拒，`adb root` 被系统设置禁用（未去改）。改用 **`adb bugreport`**（dumpstate 以 root 跑，会收内核日志），探针行以 `haydn-gunyah-probe: ...` 出现在 `bugreport-*.txt` 里，从里面抽出 `build/test1/dmesg_probe.txt`。
- `/dev/gunyah`、`/dev/kvm`、`/dev/vhost*` 在 stock 内核下不存在（`build/test1/device_nodes.txt`）。sysfs 里有 `/sys/kernel/load_guestvm/boot_guestvm`（guestvm_loader）。
- 收尾：`adb reboot` 回 stock，验证内核 `#1 SMP PREEMPT Tue Dec 8 02:47:35 UTC 2026`、槽位 `_b`、`boot_completed=1`（`build/test1/after_reboot.txt`）。未 `fastboot flash`，未写任何分区。

## 未决问题（如实记录）

1. **`VM_DEALLOCATE` 返回 -EINVAL、raw=-1**：按 `hh_rm_call_timeout` 的代码，raw=-1 意味着没拿到 RM 回复就返回了：要么初始参数检查失败，要么 `hh_rm_send_request` 返回 -EINVAL（来自 `hh_msgq_send`：参数/描述符不匹配，或 `__hh_msgq_send` 超调用返回错误被映射成 -EINVAL）。源码分析没找到唯一原因，dmesg 里也没有相应 `pr_err`。同一通道上 `VM_ALLOCATE`/`VM_GET_STATE` 都成功，所以不是通道整体坏了。可能方向：该 RM 固件对 0x56000002 这个 msg_id 的请求长度/描述符处理不同（比如需要 8 字节 payload 或需要先 VM_STOP/RESET），或 haven 5.4 的 `hh_rm_send_request` 对 4 字节请求有边界问题。**下一轮优先验证**：用 `/proc` 的 `raw 56000002 <payload>` 试 8 字节请求、试 `stop`/`reset` 后再 `dealloc`，并打开 haven 的 `pr_err` 确认失败点。VM 45 本次没有释放成功。
2. **raw rm_error=13**（`VM_GET_HYP_RESOURCES` 对 vmid 0 / 0x3f）：5.4 `hh_errno.h` 里没有 13（2 是 ARG_SIZE，10 NOMEM，30 DENIED…）。像是 RM 固件更新版本的错误码（例如 ARG_INVAL 之类）。未定。
3. **第二次 `VM_ALLOCATE` 返回 raw=2**：RM 明确拒绝。可能是第一次分配的 vmid 45 未释放导致，也可能 err_code=2 在这里是别的含义。未定。
4. **`VM_GET_HYP_RESOURCES(vmid=3)` 返回 n=0**：HLOS 自己没有资源条目（5.4 的 `hh_rm_populate_hyp_res` 只在 `hh_rm_probe` 里对 primary VM 调，可能没被调用或条目格式不同）。不影响"能建 VM"的结论，但做 VMM 时需要靠 `VM_LOOKUP_HYP_CAPIDS`/`VM_LOOKUP_HYP_IRQS` 或 `VM_GET_HYP_RESOURCES(new_vmid)` 在 `VM_INIT` 后拿 capid。
5. `VM_GET_VMID`、`GET_IDENT`、`GET_FEATURES` 无回复：该 RM 不实现/不回应这些 msg_id（5.4 头文件也没有 `VM_GET_VMID`），不是故障。

## 做完整 VMM 还要做的事（按 UniXNU 流程 + 5.4 头文件）

1. **修正并验证 `VM_DEALLOCATE`**（先解决上面第 1 条），再确认 `VM_ALLOCATE` 可以反复分配/释放。
2. **内存准备**：`MEM_LEND`(0x51000012) / `MEM_SHARE`(0x51000013)（5.4 有 `hh_rm_mem_lend/share`）+ SCM `HYP_ASSIGN` 超调用（svc 0x0c，cmd 0x16，arginfo `7|(1<<4)|(1<<8)|(1<<12)`，把 HLOS 物理页 assign 给 guest vmid；UniXNU 同款）。
3. **配置并启动 VM**：`VM_CONFIG_IMAGE`(0x56000009，vmid、auth=0、mem_handle、image_offset/size、dtb_offset/size) → `VM_INIT`(0x5600000b) → `VM_START`(0x56000004)。需要准备 guest 镜像（如 Gunyah 示例或小型 Linux/裸机 ELF）和 DTB。
4. **拿新 VM 的 hyp 资源**：`VM_INIT` 后 `VM_GET_HYP_RESOURCES(new_vmid)`（必要时 `VM_LOOKUP_HYP_CAPIDS` 0x56000021 / `VM_LOOKUP_HYP_IRQS` 0x56000022），解析出 vcpu 的 capid、doorbell/msgqueue 的 capid 与 virq。
5. **doorbell / msgq 通道**：用 `hh_msgq_*`、`hh_dbl_*` 导出符号按 capid 建立与 guest 的通信（5.4 haven 有实现，但 5.4 头文件没暴露 RM 侧建通道的 msg_id，可能要从 doorbell 消息或 `VM_LOOKUP_*` 拿）。
6. **跑 vcpu**：`vcpu_run`（haven 下是 `hvc` 的 `HH_VCALL_VCPU_RUN`，UniXNU 是 0xc6008065；需从 5.4 `hh_vcpu` 实现确认本固件的 fnid/参数），处理 vcpu 退出原因（MMIO、PSCI、doorbell 等）。
7. **virtio / 设备模拟**：virtio-mmio 或 ivshmem 类共享内存 + doorbell 通知；至少一个串口/控制台输出，验证 guest 真的在跑。
8. **清理路径**：`VM_STOP`(0x56000005) → `VM_RESET`(0x56000006) → `VM_DEALLOCATE` → `MEM_RECLAIM`(0x51000015) → SCM assign 回 HLOS。
9. 替代/并行开口：`guestvm_loader`（`/sys/kernel/load_guestvm/boot_guestvm` 写 1）走 `hh_rm_vm_alloc_vmid(HH_TRUSTED_VM)` + PIL 加载 trustedvm + `hh_rm_vm_start`，可用来对照 RM 对 VM_START 的行为，但它是 TrustZone trustedvm，不是普通 EL1 guest。

## 产物索引（都在 `E:\dev\bot-6\haydn-gunyah\`）

- `probe/hh_probe.c` — 内核内置探针（开机电池 + `/proc/haydn_gunyah_probe` 交互命令）
- `scripts/apply_probe.py` — 给 5.4 内核打补丁（0 字节 payload 修复、带超时的 `hh_rm_call_timeout`、Kconfig/Makefile、拷探针）
- `scripts/build_boot.py`、`scripts/test_phone.sh`、`.github/workflows/build.yml` — 构建与 boot.img 拼装
- `build/run2/` — 成功构建的 `Image`、`boot_probe.img`、`build.log`、`config.txt`、`SHA256SUMS`
- `build/test1/` — 真机证据：`dmesg_probe.txt`（探针日志，108 行=54×2）、`bugreport.zip`、`after_reboot.txt`、`device_nodes.txt`、`access_denied.txt`、`state_before_reboot.txt`
- `notes/analysis.md` — 离线分析（5.4 haven 驱动、HVC 约定、RM 消息表、UniXNU 流程）
