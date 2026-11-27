// SPDX-License-Identifier: GPL-2.0-only
#include <linux/align.h>
#include <linux/bits.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/irqflags.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/printk.h>
#include <linux/sizes.h>
#include <linux/string.h>
#include <linux/suspend.h>
#include <linux/wordpart.h>

#include <asm/barrier.h>
#include <asm/cacheflush.h>
#include <asm/memory.h>
#include <asm/outercache.h>
#include <asm/suspend.h>

#define UMS9117_RESUME_SRAM_PHYS 0x00000000
#define UMS9117_RESUME_SRAM_BYTES SZ_256
#define UMS9117_AON_INTC_PHYS 0x40200000

#define UMS9117_SYSCON_SET 0x1000
#define UMS9117_SYSCON_CLEAR 0x2000

#define UMS9117_PMU_PD_CA7_TOP_CFG 0x0000
#define UMS9117_PMU_PD_CA7_TOP_CFG_DBG_SHUTDOWN_EN BIT(28)
#define UMS9117_PMU_PD_CA7_TOP_CFG_PD_SEL BIT(27)
#define UMS9117_PMU_PD_AP_SYS_CFG 0x0018
#define UMS9117_PMU_PD_PUB_SYS_CFG 0x005c
#define UMS9117_PMU_PD_CFG_FORCE_SHUTDOWN BIT(25)
#define UMS9117_PMU_PD_CFG_AUTO_SHUTDOWN_EN BIT(24)
#define UMS9117_PMU_SLEEP_CTRL 0x00cc
#define UMS9117_PMU_SLEEP_CTRL_PUB_FORCE_SLEEP (BIT(31) | BIT(30) | BIT(29))
#define UMS9117_PMU_SLEEP_CTRL_AP_FORCE_SLEEP (BIT(23) | BIT(16) | BIT(10))
#define UMS9117_PMU_AP_DSLP_ENA 0x0208
#define UMS9117_PMU_CA7_TOP_DSLP_ENA 0x0214
#define UMS9117_PMU_DSLP_ENA BIT(0)
#define UMS9117_PMU_PUB_ACC_RDY 0x0250
#define UMS9117_PMU_PUB_ACC_RDY_READY BIT(0)
#define UMS9117_PMU_CA7_TOP_GIC_RST_EN 0x0358
#define UMS9117_PMU_CA7_TOP_GIC_RST_EN_ENABLE BIT(0)

#define UMS9117_AON_APB_EB0 0x0000
#define UMS9117_AON_APB_EB0_INTC_EB BIT(15)
#define UMS9117_AON_APB_CA7_CFG_0 0x05e4
#define UMS9117_AON_APB_CA7_CFG_0_VINITHI_C0 BIT(0)

#define UMS9117_AON_INTC_IRQ_RAW 0x04
#define UMS9117_AON_INTC_IRQ_ENABLE 0x08
#define UMS9117_AON_INTC_IRQ_DISABLE 0x0c
#define UMS9117_AON_INTC_PMIC_IRQ BIT(18)

extern const u8 ums9117_ca7_resume_start[];
extern const u8 ums9117_ca7_resume_data[];
extern const u8 ums9117_ca7_resume_end[];
extern void cpu_resume_arm(void);

static void __iomem *ums9117_resume_sram;
static void __iomem *ums9117_pmu;
static void __iomem *ums9117_aon_apb;
static void __iomem *ums9117_aon_intc;
static u32 ums9117_pub_ready_phys;

struct ums9117_ca7_state {
	bool pub_auto_shutdown;
	bool ap_controls_ca7;
	bool gic_clears_request;
	bool high_vectors;
};

struct ums9117_wake_state {
	bool gate_added;
	bool irq_added;
};

static int ums9117_suspend_set_bit(void __iomem *reg, u32 mask, bool set)
{
	if (!!(readl(reg) & mask) == set)
		return 0;

	writel(mask, reg + (set ? UMS9117_SYSCON_SET : UMS9117_SYSCON_CLEAR));
	return !!(readl(reg) & mask) == set ? 0 : -EIO;
}

static bool ums9117_pmic_irq_pending(void)
{
	return readl(ums9117_aon_intc + UMS9117_AON_INTC_IRQ_RAW) &
	       UMS9117_AON_INTC_PMIC_IRQ;
}

