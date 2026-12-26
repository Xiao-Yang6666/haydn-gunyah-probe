// SPDX-License-Identifier: GPL-2.0-only
/*
 * haydn-gunyah-probe.c - Stage-0 probe for the Qualcomm Gunyah Resource
 * Manager (RM) on Redmi K40 Pro (haydn / SM8350), built into the
 * LineageOS 23.2 (5.4.302-qgki) kernel as CONFIG_HH_PROBE.
 *
 * Question answered: does the SM8350 Gunyah RM allow the Android primary
 * VM (HLOS) to create a VM (VM_ALLOCATE) on its own?
 *
 * It reuses the in-kernel haven RM transport: the RM msgq/doorbell channel
 * is already set up by hh_rm_drv_probe() from the /hypervisor DT node, and
 * hh_rm_call_timeout() (added in hh_rm_core.c by scripts/apply_probe.py)
 * sends an arbitrary RM RPC with a bounded wait.  Results go to dmesg and
 * to /proc/haydn_gunyah_probe (read = log, write = run a command).
 */
#define pr_fmt(fmt) "haydn-gunyah-probe: " fmt

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/delay.h>
#include <linux/workqueue.h>
#include <linux/ktime.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/version.h>
#include <generated/utsrelease.h>
#include <linux/haven/hcall.h>
#include <linux/haven/hh_common.h>
#include <linux/haven/hh_errno.h>
#include <linux/haven/hh_msgq.h>
#include <linux/haven/hh_rm_drv.h>

#include "hh_rm_drv_private.h"

/* RM RPC message IDs (from 5.4 hh_rm_drv_private.h + upstream Gunyah) */
#define HP_RM_MSG_GET_IDENT		0x00000001
#define HP_RM_MSG_GET_FEATURES		0x00000002
#define HP_RM_MSG_VM_ALLOCATE		0x56000001
#define HP_RM_MSG_VM_DEALLOCATE		0x56000002
#define HP_RM_MSG_VM_START		0x56000004
#define HP_RM_MSG_VM_STOP		0x56000005
#define HP_RM_MSG_VM_RESET		0x56000006
#define HP_RM_MSG_VM_GET_STATE		0x56000017
#define HP_RM_MSG_VM_GET_HYP_RES	0x56000020
#define HP_RM_MSG_VM_GET_VMID		0x56000024

/* SMCCC-style vendor hyp identify used by UniXNU-Gunyah on SM7675 */
#define HP_SMCCC_HYP_IDENTIFY		0xc6008000ULL

#define HP_LOG_SIZE	32768
#define HP_MAX_RESP	512

static char hp_log[HP_LOG_SIZE];
static size_t hp_log_len;
static DEFINE_MUTEX(hp_lock);
static int hp_last_alloc_vmid = -1;

/* ------------------------------------------------------------------ */
/* Log buffer (dmesg + /proc)                                          */
/* ------------------------------------------------------------------ */

