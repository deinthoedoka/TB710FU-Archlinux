// SPDX-License-Identifier: GPL-2.0+
/*
 * Qualcomm SM8650 clean EDL (9008) reboot command:
 *  1. Disable XBL SDI (Watchdog Debug) via SCM 0xc2000109 so EDL enters a
 *     clean PBL state (prevents wrong serial / Firehose nop failures).
 *  2. Read-modify-write TCSR_BOOT_MISC_DETECT (0x01fd9000) to set EDL bit 0
 *     while preserving upper bits: (old & ~0x3f) | 0x01.
 *  3. Trigger Qualcomm warm reset via SMC 0xc3000922 (which invokes PSCI
 *     SYSTEM_RESET2 with vendor type 0x80000000 to preserve TCSR across reset),
 *     falling back to PSCI SYSTEM_RESET2 (0xc4000012, 0x80000000, 0).
 */

#include <command.h>
#include <stdio.h>
#include <linux/arm-smccc.h>
#include <linux/types.h>

#define QCOM_SCM_INTERRUPTED		1

#define QCOM_SCM_BOOT_SDI_DISABLE	0xc2000109UL
#define QCOM_SCM_IO_READ		0xc2000501UL
#define QCOM_SCM_IO_WRITE		0xc2000502UL
#define QCOM_SMC_WARM_RESET		0xc3000922UL
#define PSCI_1_1_FN64_SYSTEM_RESET2	0xc4000012UL
#define PSCI_RESET2_VENDOR_WARM		0x80000000UL

#define SM8650_TCSR_BOOT_MISC_DETECT	0x01fd9000UL

static void qcom_scm_call_retry(unsigned long fid, unsigned long a1,
				unsigned long a2, unsigned long a3,
				struct arm_smccc_res *res)
{
	int tries = 0;

	do {
		arm_smccc_smc(fid, a1, a2, a3, 0, 0, 0, 0, res);
	} while (res->a0 == QCOM_SCM_INTERRUPTED && ++tries < 1000);
}

static int do_qcom_edl(struct cmd_tbl *cmdtp, int flag, int argc,
		       char *const argv[])
{
	struct arm_smccc_res res;
	u32 old_val = 0;
	u32 new_val;

	printf("Disabling SDI (Watchdog Debug)...\n");
	qcom_scm_call_retry(QCOM_SCM_BOOT_SDI_DISABLE, 0x2, 1, 0, &res);
	printf("  SDI disable res: 0x%lx\n", res.a0);

	printf("Setting TCSR_BOOT_MISC_DETECT (0x%lx) EDL bit...\n",
	       SM8650_TCSR_BOOT_MISC_DETECT);
	qcom_scm_call_retry(QCOM_SCM_IO_READ, 0x1,
			    SM8650_TCSR_BOOT_MISC_DETECT, 0, &res);
	if (res.a0 == 0) {
		old_val = (u32)res.a1;
		new_val = (old_val & ~0x3fU) | 0x01U;
		printf("  TCSR old=0x%08x -> new=0x%08x\n", old_val, new_val);
	} else {
		new_val = 0x01U;
		printf("  TCSR read failed (0x%lx), writing 0x%08x\n",
		       res.a0, new_val);
	}

	qcom_scm_call_retry(QCOM_SCM_IO_WRITE, 0x2,
			    SM8650_TCSR_BOOT_MISC_DETECT, new_val, &res);
	printf("  TCSR write res: 0x%lx\n", res.a0);

	printf("Triggering Qualcomm warm reset into EDL (9008)...\n");
	arm_smccc_smc(QCOM_SMC_WARM_RESET, 0, 0, 0, 0, 0, 0, 0, &res);
	printf("  SMC 0xc3000922 returned: 0x%lx, trying PSCI RESET2 0x80000000...\n",
	       res.a0);

	arm_smccc_smc(PSCI_1_1_FN64_SYSTEM_RESET2,
		      PSCI_RESET2_VENDOR_WARM, 0, 0, 0, 0, 0, 0, &res);
	printf("  PSCI RESET2 returned: 0x%lx\n", res.a0);

	return CMD_RET_FAILURE;
}

U_BOOT_CMD(
	qcom_edl, 1, 0, do_qcom_edl,
	"Reboot Qualcomm SM8650 cleanly into EDL (9008) mode",
	""
);
