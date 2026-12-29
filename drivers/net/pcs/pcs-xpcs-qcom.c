// SPDX-License-Identifier: GPL-2.0-only
/*
 * Qualcomm Nord DesignWare XPCS platform driver
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/atomic.h>
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/mdio.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/property.h>

#include "pcs-xpcs.h"

/* Byte offsets and sizes of the 32-bit register windows. */
#define QCOM_XPCS_SR_PCS_BASE	0x0000
#define QCOM_XPCS_SR_PCS_SIZE	0x2000
#define QCOM_XPCS_VR_PCS_BASE	0x2000
#define QCOM_XPCS_VR_PCS_SIZE	0x1000
#define QCOM_XPCS_SR_MII_BASE	0x4000
#define QCOM_XPCS_SR_MII_SIZE	0x1000
#define QCOM_XPCS_VR_MII_BASE	0x5000
#define QCOM_XPCS_VR_MII_SIZE	0x0100
#define QCOM_XPCS_REG_SIZE	0x5100
#define QCOM_XPCS_VENDOR		0x8000

struct qcom_xpcs {
	struct device *dev;
	void __iomem *base;
	struct clk *csr_clk;
	const struct dw_xpcs_platform_data *pdata;
};

/*
 * Temporarily document all registers implemented by this IP to aid review.
 *
 * MMD 3 (PCS), standard register window: 38 registers
 * C45     MMIO    Register
 * 0x0000  0x0000  SR_XS_PCS_CTRL1
 * 0x0001  0x0004  SR_XS_PCS_STS1
 * 0x0002  0x0008  SR_XS_PCS_DEV_ID1
 * 0x0003  0x000c  SR_XS_PCS_DEV_ID2
 * 0x0004  0x0010  SR_XS_PCS_SPD_ABL
 * 0x0005  0x0014  SR_XS_PCS_DEV_PKG1
 * 0x0006  0x0018  SR_XS_PCS_DEV_PKG2
 * 0x0007  0x001c  SR_XS_PCS_CTRL2
 * 0x0008  0x0020  SR_XS_PCS_STS2
 * 0x0009  0x0024  SR_XS_PCS_STS3
 * 0x000e  0x0038  SR_XS_PCS_PKG1
 * 0x000f  0x003c  SR_XS_PCS_PKG2
 * 0x0014  0x0050  SR_XS_PCS_EEE_ABL
 * 0x0015  0x0054  SR_XS_PCS_EEE_ABL2
 * 0x0016  0x0058  SR_XS_PCS_EEE_WKERR
 * 0x0018  0x0060  SR_XS_PCS_LSTS
 * 0x0019  0x0064  SR_XS_PCS_TCTRL
 * 0x0020  0x0080  SR_XS_PCS_KR_STS1
 * 0x0021  0x0084  SR_XS_PCS_KR_STS2
 * 0x0022  0x0088  SR_XS_PCS_TP_A0
 * 0x0023  0x008c  SR_XS_PCS_TP_A1
 * 0x0024  0x0090  SR_XS_PCS_TP_A2
 * 0x0025  0x0094  SR_XS_PCS_TP_A3
 * 0x0026  0x0098  SR_XS_PCS_TP_B0
 * 0x0027  0x009c  SR_XS_PCS_TP_B1
 * 0x0028  0x00a0  SR_XS_PCS_TP_B2
 * 0x0029  0x00a4  SR_XS_PCS_TP_B3
 * 0x002a  0x00a8  SR_XS_PCS_TP_CTRL
 * 0x002b  0x00ac  SR_XS_PCS_TP_ERRCTR
 * 0x0708  0x1c20  SR_PCS_TIME_SYNC_PCS_ABL
 * 0x0709  0x1c24  SR_PCS_TIME_SYNC_TX_MAX_DLY_LWR
 * 0x070a  0x1c28  SR_PCS_TIME_SYNC_TX_MAX_DLY_UPR
 * 0x070b  0x1c2c  SR_PCS_TIME_SYNC_TX_MIN_DLY_LWR
 * 0x070c  0x1c30  SR_PCS_TIME_SYNC_TX_MIN_DLY_UPR
 * 0x070d  0x1c34  SR_PCS_TIME_SYNC_RX_MAX_DLY_LWR
 * 0x070e  0x1c38  SR_PCS_TIME_SYNC_RX_MAX_DLY_UPR
 * 0x070f  0x1c3c  SR_PCS_TIME_SYNC_RX_MIN_DLY_LWR
 * 0x0710  0x1c40  SR_PCS_TIME_SYNC_RX_MIN_DLY_UPR
 *
 * MMD 3 (PCS), vendor-specific register window: 23 registers
 * C45     MMIO    Register
 * 0x8000  0x2000  VR_XS_PCS_DIG_CTRL1
 * 0x8001  0x2004  VR_XS_PCS_DIG_CTRL2
 * 0x8002  0x2008  VR_XS_PCS_DIG_ERRCNT_SEL
 * 0x8004  0x2010  VR_XS_PCS_XAUI_CTRL
 * 0x8005  0x2014  VR_XS_PCS_DEBUG_CTRL
 * 0x8006  0x2018  VR_XS_PCS_EEE_MCTRL0
 * 0x8007  0x201c  VR_XS_PCS_KR_CTRL
 * 0x8008  0x2020  VR_XS_PCS_EEE_TXTIMER
 * 0x8009  0x2024  VR_XS_PCS_EEE_RXTIMER
 * 0x800b  0x202c  VR_XS_PCS_EEE_MCTRL1
 * 0x8010  0x2040  VR_XS_PCS_DIG_STS
 * 0x8011  0x2044  VR_XS_PCS_ICG_ERRCNT1
 * 0x8015  0x2054  VR_XS_PCS_GPIO
 * 0x8018  0x2060  VR_XS_PCS_CDT_STS
 * 0x8019  0x2064  VR_XS_PCS_MISC_STS
 * 0x801f  0x207c  VR_XS_PCS_NSNPS_EEE_CTRL
 * 0x80f0  0x23c0  VR_XS_PCS_SFTY_UE_INTR0
 * 0x80f1  0x23c4  VR_XS_PCS_SFTY_ERR_INJ
 * 0x80f2  0x23c8  VR_XS_PCS_SFTY_CE_INTR
 * 0x80f3  0x23cc  VR_XS_PCS_SFTY_DBG_CTRL
 * 0x80f4  0x23d0  VR_XS_PCS_SFTY_DISABLE
 * 0x80f5  0x23d4  VR_XS_PCS_SFTY_TMR_CTRL
 * 0x80f8  0x23e0  VR_XS_PCS_SFTY_UE_INTR1
 *
 * MMD 31 (VEND2), SR_MII register window: 8 registers
 * C45     MMIO    Register
 * 0x0000  0x4000  SR_MII_CTRL
 * 0x0001  0x4004  SR_MII_STS
 * 0x0002  0x4008  SR_MII_DEV_ID1
 * 0x0003  0x400c  SR_MII_DEV_ID2
 * 0x0004  0x4010  SR_MII_AN_ADV
 * 0x0005  0x4014  SR_MII_LP_BABL
 * 0x0006  0x4018  SR_MII_AN_EXPN
 * 0x000f  0x403c  SR_MII_EXT_STS
 *
 * MMD 31 (VEND2), VR_MII register window: 5 registers
 * C45     MMIO    Register
 * 0x8000  0x5000  VR_MII_DIG_CTRL1
 * 0x8001  0x5004  VR_MII_AN_CTRL
 * 0x8002  0x5008  VR_MII_AN_INTR_STS
 * 0x8004  0x5010  VR_MII_DIG_CTRL3
 * 0x800a  0x5028  VR_MII_LINK_TIMER_CTRL
 *
 */