static int ums9117_wake_arm(struct ums9117_wake_state *state)
{
	void __iomem *gate = ums9117_aon_apb + UMS9117_AON_APB_EB0;
	void __iomem *enable = ums9117_aon_intc + UMS9117_AON_INTC_IRQ_ENABLE;
	int ret;

	state->gate_added = !(readl(gate) & UMS9117_AON_APB_EB0_INTC_EB);
	ret = ums9117_suspend_set_bit(gate, UMS9117_AON_APB_EB0_INTC_EB, true);
	if (ret)
		return ret;

	if (ums9117_pmic_irq_pending())
		return -EAGAIN;

	state->irq_added = !(readl(enable) & UMS9117_AON_INTC_PMIC_IRQ);
	if (state->irq_added)
		writel(UMS9117_AON_INTC_PMIC_IRQ, enable);
	return readl(enable) & UMS9117_AON_INTC_PMIC_IRQ ? 0 : -EIO;
}

static int ums9117_wake_restore(const struct ums9117_wake_state *state)
{
	void __iomem *enable = ums9117_aon_intc + UMS9117_AON_INTC_IRQ_ENABLE;
	int ret = 0;

	if (state->irq_added) {
		writel(UMS9117_AON_INTC_PMIC_IRQ,
		       ums9117_aon_intc + UMS9117_AON_INTC_IRQ_DISABLE);
		if (readl(enable) & UMS9117_AON_INTC_PMIC_IRQ)
			ret = -EIO;
	}
	if (state->gate_added)
		ret |= ums9117_suspend_set_bit(
			ums9117_aon_apb + UMS9117_AON_APB_EB0,
			UMS9117_AON_APB_EB0_INTC_EB, false);
	return ret;
}

static int ums9117_ca7_snapshot(struct ums9117_ca7_state *state)
{
	u32 ca7 = readl(ums9117_pmu + UMS9117_PMU_PD_CA7_TOP_CFG);
	u32 ap = readl(ums9117_pmu + UMS9117_PMU_PD_AP_SYS_CFG);
	u32 pub = readl(ums9117_pmu + UMS9117_PMU_PD_PUB_SYS_CFG);
	u32 sleep = readl(ums9117_pmu + UMS9117_PMU_SLEEP_CTRL);
	u32 ap_deep = readl(ums9117_pmu + UMS9117_PMU_AP_DSLP_ENA);
	u32 ca7_deep = readl(ums9117_pmu + UMS9117_PMU_CA7_TOP_DSLP_ENA);
	u32 pub_ready = readl(ums9117_pmu + UMS9117_PMU_PUB_ACC_RDY);

	if (((ca7 | ap | pub) & UMS9117_PMU_PD_CFG_FORCE_SHUTDOWN) ||
	    (ca7 & UMS9117_PMU_PD_CA7_TOP_CFG_DBG_SHUTDOWN_EN) ||
	    !(ca7 & UMS9117_PMU_PD_CFG_AUTO_SHUTDOWN_EN) ||
	    (sleep & (UMS9117_PMU_SLEEP_CTRL_AP_FORCE_SLEEP |
		      UMS9117_PMU_SLEEP_CTRL_PUB_FORCE_SLEEP)) ||
	    ((ap_deep | ca7_deep) & UMS9117_PMU_DSLP_ENA) ||
	    !(pub_ready & UMS9117_PMU_PUB_ACC_RDY_READY))
		return -EBUSY;

	state->pub_auto_shutdown = pub & UMS9117_PMU_PD_CFG_AUTO_SHUTDOWN_EN;
	state->ap_controls_ca7 = ca7 & UMS9117_PMU_PD_CA7_TOP_CFG_PD_SEL;
	state->gic_clears_request =
		readl(ums9117_pmu + UMS9117_PMU_CA7_TOP_GIC_RST_EN) &
		UMS9117_PMU_CA7_TOP_GIC_RST_EN_ENABLE;
	state->high_vectors =
		readl(ums9117_aon_apb + UMS9117_AON_APB_CA7_CFG_0) &
		UMS9117_AON_APB_CA7_CFG_0_VINITHI_C0;
	return 0;
}

