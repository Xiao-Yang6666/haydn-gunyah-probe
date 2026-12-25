#!/usr/bin/env python3
"""Patch a LineageOS 23.2 haydn kernel tree (5.4.302-qgki) for the Gunyah probe.

Usage: apply_probe.py <kernel_dir> [probe_source.c]

Changes (all verified by exact anchor match, fails loudly otherwise):
  1. drivers/virt/haven/hh_rm_core.c: fix hh_rm_send_request() for 0-byte
     payloads (num_fragments underflowed to 0xffffffff -> -E2BIG).
  2. drivers/virt/haven/hh_rm_core.c: add hh_rm_call_timeout() (same as
     hh_rm_call() but bounded wait; on timeout the connection is left in the
     idr so a late reply cannot UAF).
  3. drivers/virt/haven/hh_rm_drv_private.h: declare hh_rm_call_timeout().
  4. drivers/virt/haven/Kconfig: add config HH_PROBE (depends on HH_RM_DRV).
  5. drivers/virt/haven/Makefile: obj-$(CONFIG_HH_PROBE) += hh_probe.o
  6. copy probe source to drivers/virt/haven/hh_probe.c
"""
import os
import shutil
import sys

TIMEOUT_FN = r'''
/**
 * hh_rm_call_timeout: Same as hh_rm_call(), but waits at most @timeout_ms
 * for the reply. On timeout (or signal) -ETIMEDOUT/-ERESTARTSYS is returned;
 * the connection is intentionally left in hh_rm_call_idr so that a late
 * reply cannot touch freed memory (one small leak per timeout).
 */
void *hh_rm_call_timeout(hh_rm_msgid_t message_id,
			void *req_buff, size_t req_buff_size,
			size_t *resp_buff_size, int *rm_error,
			unsigned long timeout_ms)
{
	struct hh_rm_connection *connection;
	unsigned long left;
	int req_ret;
	void *ret;

	if (!message_id || !req_buff || !resp_buff_size || !rm_error)
		return ERR_PTR(-EINVAL);

	connection = hh_rm_alloc_connection(message_id);
	if (IS_ERR_OR_NULL(connection))
		return connection;

	if (mutex_lock_interruptible(&hh_rm_call_idr_lock)) {
		kfree(connection);
		return ERR_PTR(-ERESTARTSYS);
	}

	connection->seq = idr_alloc_cyclic(&hh_rm_call_idr, connection,
					0, U16_MAX, GFP_KERNEL);
	mutex_unlock(&hh_rm_call_idr_lock);

	req_ret = hh_rm_send_request(message_id, req_buff, req_buff_size,
				     connection);
	if (req_ret < 0) {
		mutex_lock(&hh_rm_call_idr_lock);
		idr_remove(&hh_rm_call_idr, connection->seq);
		mutex_unlock(&hh_rm_call_idr_lock);
		kfree(connection);
		return ERR_PTR(req_ret);
	}

	left = wait_for_completion_interruptible_timeout(&connection->seq_done,
					msecs_to_jiffies(timeout_ms));
	if (left <= 0)
		return ERR_PTR(left == 0 ? -ETIMEDOUT : -ERESTARTSYS);

	mutex_lock(&hh_rm_call_idr_lock);
	idr_remove(&hh_rm_call_idr, connection->seq);
	mutex_unlock(&hh_rm_call_idr_lock);

	*rm_error = connection->rm_error;
	if (connection->rm_error) {
		ret = ERR_PTR(hh_remap_error(connection->rm_error));
		kfree(connection->payload);
		goto out;
	}

	if (connection->ret) {
		ret = ERR_PTR(connection->ret);
		kfree(connection->payload);
		goto out;
	}

	ret = connection->payload;
	*resp_buff_size = connection->size;

out:
	kfree(connection);
	return ret;
}
EXPORT_SYMBOL(hh_rm_call_timeout);
'''

KCONFIG_BLOCK = '''
config HH_PROBE
	tristate "haydn Gunyah RM stage-0 probe"
	depends on HH_RM_DRV
	help
	  Built-in probe (haydn-gunyah-probe): calls hyp identify and sends
	  RM RPCs (VM_GET_HYP_RESOURCES, VM_ALLOCATE, ...) over the existing
	  haven RM msgq channel. Results in dmesg and /proc/haydn_gunyah_probe.
'''


def sub_once(text, old, new, what):
    n = text.count(old)
    if n != 1:
        raise SystemExit(f"apply_probe: anchor {what!r} found {n} times (want 1)")
    return text.replace(old, new, 1)