static void hp_log_line(const char *fmt, ...)
{
	char buf[400];
	va_list args;
	int n;

	va_start(args, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	if (n < 0)
		return;
	if (n >= (int)sizeof(buf))
		n = sizeof(buf) - 1;
	buf[n] = '\0';

	pr_info("%s\n", buf);

	mutex_lock(&hp_lock);
	if (hp_log_len + n + 1 < HP_LOG_SIZE) {
		memcpy(hp_log + hp_log_len, buf, n);
		hp_log_len += n;
		hp_log[hp_log_len++] = '\n';
		hp_log[hp_log_len] = '\0';
	}
	mutex_unlock(&hp_lock);
}

static void hp_log_hex(const char *tag, const void *data, size_t len)
{
	const u8 *p = data;
	char line[256];
	size_t i, pos = 0;

	if (!len) {
		hp_log_line("%s: (empty)", tag);
		return;
	}
	for (i = 0; i < len; i++) {
		if (pos > sizeof(line) - 4) {
			line[pos] = '\0';
			hp_log_line("%s: %s", tag, line);
			pos = 0;
		}
		pos += scnprintf(line + pos, sizeof(line) - pos, "%02x", p[i]);
	}
	if (pos) {
		line[pos] = '\0';
		hp_log_line("%s: %s", tag, line);
	}
}

/* ------------------------------------------------------------------ */
/* RM RPC helper                                                       */
/* ------------------------------------------------------------------ */

struct hp_rm_result {
	int err;		/* 0 ok, negative errno (includes remapped rm_error) */
	int rm_error;		/* raw RM err_code from reply header, -1 if none */
	size_t resp_len;	/* payload length after the 12-byte reply header */
	u8 resp[HP_MAX_RESP];
};

static void hp_rm_call(const char *name, u32 msg_id, const void *req,
		       size_t req_len, unsigned long timeout_ms,
		       struct hp_rm_result *out)
{
	void *resp;
	size_t resp_len = 0;
	int rm_error = -1;
	u8 dummy = 0;
	const void *rq = req ? req : &dummy;

	memset(out, 0, sizeof(*out));
	out->rm_error = -1;

	hp_log_line("-- %s: msg_id=0x%08x req_len=%zu timeout=%lums",
		    name, msg_id, req_len, timeout_ms);
	if (req_len)
		hp_log_hex("   req", rq, req_len);

	resp = hh_rm_call_timeout(msg_id, (void *)rq, req_len, &resp_len,
				  &rm_error, timeout_ms);
	out->rm_error = rm_error;
	if (IS_ERR(resp)) {
		out->err = PTR_ERR(resp);
		hp_log_line("   -> FAIL err=%d raw_rm_error=%d",
			    out->err, rm_error);
		return;
	}
	out->err = 0;
	out->resp_len = resp_len;
	if (resp && resp_len) {
		size_t copy = min_t(size_t, resp_len, sizeof(out->resp));

		memcpy(out->resp, resp, copy);
	}
	hp_log_line("   -> OK rm_error=%d resp_len=%zu", rm_error, resp_len);
	if (resp && resp_len)
		hp_log_hex("   resp", resp, min_t(size_t, resp_len, 128));
	kfree(resp);
}

static void hp_hex_words(const char *tag, const u8 *p, size_t len)
{
	char line[256];
	size_t i, pos = 0;

	for (i = 0; i + 4 <= len; i += 4) {
		u32 w;

		memcpy(&w, p + i, 4);
		if (pos > sizeof(line) - 12) {
			line[pos] = '\0';
			hp_log_line("%s: %s", tag, line);
			pos = 0;
		}
		pos += scnprintf(line + pos, sizeof(line) - pos, "[%02zu]=%08x ",
				 i, w);
	}
	if (pos) {
		line[pos] = '\0';
		hp_log_line("%s: %s", tag, line);
	}
}

/* ------------------------------------------------------------------ */
/* Individual probes                                                   */
/* ------------------------------------------------------------------ */

static void hp_test_identify(void)
{
	struct hh_hcall_hyp_identify_resp resp;
	u64 flags0;
	int ret;

	memset(&resp, 0, sizeof(resp));
	ret = hh_hcall_hyp_identify(&resp);
	flags0 = resp.flags[0];
	hp_log_line("== identify via haven hvc #0x6000: ret=%d api_info=0x%016llx",
		    ret, (u64)resp.api_info);
	hp_log_line("   flags[0]=0x%016llx flags[1]=0x%016llx flags[2]=0x%016llx",
		    (u64)resp.flags[0], (u64)resp.flags[1], (u64)resp.flags[2]);
	hp_log_line("   api_version=%u big_endian=%u is_64bit=%u variant=0x%x",
		    (u32)(resp.api_info & 0x3fff),
		    (u32)((resp.api_info >> 14) & 1),
		    (u32)((resp.api_info >> 15) & 1),
		    (u32)((resp.api_info >> 56) & 0xff));
	hp_log_line("   flags0: cspace=%u doorbell=%u msgqueue=%u vic=%u vpm=%u vcpu=%u memextent=%u trace_ctrl=%u rootvm_channel=%u scheduler=%u",
		    (u32)(flags0 & 1), (u32)((flags0 >> 1) & 1),
		    (u32)((flags0 >> 2) & 1), (u32)((flags0 >> 3) & 1),
		    (u32)((flags0 >> 4) & 1), (u32)((flags0 >> 5) & 1),
		    (u32)((flags0 >> 6) & 1), (u32)((flags0 >> 7) & 1),
		    (u32)((flags0 >> 16) & 1), (u32)((flags0 >> 28) & 0xf));
}

/* Opt-in: UniXNU-style SMCCC HVC64 (hvc #0, function id in x0). */
static void hp_test_smccc_identify(void)
{
	register u64 x0 asm("x0") = HP_SMCCC_HYP_IDENTIFY;
	register u64 x1 asm("x1") = 0;
	register u64 x2 asm("x2") = 0;
	register u64 x3 asm("x3") = 0;
	register u64 x4 asm("x4") = 0;
	register u64 x5 asm("x5") = 0;

	asm volatile("hvc #0"
		     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5)
		     :
		     : "memory", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
		       "x13", "x14", "x15", "x16", "x17");
	hp_log_line("== identify via SMCCC hvc #0 x0=0xc6008000: a0=0x%016llx a1=0x%016llx a2=0x%016llx a3=0x%016llx",
		    (u64)x0, (u64)x1, (u64)x2, (u64)x3);
}