static int qcom_xpcs_reg_offset(int devad, int reg)
{
	unsigned int base, size;

	if (reg < 0 || reg > 0xffff)
		return -EINVAL;

	switch (devad) {
	case MDIO_MMD_PCS:
		if (reg & QCOM_XPCS_VENDOR) {
			base = QCOM_XPCS_VR_PCS_BASE;
			size = QCOM_XPCS_VR_PCS_SIZE;
		} else {
			base = QCOM_XPCS_SR_PCS_BASE;
			size = QCOM_XPCS_SR_PCS_SIZE;
		}
		break;
	case MDIO_MMD_VEND2:
		if (reg & QCOM_XPCS_VENDOR) {
			base = QCOM_XPCS_VR_MII_BASE;
			size = QCOM_XPCS_VR_MII_SIZE;
		} else {
			base = QCOM_XPCS_SR_MII_BASE;
			size = QCOM_XPCS_SR_MII_SIZE;
		}
		break;
	default:
		return -EINVAL;
	}

	reg &= ~QCOM_XPCS_VENDOR;
	if ((unsigned int)reg >= size / sizeof(u32))
		return -EINVAL;

	return base + reg * sizeof(u32);
}

static int qcom_xpcs_read_c45(struct mii_bus *bus, int addr, int devad, int reg)
{
	struct qcom_xpcs *xpcs = bus->priv;
	int offset, ret;

	if (addr != 0)
		return -ENODEV;

	/* IEEE 802.3 clause 45.2: undefined registers read as zero. */
	offset = qcom_xpcs_reg_offset(devad, reg);
	if (offset < 0)
		return 0;

	ret = pm_runtime_resume_and_get(xpcs->dev);
	if (ret < 0)
		return ret;

	ret = readl(xpcs->base + offset) & 0xffff;
	pm_runtime_put(xpcs->dev);
	return ret;
}