static int ums9117_ca7_prepare(void)
{
	int ret;

	/* Keep DDR powered while the CA7 domain powers down. */
	ret = ums9117_suspend_set_bit(ums9117_pmu + UMS9117_PMU_PD_PUB_SYS_CFG,
				      UMS9117_PMU_PD_CFG_AUTO_SHUTDOWN_EN,
				      false);
	if (ret)
		return ret;

	ret = ums9117_suspend_set_bit(
		ums9117_aon_apb + UMS9117_AON_APB_CA7_CFG_0,
		UMS9117_AON_APB_CA7_CFG_0_VINITHI_C0, false);
	if (ret)
		return ret;

	/* An interrupt can clear the local sleep request through the retained GIC. */
	ret = ums9117_suspend_set_bit(
		ums9117_pmu + UMS9117_PMU_CA7_TOP_GIC_RST_EN,
		UMS9117_PMU_CA7_TOP_GIC_RST_EN_ENABLE, true);
	if (ret)
		return ret;

	return ums9117_suspend_set_bit(ums9117_pmu + UMS9117_PMU_PD_CA7_TOP_CFG,
				       UMS9117_PMU_PD_CA7_TOP_CFG_PD_SEL,
				       false);
}

static int ums9117_ca7_restore(const struct ums9117_ca7_state *state)
{
	int ret;

	ret = ums9117_suspend_set_bit(ums9117_pmu +
					      UMS9117_PMU_CA7_TOP_DSLP_ENA,
				      UMS9117_PMU_DSLP_ENA, false);
	ret |= ums9117_suspend_set_bit(ums9117_pmu + UMS9117_PMU_PD_CA7_TOP_CFG,
				       UMS9117_PMU_PD_CA7_TOP_CFG_PD_SEL,
				       state->ap_controls_ca7);
	ret |= ums9117_suspend_set_bit(ums9117_pmu +
					       UMS9117_PMU_CA7_TOP_GIC_RST_EN,
				       UMS9117_PMU_CA7_TOP_GIC_RST_EN_ENABLE,
				       state->gic_clears_request);
	ret |= ums9117_suspend_set_bit(
		ums9117_aon_apb + UMS9117_AON_APB_CA7_CFG_0,
		UMS9117_AON_APB_CA7_CFG_0_VINITHI_C0, state->high_vectors);
	ret |= ums9117_suspend_set_bit(ums9117_pmu + UMS9117_PMU_PD_PUB_SYS_CFG,
				       UMS9117_PMU_PD_CFG_AUTO_SHUTDOWN_EN,
				       state->pub_auto_shutdown);
	return ret;
}

static int ums9117_ca7_finish(unsigned long unused)
{
	void __iomem *request = ums9117_pmu + UMS9117_PMU_CA7_TOP_DSLP_ENA;

	/* The processor loses its caches, including data outside the saved context. */
	flush_cache_all();
	outer_flush_all();

	if (ums9117_pmic_irq_pending())
		return -EAGAIN;

	writel(UMS9117_PMU_DSLP_ENA, request + UMS9117_SYSCON_SET);
	if (!(readl(request) & UMS9117_PMU_DSLP_ENA))
		return -EAGAIN;

	dsb(sy);
	isb();
	wfi();

	/* Power-down completes via the SRAM reset vector. */
	writel(UMS9117_PMU_DSLP_ENA, request + UMS9117_SYSCON_CLEAR);
	readl(request);
	return -EIO;
}

static int ums9117_ca7_install_vector(u8 *previous)
{
	size_t size = ums9117_ca7_resume_end - ums9117_ca7_resume_start;
	size_t code_size = ums9117_ca7_resume_data - ums9117_ca7_resume_start;
	void __iomem *data = ums9117_resume_sram + code_size;
	u32 resume_phys = __pa_symbol(cpu_resume_arm);
	u8 actual[UMS9117_RESUME_SRAM_BYTES];

	memcpy_fromio(previous, ums9117_resume_sram, size);
	memcpy_toio(ums9117_resume_sram, ums9117_ca7_resume_start, size);
	writel(ums9117_pub_ready_phys, data);
	writel(resume_phys, data + sizeof(u32));

	memcpy_fromio(actual, ums9117_resume_sram, code_size);
	if (memcmp(actual, ums9117_ca7_resume_start, code_size) ||
	    readl(data) != ums9117_pub_ready_phys ||
	    readl(data + sizeof(u32)) != resume_phys)
		return -EIO;
	return 0;
}

static int ums9117_ca7_restore_vector(const u8 *previous)
{
	size_t size = ums9117_ca7_resume_end - ums9117_ca7_resume_start;
	u8 actual[UMS9117_RESUME_SRAM_BYTES];

	memcpy_toio(ums9117_resume_sram, previous, size);
	memcpy_fromio(actual, ums9117_resume_sram, size);
	return memcmp(actual, previous, size) ? -EIO : 0;
}

