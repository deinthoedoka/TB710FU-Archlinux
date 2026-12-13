// SPDX-License-Identifier: GPL-2.0
/*
 * tb-pd-restart: diagnostic probe to restart the ADSP charger PD service.
 *
 * Mechanism (mainline, not remoteproc restart):
 *   pdr_handle_alloc() + pdr_add_lookup("tms/servreg", "msm/adsp/charger_pd")
 *   -> pdr_restart_pd() sends SERVREG_RESTART_PD_REQ over QRTR/QMI to the
 *      ADSP servreg notifier.
 *
 * If the ADSP accepts, the PD service goes DOWN then UP. pmic_glink/ucsi_glink
 * observe that via their own PDR client and run ucsi_unregister() +
 * ucsi_register(), i.e. ucsi_init() (incl. PPM reset) re-runs from scratch.
 *
 * If the ADSP policy forbids PD restart, pdr_restart_pd() returns -EOPNOTSUPP
 * ("PDR: ... PD restart is disabled") and the route is closed.
 *
 * Usage:
 *   insmod tb-pd-restart.ko
 *   sleep 2                     # let the locator resolve the service (state UP)
 *   cat /sys/kernel/debug/tb-pd-restart/status
 *   echo 1 > /sys/kernel/debug/tb-pd-restart/restart
 *   dmesg | tail
 *
 * Read-only w.r.t. the PMIC: no SPMI writes at all.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/soc/qcom/pdr.h>

#define PD_SERVICE_NAME	"tms/servreg"
#define PD_SERVICE_PATH	"msm/adsp/charger_pd"

static struct pdr_handle *pdr;
static struct pdr_service *pds;
static struct dentry *dir;
static DEFINE_MUTEX(pro_lock);
static int last_state = SERVREG_SERVICE_STATE_UNINIT;

static void tb_pd_pdr_callback(int state, char *service_path, void *priv)
{
	mutex_lock(&pro_lock);
	last_state = state;
	mutex_unlock(&pro_lock);
	pr_info("tb_pd_restart: %s state 0x%x%s\n", service_path, state,
		state == SERVREG_SERVICE_STATE_UP ? " (UP)" :
		state == SERVREG_SERVICE_STATE_DOWN ? " (DOWN)" : "");
}

static int tb_pd_status_show(struct seq_file *s, void *not_used)
{
	mutex_lock(&pro_lock);
	seq_printf(s, "service_path=%s state=0x%x%s last_rc=%d\n",
		   PD_SERVICE_PATH, last_state,
		   last_state == SERVREG_SERVICE_STATE_UP ? " UP" : "",
		   0);
	seq_puts(s, "trigger: echo 1 > restart\n");
	mutex_unlock(&pro_lock);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(tb_pd_status);

static ssize_t tb_pd_restart_write(struct file *file, const char __user *ubuf,
				   size_t count, loff_t *ppos)
{
	int ret;

	mutex_lock(&pro_lock);
	if (!pds) {
		mutex_unlock(&pro_lock);
		pr_err("tb_pd_restart: service lookup not ready, no PD service handle\n");
		return -ENODEV;
	}
	ret = pdr_restart_pd(pdr, pds);
	mutex_unlock(&pro_lock);

	pr_info("tb_pd_restart: pdr_restart_pd() rc=%d\n", ret);
	if (ret == -EOPNOTSUPP)
		pr_err("tb_pd_restart: ADSP says PD restart is DISABLED - route closed\n");

	return ret < 0 ? ret : count;
}
static const struct file_operations tb_pd_restart_fops = {
	.owner = THIS_MODULE,
	.write = tb_pd_restart_write,
	.open = simple_open,
};

static int __init tb_pd_restart_init(void)
{
	pdr = pdr_handle_alloc(tb_pd_pdr_callback, NULL);
	if (IS_ERR(pdr)) {
		pr_err("tb_pd_restart: pdr_handle_alloc failed %ld\n", PTR_ERR(pdr));
		return PTR_ERR(pdr);
	}

	pds = pdr_add_lookup(pdr, PD_SERVICE_NAME, PD_SERVICE_PATH);
	if (IS_ERR(pds)) {
		pr_err("tb_pd_restart: pdr_add_lookup failed %ld\n", PTR_ERR(pds));
		pdr_handle_release(pdr);
		pdr = NULL;
		pds = NULL;
		return PTR_ERR(pds);
	}

	dir = debugfs_create_dir("tb-pd-restart", NULL);
	debugfs_create_file("status", 0444, dir, NULL, &tb_pd_status_fops);
	debugfs_create_file("restart", 0200, dir, NULL, &tb_pd_restart_fops);

	pr_info("tb_pd_restart: loaded, watching %s (give the locator ~2s to resolve)\n",
		PD_SERVICE_PATH);
	return 0;
}

static void __exit tb_pd_restart_exit(void)
{
	debugfs_remove_recursive(dir);
	dir = NULL;
	mutex_lock(&pro_lock);
	pds = NULL;	/* pdr_handle_release() frees the lookup list */
	mutex_unlock(&pro_lock);
	if (pdr)
		pdr_handle_release(pdr);
	pdr = NULL;
	pr_info("tb_pd_restart: unloaded\n");
}

module_init(tb_pd_restart_init);
module_exit(tb_pd_restart_exit);
MODULE_DESCRIPTION("TB710FU probe: request ADSP charger_pd service restart via PDR/servreg");
MODULE_LICENSE("GPL");