static void hp_test_getvmid(void)
{
	struct hp_rm_result r;
	u32 v = 0;

	hp_rm_call("VM_GET_VMID", HP_RM_MSG_VM_GET_VMID, NULL, 0, 2000, &r);
	if (!r.err && r.resp_len >= 4) {
		memcpy(&v, r.resp, 4);
		hp_log_line("   parsed: self vmid=%u (raw=0x%08x)", v & 0xffff, v);
	}
}

static void hp_test_hypres(u16 vmid, const char *what)
{
	struct hp_rm_result r;
	u32 req = vmid; /* { u16 vmid; u16 reserved; } */
	u32 n = 0;
	size_t body, esz, i;

	hp_log_line("   (VM_GET_HYP_RESOURCES for %s vmid=%u)", what, vmid);
	hp_rm_call("VM_GET_HYP_RESOURCES", HP_RM_MSG_VM_GET_HYP_RES, &req, 4,
		   2000, &r);
	if (r.err || r.resp_len < 4) {
		if (r.err)
			hp_log_line("   parsed: failed err=%d rm_error=%d",
				    r.err, r.rm_error);
		return;
	}
	memcpy(&n, r.resp, 4);
	body = r.resp_len - 4;
	hp_log_line("   parsed: n_resource_entries=%u body_bytes=%zu",
		    n, body);
	if (!n || !body)
		return;
	esz = body / n;
	hp_log_line("   parsed: entry_size=%zu (5.4 struct=28, UniXNU/SM7675=44)",
		    esz);
	/* Raw words per entry: interpretable offline for any entry size. */
	for (i = 0; i < n && (i + 1) * esz <= body && i < 32; i++) {
		char tag[32];

		scnprintf(tag, sizeof(tag), "   entry[%zu]", i);
		hp_hex_words(tag, r.resp + 4 + i * esz, esz);
	}
}

static void hp_test_simple(const char *name, u32 msg_id, u16 vmid,
			   unsigned long timeout_ms)
{
	struct hp_rm_result r;
	u32 req = vmid; /* { u16 vmid; u16 reserved; } */

	hp_rm_call(name, msg_id, &req, 4, timeout_ms, &r);
	if (!r.err && r.resp_len) {
		u32 w = 0;

		if (r.resp_len >= 4)
			memcpy(&w, r.resp, 4);
		hp_log_line("   parsed: resp_len=%zu first_u32=0x%08x",
			    r.resp_len, w);
	}
}

static bool hp_test_allocate(u16 *vmid_out)
{
	struct hp_rm_result r;
	u32 req = 0; /* { u16 vmid = 0; u16 reserved = 0; } */
	u32 vmid = 0;

	hp_rm_call("VM_ALLOCATE", HP_RM_MSG_VM_ALLOCATE, &req, 4, 3000, &r);
	if (r.err) {
		hp_log_line("   parsed: VM_ALLOCATE rejected err=%d raw_rm_error=%d",
			    r.err, r.rm_error);
		return false;
	}
	if (r.resp_len >= 2)
		memcpy(&vmid, r.resp, min_t(size_t, r.resp_len, 4));
	hp_log_line("   parsed: VM_ALLOCATE ok vmid=%u (raw=0x%08x, resp_len=%zu)",
		    vmid & 0xffff, vmid, r.resp_len);
	if ((vmid & 0xffff) == 0) {
		hp_log_line("   parsed: vmid is 0 -> treat as failure");
		return false;
	}
	*vmid_out = vmid & 0xffff;
	hp_last_alloc_vmid = *vmid_out;
	return true;
}

static void hp_test_deallocate(u16 vmid)
{
	struct hp_rm_result r;
	u32 req = vmid;

	hp_log_line("   (VM_DEALLOCATE vmid=%u)", vmid);
	hp_rm_call("VM_DEALLOCATE", HP_RM_MSG_VM_DEALLOCATE, &req, 4, 2000, &r);
	if (!r.err && hp_last_alloc_vmid == vmid)
		hp_last_alloc_vmid = -1;
}