static int ums9117_ca7_enter(suspend_state_t state)
{
	struct ums9117_wake_state wake = {};
	struct ums9117_ca7_state ca7;
	u8 previous_vector[UMS9117_RESUME_SRAM_BYTES];
	unsigned long flags = arch_local_save_flags();
	int ret, restore_ret = 0;

	/* System suspend serializes entry and calls us with IRQs disabled. */
	local_fiq_disable();
	ret = ums9117_ca7_snapshot(&ca7);
	if (ret)
		goto restore_fiq;

	ret = ums9117_wake_arm(&wake);
	if (ret)
		goto restore_wake;

	ret = ums9117_ca7_install_vector(previous_vector);
	if (ret)
		goto restore_vector;

	ret = ums9117_ca7_prepare();
	if (!ret)
		ret = cpu_suspend(0, ums9117_ca7_finish);
	restore_ret = ums9117_ca7_restore(&ca7);

restore_vector:
	restore_ret |= ums9117_ca7_restore_vector(previous_vector);
restore_wake:
	restore_ret |= ums9117_wake_restore(&wake);
restore_fiq:
	if (!(flags & PSR_F_BIT))
		local_fiq_enable();
	if (restore_ret)
		pr_err("ums9117-standby: could not restore suspend state\n");
	return restore_ret ? restore_ret : ret;
}

static int ums9117_ca7_valid(suspend_state_t state)
{
	return state == PM_SUSPEND_STANDBY;
}

static const struct platform_suspend_ops ums9117_ca7_suspend_ops = {
	.valid = ums9117_ca7_valid,
	.enter = ums9117_ca7_enter,
};

static int __init ums9117_suspend_map_syscon(const char *compatible,
					     resource_size_t minimum,
					     struct resource *resource,
					     void __iomem **base)
{
	struct device_node *node;
	int ret;

	node = of_find_compatible_node(NULL, NULL, compatible);
	if (!node)
		return -ENODEV;
	ret = of_address_to_resource(node, 0, resource);
	of_node_put(node);
	if (ret)
		return ret;
	if (resource_size(resource) < minimum)
		return -EINVAL;

	*base = ioremap(resource->start, minimum);
	return *base ? 0 : -ENOMEM;
}

static int __init ums9117_ca7_suspend_init(void)
{
	size_t size = ums9117_ca7_resume_end - ums9117_ca7_resume_start;
	size_t code_size = ums9117_ca7_resume_data - ums9117_ca7_resume_start;
	struct resource resource;
	int ret;

	if (size > UMS9117_RESUME_SRAM_BYTES || !code_size ||
	    !IS_ALIGNED(code_size, sizeof(u32)) ||
	    code_size + 2 * sizeof(u32) != size)
		return -EINVAL;

	ret = ums9117_suspend_map_syscon("sprd,ums9117-pmu-apb", SZ_4K * 3,
					 &resource, &ums9117_pmu);
	if (ret)
		return ret;
	if (upper_32_bits(resource.start + UMS9117_PMU_PUB_ACC_RDY)) {
		ret = -EINVAL;
		goto unmap_pmu;
	}
	ums9117_pub_ready_phys = resource.start + UMS9117_PMU_PUB_ACC_RDY;

	ret = ums9117_suspend_map_syscon("sprd,ums9117-aon-apb", SZ_4K * 3,
					 &resource, &ums9117_aon_apb);
	if (ret)
		goto unmap_pmu;

	ret = -ENOMEM;
	ums9117_aon_intc = ioremap(UMS9117_AON_INTC_PHYS, SZ_4K);
	if (!ums9117_aon_intc)
		goto unmap_aon_apb;
	ums9117_resume_sram =
		ioremap(UMS9117_RESUME_SRAM_PHYS, UMS9117_RESUME_SRAM_BYTES);
	if (!ums9117_resume_sram)
		goto unmap_aon_intc;

	suspend_set_ops(&ums9117_ca7_suspend_ops);
	return 0;

unmap_aon_intc:
	iounmap(ums9117_aon_intc);
unmap_aon_apb:
	iounmap(ums9117_aon_apb);
unmap_pmu:
	iounmap(ums9117_pmu);
	return ret;
}
late_initcall(ums9117_ca7_suspend_init);