def main():
    kdir = sys.argv[1] if len(sys.argv) > 1 else "kernel"
    here = os.path.dirname(os.path.abspath(__file__))
    src = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        here, "..", "probe", "hh_probe.c")
    hdir = os.path.join(kdir, "drivers", "virt", "haven")

    # 1+2. hh_rm_core.c
    p = os.path.join(hdir, "hh_rm_core.c")
    with open(p, "r", encoding="utf-8") as f:
        t = f.read()
    old_frag = (
        "\tnum_fragments = (req_buff_size + HH_RM_MAX_MSG_SIZE_BYTES - 1) /\n"
        "\t\t\tHH_RM_MAX_MSG_SIZE_BYTES;\n"
        "\n"
        "\t/* The above calculation also includes the count\n"
        "\t * for the 'request' packet. Exclude it as the\n"
        "\t * header needs to fill the num. of fragments to follow.\n"
        "\t */\n"
        "\tnum_fragments--;\n"
    )
    new_frag = (
        "\tif (req_buff_size) {\n"
        "\t\tnum_fragments = (req_buff_size + HH_RM_MAX_MSG_SIZE_BYTES - 1) /\n"
        "\t\t\t\tHH_RM_MAX_MSG_SIZE_BYTES;\n"
        "\n"
        "\t\t/* The above calculation also includes the count\n"
        "\t\t * for the 'request' packet. Exclude it as the\n"
        "\t\t * header needs to fill the num. of fragments to follow.\n"
        "\t\t */\n"
        "\t\tnum_fragments--;\n"
        "\t}\n"
    )
    t = sub_once(t, old_frag, new_frag, "num_fragments fix")
    old_tail = (
        "out:\n"
        "\tkfree(connection);\n"
        "\treturn ret;\n"
        "}\n"
        "\n"
        "/**\n"
        " * hh_rm_virq_to_irq:"
    )
    new_tail = (
        "out:\n"
        "\tkfree(connection);\n"
        "\treturn ret;\n"
        "}\n"
        + TIMEOUT_FN +
        "\n/**\n"
        " * hh_rm_virq_to_irq:"
    )
    t = sub_once(t, old_tail, new_tail, "hh_rm_call_timeout insert")
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(t)
    print("patched", p)

    # 3. private header
    p = os.path.join(hdir, "hh_rm_drv_private.h")
    with open(p, "r", encoding="utf-8") as f:
        t = f.read()
    old_decl = (
        "void *hh_rm_call(hh_rm_msgid_t message_id,\n"
        "\t\t\tvoid *req_buff, size_t req_buff_size,\n"
        "\t\t\tsize_t *resp_buff_size, int *reply_err_code);\n"
    )
    new_decl = old_decl + (
        "void *hh_rm_call_timeout(hh_rm_msgid_t message_id,\n"
        "\t\t\tvoid *req_buff, size_t req_buff_size,\n"
        "\t\t\tsize_t *resp_buff_size, int *reply_err_code,\n"
        "\t\t\tunsigned long timeout_ms);\n"
    )
    t = sub_once(t, old_decl, new_decl, "hh_rm_call_timeout decl")
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(t)
    print("patched", p)

    # 4. Kconfig
    p = os.path.join(hdir, "Kconfig")
    with open(p, "r", encoding="utf-8") as f:
        t = f.read()
    if "config HH_PROBE" not in t:
        stripped = t.rstrip("\n")
        if not stripped.endswith("endif"):
            raise SystemExit("apply_probe: Kconfig does not end with endif")
        t = stripped[:-len("endif")] + KCONFIG_BLOCK + "\nendif\n"
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            f.write(t)
        print("patched", p)
    else:
        print("Kconfig already has HH_PROBE")

    # 5. Makefile
    p = os.path.join(hdir, "Makefile")
    with open(p, "r", encoding="utf-8") as f:
        t = f.read()
    if "CONFIG_HH_PROBE" not in t:
        if not t.endswith("\n"):
            t += "\n"
        t += "obj-$(CONFIG_HH_PROBE)\t\t+= hh_probe.o\n"
        with open(p, "w", encoding="utf-8", newline="\n") as f:
            f.write(t)
        print("patched", p)
    else:
        print("Makefile already has HH_PROBE")

    # 6. probe source
    dst = os.path.join(hdir, "hh_probe.c")
    if os.path.abspath(src) != os.path.abspath(dst):
        shutil.copyfile(src, dst)
    print("copied probe ->", dst)


if __name__ == "__main__":
    main()