static void hp_test_get_ident_features(void)
{
	struct hp_rm_result r;

	hp_rm_call("GET_IDENT", HP_RM_MSG_GET_IDENT, NULL, 0, 1500, &r);
	if (!r.err && r.resp_len)
		hp_hex_words("   ident words", r.resp, r.resp_len);
	hp_rm_call("GET_FEATURES", HP_RM_MSG_GET_FEATURES, NULL, 0, 1500, &r);
	if (!r.err && r.resp_len)
		hp_hex_words("   features words", r.resp, r.resp_len);
}

static void hp_run_battery(void)
{
	u16 vmid = 0, vmid2 = 0;

	hp_log_line("=== battery start (kernel %s) ===", UTS_RELEASE);
	hp_test_identify();
	hp_test_getvmid();
	hp_test_hypres(0, "self");
	hp_test_hypres(3, "hlos");
	hp_test_hypres(0x3f, "bogus");
	if (hp_test_allocate(&vmid)) {
		hp_test_hypres(vmid, "allocated");
		hp_test_simple("VM_GET_STATE(allocated)", HP_RM_MSG_VM_GET_STATE,
			       vmid, 2000);
		hp_test_deallocate(vmid);
		/* Second allocate: check allocator behaviour after free. */
		if (hp_test_allocate(&vmid2)) {
			hp_test_deallocate(vmid2);
		}
	}
	hp_test_get_ident_features();
	hp_log_line("=== battery done ===");
}

/* ------------------------------------------------------------------ */
/* /proc interface                                                     */
/* ------------------------------------------------------------------ */

static int hp_hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

static int hp_parse_hexbytes(const char *s, u8 *out, size_t max)
{
	size_t n = 0;
	int hi = -1;

	while (*s && n < max) {
		int v;

		if (*s == ' ' || *s == '\t')
			break;
		v = hp_hexval(*s++);
		if (v < 0)
			return -EINVAL;
		if (hi < 0) {
			hi = v;
		} else {
			out[n++] = (hi << 4) | v;
			hi = -1;
		}
	}
	if (hi >= 0 || n == 0)
		return -EINVAL;
	return n;
}