static int qcom_xpcs_write_c45(struct mii_bus *bus, int addr, int devad, int reg,
			       u16 val)
{
	struct qcom_xpcs *xpcs = bus->priv;
	int offset, ret;

	if (addr != 0)
		return -ENODEV;

	offset = qcom_xpcs_reg_offset(devad, reg);
	if (offset < 0)
		return 0;

	ret = pm_runtime_resume_and_get(xpcs->dev);
	if (ret < 0)
		return ret;

	writel(val, xpcs->base + offset);
	pm_runtime_put(xpcs->dev);
	return 0;
}

static int qcom_xpcs_read_c22(struct mii_bus *bus, int addr, int reg)
{
	return qcom_xpcs_read_c45(bus, addr, MDIO_MMD_VEND2, reg);
}

static int qcom_xpcs_write_c22(struct mii_bus *bus, int addr, int reg, u16 val)
{
	return qcom_xpcs_write_c45(bus, addr, MDIO_MMD_VEND2, reg, val);
}

static void qcom_xpcs_exit_pm(void *data)
{
	struct qcom_xpcs *xpcs = data;

	pm_runtime_put_noidle(xpcs->dev);
	pm_runtime_disable(xpcs->dev);
	if (!pm_runtime_status_suspended(xpcs->dev))
		clk_disable_unprepare(xpcs->csr_clk);
	pm_runtime_set_suspended(xpcs->dev);
	if (IS_ENABLED(CONFIG_PM))
		dev_pm_genpd_rpm_always_on(xpcs->dev, false);
}