static void hp_handle_command(char *cmd)
{
	char *tok, *rest = cmd;

	tok = strsep(&rest, " \t\r\n");
	if (!tok || !*tok)
		return;

	if (!strcmp(tok, "help")) {
		hp_log_line("commands: runall identify smccc getvmid hypres <vmid> alloc dealloc <vmid> state <vmid> start <vmid> stop <vmid> reset <vmid> raw <hex_msgid> [hex_payload] clear");
	} else if (!strcmp(tok, "clear")) {
		mutex_lock(&hp_lock);
		hp_log_len = 0;
		hp_log[0] = '\0';
		mutex_unlock(&hp_lock);
	} else if (!strcmp(tok, "runall")) {
		hp_run_battery();
	} else if (!strcmp(tok, "identify")) {
		hp_test_identify();
	} else if (!strcmp(tok, "smccc")) {
		hp_test_smccc_identify();
	} else if (!strcmp(tok, "getvmid")) {
		hp_test_getvmid();
	} else if (!strcmp(tok, "hypres")) {
		u16 v = 0;

		if (rest && !kstrtou16(strim(rest), 0, &v))
			hp_test_hypres(v, "requested");
		else
			hp_log_line("usage: hypres <vmid>");
	} else if (!strcmp(tok, "alloc")) {
		u16 v = 0;

		if (hp_test_allocate(&v))
			hp_log_line("   allocated vmid=%u (use 'dealloc %u' to free)", v, v);
	} else if (!strcmp(tok, "dealloc")) {
		u16 v = 0;

		if (rest && !kstrtou16(strim(rest), 0, &v))
			hp_test_deallocate(v);
		else
			hp_log_line("usage: dealloc <vmid>");
	} else if (!strcmp(tok, "state")) {
		u16 v = 0;

		if (rest && !kstrtou16(strim(rest), 0, &v))
			hp_test_simple("VM_GET_STATE", HP_RM_MSG_VM_GET_STATE,
				       v, 2000);
		else
			hp_log_line("usage: state <vmid>");
	} else if (!strcmp(tok, "start")) {
		u16 v = 0;

		if (rest && !kstrtou16(strim(rest), 0, &v))
			hp_test_simple("VM_START", HP_RM_MSG_VM_START, v, 3000);
		else
			hp_log_line("usage: start <vmid>");
	} else if (!strcmp(tok, "stop")) {
		u16 v = 0;
		u32 req[2] = { 0, 0 };
		struct hp_rm_result r;

		if (!rest || kstrtou16(strim(rest), 0, &v)) {
			hp_log_line("usage: stop <vmid>");
			return;
		}
		req[0] = v | (1u << 16); /* vmid, flags=1 (FORCE_STOP) */
		req[1] = 1;		 /* stop_reason=1 */
		hp_rm_call("VM_STOP", HP_RM_MSG_VM_STOP, req, sizeof(req), 2000, &r);
	} else if (!strcmp(tok, "reset")) {
		u16 v = 0;

		if (rest && !kstrtou16(strim(rest), 0, &v))
			hp_test_simple("VM_RESET", HP_RM_MSG_VM_RESET, v, 2000);
		else
			hp_log_line("usage: reset <vmid>");
	} else if (!strcmp(tok, "raw")) {
		char *mtok, *ptok;
		u32 msgid = 0;
		u8 payload[220];
		int plen = 0;
		struct hp_rm_result r;

		mtok = strsep(&rest, " \t\r\n");
		if (!mtok || kstrtou32(mtok, 16, &msgid)) {
			hp_log_line("usage: raw <hex_msgid> [hex_payload]");
			return;
		}
		ptok = rest ? strim(rest) : NULL;
		if (ptok && *ptok) {
			plen = hp_parse_hexbytes(ptok, payload, sizeof(payload));
			if (plen < 0) {
				hp_log_line("raw: bad hex payload");
				return;
			}
		}
		hp_rm_call("RAW", msgid, plen ? payload : NULL, plen, 2000, &r);
		if (!r.err && r.resp_len)
			hp_hex_words("   resp words", r.resp, r.resp_len);
	} else {
		hp_log_line("unknown command '%s' (try: help)", tok);
	}
}

static ssize_t hp_proc_read(struct file *file, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	ssize_t ret;

	mutex_lock(&hp_lock);
	ret = simple_read_from_buffer(ubuf, count, ppos, hp_log, hp_log_len);
	mutex_unlock(&hp_lock);
	return ret;
}

static ssize_t hp_proc_write(struct file *file, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	char buf[512];
	size_t n = min_t(size_t, count, sizeof(buf) - 1);

	if (copy_from_user(buf, ubuf, n))
		return -EFAULT;
	buf[n] = '\0';
	hp_handle_command(strim(buf));
	return count;
}

static const struct file_operations hp_proc_fops = {
	.owner = THIS_MODULE,
	.read = hp_proc_read,
	.write = hp_proc_write,
	.llseek = default_llseek,
};

/* ------------------------------------------------------------------ */
/* Init                                                                */
/* ------------------------------------------------------------------ */

static void hp_boot_work_fn(struct work_struct *work)
{
	hh_vmid_t vmid = 0;
	int i;

	/* Wait for hh_rm_drv_probe() to finish (it fills HH_PRIMARY_VM). */
	for (i = 0; i < 100; i++) {
		if (!hh_rm_get_vmid(HH_PRIMARY_VM, &vmid))
			break;
		msleep(100);
	}
	if (i == 100)
		hp_log_line("haven RM driver not ready after 10s (HH_PRIMARY_VM vmid lookup failed); running battery anyway");
	else
		hp_log_line("haven RM ready: HH_PRIMARY_VM vmid=%u", vmid);
	hp_run_battery();
}

static DECLARE_WORK(hp_boot_work, hp_boot_work_fn);

static int __init hp_init(void)
{
	struct proc_dir_entry *de;

	de = proc_create("haydn_gunyah_probe", 0666, NULL, &hp_proc_fops);
	if (!de)
		pr_warn("failed to create /proc/haydn_gunyah_probe\n");
	hp_log_line("probe loaded (kernel %s)", UTS_RELEASE);
	schedule_work(&hp_boot_work);
	return 0;
}
late_initcall(hp_init);

static void __exit hp_exit(void)
{
	cancel_work_sync(&hp_boot_work);
	remove_proc_entry("haydn_gunyah_probe", NULL);
}
module_exit(hp_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("haydn Gunyah RM stage-0 probe");