static int qcom_xpcs_probe(struct platform_device *pdev)
{
	static atomic_t id = ATOMIC_INIT(-1);
	struct device *dev = &pdev->dev;
	struct mdio_device *mdiodev;
	struct qcom_xpcs *xpcs;
	struct resource *res;
	struct mii_bus *bus;
	struct clk *eee_clk;
	int ret;

	xpcs = devm_kzalloc_obj(dev, *xpcs);
	if (!xpcs)
		return -ENOMEM;
	xpcs->dev = dev;
	platform_set_drvdata(pdev, xpcs);
	xpcs->pdata = device_get_match_data(dev);
	if (!xpcs->pdata)
		return -EINVAL;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res || resource_size(res) < QCOM_XPCS_REG_SIZE)
		return dev_err_probe(dev, -EINVAL, "Invalid register aperture\n");
	xpcs->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(xpcs->base))
		return PTR_ERR(xpcs->base);

	/* Keep the optional EEE clock enabled while the PCS provider is active. */
	eee_clk = devm_clk_get_optional_enabled(dev, "eee");
	if (IS_ERR(eee_clk))
		return dev_err_probe(dev, PTR_ERR(eee_clk), "Failed to enable EEE clock\n");
	xpcs->csr_clk = devm_clk_get(dev, "csr");
	if (IS_ERR(xpcs->csr_clk))
		return dev_err_probe(dev, PTR_ERR(xpcs->csr_clk), "Failed to get CSR clock\n");

	ret = clk_prepare_enable(xpcs->csr_clk);
	if (ret)
		return ret;
	ret = pm_runtime_set_active(dev);
	if (ret)
		goto err_clk;

	/* Gate CSR access at runtime without losing the PCS state. */
	if (IS_ENABLED(CONFIG_PM)) {
		ret = dev_pm_genpd_rpm_always_on(dev, true);
		if (ret)
			goto err_clk;
	}
	pm_runtime_enable(dev);
	ret = devm_add_action_or_reset(dev, qcom_xpcs_exit_pm, xpcs);
	if (ret)
		return ret;

	bus = devm_mdiobus_alloc_size(dev, 0);
	if (!bus)
		return -ENOMEM;
	bus->name = "Qualcomm Nord DW XPCS MCI/APB3";
	bus->parent = dev;
	bus->priv = xpcs;
	bus->phy_mask = ~0;
	bus->read = qcom_xpcs_read_c22;
	bus->write = qcom_xpcs_write_c22;
	bus->read_c45 = qcom_xpcs_read_c45;
	bus->write_c45 = qcom_xpcs_write_c45;
	snprintf(bus->id, MII_BUS_ID_SIZE, "qcom-xpcs-%x", atomic_inc_return(&id));
	ret = devm_mdiobus_register(dev, bus);
	if (ret)
		return ret;

	mdiodev = mdio_device_create(bus, 0);
	if (IS_ERR(mdiodev))
		return PTR_ERR(mdiodev);
	device_set_node(&mdiodev->dev, fwnode_handle_get(dev_fwnode(dev)));
	dev_set_of_node_reused(&mdiodev->dev);
	/* Consumers find this child with xpcs_create_fwnode(). */
	mdiodev->dev.platform_data = (void *)xpcs->pdata;
	ret = mdio_device_register(mdiodev);
	if (ret) {
		mdio_device_free(mdiodev);
		return ret;
	}

	/*
	 * WORKAROUND: gating the CSR clock at runtime resets Nord RRD at
	 * boot. Hold a runtime PM reference so the clock stays enabled.
	 */
	pm_runtime_get_noresume(dev);
	return 0;

err_clk:
	clk_disable_unprepare(xpcs->csr_clk);
	pm_runtime_set_suspended(dev);
	return ret;
}

static int qcom_xpcs_runtime_suspend(struct device *dev)
{
	struct qcom_xpcs *xpcs = dev_get_drvdata(dev);

	clk_disable_unprepare(xpcs->csr_clk);
	return 0;
}

static int qcom_xpcs_runtime_resume(struct device *dev)
{
	struct qcom_xpcs *xpcs = dev_get_drvdata(dev);

	return clk_prepare_enable(xpcs->csr_clk);
}

static DEFINE_RUNTIME_DEV_PM_OPS(qcom_xpcs_pm_ops,
				qcom_xpcs_runtime_suspend,
				qcom_xpcs_runtime_resume, NULL);

static const struct dw_xpcs_platform_data qcom_nord_xpcs_data = {
	.info = {
		.pcs = DW_XPCS_ID_NATIVE,
		.pma = DW_XPCS_PMA_ID_NATIVE,
	},
	.flags = DW_XPCS_USXGMII_C37_AN,
};

static const struct of_device_id qcom_xpcs_of_match[] = {
	{ .compatible = "qcom,nord-dw-xpcs", .data = &qcom_nord_xpcs_data },
	{ }
};
MODULE_DEVICE_TABLE(of, qcom_xpcs_of_match);

static struct platform_driver qcom_xpcs_driver = {
	.probe = qcom_xpcs_probe,
	.driver = {
		.name = "qcom-xpcs",
		.of_match_table = qcom_xpcs_of_match,
		.pm = pm_ptr(&qcom_xpcs_pm_ops),
	},
};
module_platform_driver(qcom_xpcs_driver);

MODULE_DESCRIPTION("Qualcomm Nord DesignWare XPCS platform driver");
MODULE_LICENSE("GPL");
