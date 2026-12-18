// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2024-2026 Broadcom Corporation
 *
 * PCI driver for ethernet interface of BCM8958X automotive switch chip.
 *
 * High level block diagram of the device.
 *              +=================================+
 *              |       Host CPU/Linux            |
 *              +=================================+
 *                         || PCIe
 *                         ||
 *         +==========================================+
 *         |           +--------------+               |
 *         |           | PCIE Endpoint|               |
 *         |           | Ethernet     |               |
 *         |           | Controller   |               |
 *         |           |   DMA        |               |
 *         |           +--------------+               |
 *         |           |   MAC        |   BCM8958X    |
 *         |           +--------------+   SoC         |
 *         |               || XGMII                   |
 *         |               ||                         |
 *         |           +--------------+               |
 *         |           | Ethernet     |               |
 *         |           | switch       |               |
 *         |           +--------------+               |
 *         |             || || || ||                  |
 *         +==========================================+
 *                       || || || || More external interfaces
 *
 * This SoC device has PCIe ethernet MAC directly attached to an integrated
 * ethernet switch using XGMII interface. Since devicetree support is not
 * available on this platform, a software node is created to enable
 * fixed-link support using phylink driver.
 */

#include <linux/clk-provider.h>
#include <linux/dmi.h>
#include <linux/pci.h>
#include <linux/phy.h>
#include <linux/of_mdio.h>
#include "stmmac.h"
#include "stmmac_libpci.h"
#include "dwxgmac2.h"
#include "dw25gmac.h"

#define PCI_DEVICE_ID_BCM8958X			0xa00d

/* TX and RX Queue counts */
#define BRCM_TX_Q_COUNT				4
#define BRCM_RX_Q_COUNT				4

#define BRCM_XGMAC_BAR0_MASK			BIT(0)

#define BRCM_XGMAC_IOMEM_MISC_REG_OFFSET	0x0
#define BRCM_XGMAC_IOMEM_MBOX_REG_OFFSET	0x1000
#define BRCM_XGMAC_IOMEM_CFG_REG_OFFSET		0x3000

#define XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_LOW	0x940
#define XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_LO_VALUE	0x00000001
#define XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_HIGH	0x944
#define XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_HI_VALUE	0x88000000

#define XGMAC_PCIE_MISC_MII_CTRL_OFFSET			0x4
#define XGMAC_PCIE_MISC_MII_CTRL_PAUSE_RX		BIT(0)
#define XGMAC_PCIE_MISC_MII_CTRL_PAUSE_TX		BIT(1)
#define XGMAC_PCIE_MISC_MII_CTRL_LINK_UP		BIT(2)
#define XGMAC_PCIE_MISC_PCIESS_CTRL_OFFSET		0x8
#define XGMAC_PCIE_MISC_PCIESS_CTRL_EN_MSI_MSIX		BIT(9)
#define XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_LO_OFFSET	0x90
#define XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_LO_VALUE	0x00000001
#define XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_HI_OFFSET	0x94
#define XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_HI_VALUE	0x88000000
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST0_OFFSET	0x700
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST0_VALUE	1
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST1_OFFSET	0x704
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST1_VALUE	1
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST_DBELL_OFFSET	0x728
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST_DBELL_VALUE	1
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_SBD_ALL_OFFSET	0x740
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_SBD_ALL_VALUE	0

/* MSIX Vector map register starting offsets */
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_RX0_PF0_OFFSET	0x840
#define XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_TX0_PF0_OFFSET	0x890
#define BRCM_XGMAC_MSI_MAC_VECTOR		0
#define BRCM_PER_CH_INT_VECTOR_START		1
#define BRCM_VECTOR_MAX		(BRCM_RX_Q_COUNT + BRCM_TX_Q_COUNT + 1)

#define BRCM_MAX_VLANS				32

static const struct property_entry fixed_link_properties[] = {
	PROPERTY_ENTRY_U32("speed", 10000),
	PROPERTY_ENTRY_BOOL("full-duplex"),
	PROPERTY_ENTRY_BOOL("pause"),
	{ }
};

#define BRCM_SWNODE_PARENT			0
#define BRCM_SWNODE_FIXED_LINK			1
#define BRCM_SWNODE_SENTINEL			2

struct brcm_priv_data {
	void __iomem *misc_regs;    /* MISC  Registers*/
	const struct software_node *nodes[BRCM_SWNODE_SENTINEL + 1];
};

static void misc_iowrite(struct brcm_priv_data *brcm_priv,
			 u32 reg, u32 val)
{
	iowrite32(val, brcm_priv->misc_regs + reg);
}

static void brcm_free_irq_vectors(void *data)
{
	struct pci_dev *pdev = data;

	pci_free_irq_vectors(pdev);
}

static int brcm_config_multi_msi(struct pci_dev *pdev,
				 struct plat_stmmacenet_data *plat,
				 struct stmmac_resources *res)
{
	int vector;
	int ret;
	int i;

	ret = pci_alloc_irq_vectors(pdev, BRCM_VECTOR_MAX, BRCM_VECTOR_MAX,
				    PCI_IRQ_MSI | PCI_IRQ_MSIX);
	if (ret < 0) {
		dev_err(&pdev->dev, "%s: multi MSI enablement failed\n",
			__func__);
		return ret;
	}

	vector = BRCM_XGMAC_MSI_MAC_VECTOR;
	res->irq = pci_irq_vector(pdev, vector++);
	for (i = 0; i < BRCM_RX_Q_COUNT; i++, vector++)
		res->rx_irq[i] = pci_irq_vector(pdev, vector);
	for (i = 0; i < BRCM_TX_Q_COUNT; i++, vector++)
		res->tx_irq[i] = pci_irq_vector(pdev, vector);

	plat->flags |= STMMAC_FLAG_MULTI_MSI_EN;
	plat->flags |= STMMAC_FLAG_TSO_EN;
	plat->flags |= STMMAC_FLAG_SPH_DISABLE;

	return devm_add_action_or_reset(&pdev->dev,
					brcm_free_irq_vectors, pdev);
}

static int brcm_register_swnodes(struct pci_dev *pci_dev, struct brcm_priv_data *brcm_priv)
{
	struct software_node *parent, *fixed_link;
	struct device *dev = &pci_dev->dev;
	int ret;

	parent = devm_kzalloc_obj(dev, *parent);
	fixed_link = devm_kzalloc_obj(dev, *fixed_link);
	if (!parent || !fixed_link)
		return -ENOMEM;

	parent->name = devm_kasprintf(dev, GFP_KERNEL, "brcm-swnode-%d",
				      pci_dev->bus->number);
	fixed_link->name = "fixed-link";

	fixed_link->parent = parent;
	fixed_link->properties = fixed_link_properties;

	brcm_priv->nodes[BRCM_SWNODE_PARENT] = parent;
	brcm_priv->nodes[BRCM_SWNODE_FIXED_LINK] = fixed_link;

	ret = software_node_register_node_group(brcm_priv->nodes);
	if (ret)
		return ret;

	device_add_software_node(&pci_dev->dev, parent);
	return 0;
}

static int brcm_drv_init(struct device *dev, void *bsp_priv)
{
	struct brcm_priv_data *brcm_priv = bsp_priv;
	struct pci_dev *pdev = to_pci_dev(dev);
	int vector;
	int ret;

	/* This device is directly attached to the switch chip internal to the
	 * SoC using XGMII interface. Since no MDIO is present, register
	 * fixed-link software_node to create phylink.
	 */
	ret = brcm_register_swnodes(pdev, brcm_priv);
	if (ret)
		return dev_err_probe(&pdev->dev, ret,
				     "failed to register software_node\n");

	pci_write_config_dword(pdev, XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_LOW,
			       XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_LO_VALUE);
	pci_write_config_dword(pdev, XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_HIGH,
			       XGMAC_PCIE_CFG_MSIX_ADDR_MATCH_HI_VALUE);

	misc_iowrite(brcm_priv, XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_LO_OFFSET,
		     XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_LO_VALUE);
	misc_iowrite(brcm_priv, XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_HI_OFFSET,
		     XGMAC_PCIE_MISC_MSIX_ADDR_MATCH_HI_VALUE);

	/* SBD Interrupt */
	misc_iowrite(brcm_priv, XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_SBD_ALL_OFFSET,
		     XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_SBD_ALL_VALUE);
	/* EP_DOORBELL Interrupt */
	misc_iowrite(brcm_priv,
		     XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST_DBELL_OFFSET,
		     XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST_DBELL_VALUE);
	/* EP_H0 Interrupt */
	misc_iowrite(brcm_priv,
		     XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST0_OFFSET,
		     XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST0_VALUE);
	/* EP_H1 Interrupt */
	misc_iowrite(brcm_priv,
		     XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST1_OFFSET,
		     XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_EP2HOST1_VALUE);

	vector = BRCM_PER_CH_INT_VECTOR_START;
	for (int i = 0, offset = XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_RX0_PF0_OFFSET;
	     i < BRCM_RX_Q_COUNT; i++, vector++, offset += 4)
		misc_iowrite(brcm_priv, offset, vector);
	for (int i = 0, offset = XGMAC_PCIE_MISC_MSIX_VECTOR_MAP_TX0_PF0_OFFSET;
	     i < BRCM_TX_Q_COUNT; i++, vector++, offset += 4)
		misc_iowrite(brcm_priv, offset, vector);

	/* Enable Switch Link */
	misc_iowrite(brcm_priv, XGMAC_PCIE_MISC_MII_CTRL_OFFSET,
		     XGMAC_PCIE_MISC_MII_CTRL_PAUSE_RX |
		     XGMAC_PCIE_MISC_MII_CTRL_PAUSE_TX |
		     XGMAC_PCIE_MISC_MII_CTRL_LINK_UP);
	/* Enable MSI-X */
	misc_iowrite(brcm_priv, XGMAC_PCIE_MISC_PCIESS_CTRL_OFFSET,
		     XGMAC_PCIE_MISC_PCIESS_CTRL_EN_MSI_MSIX);
	return 0;
}

static void brcm_drv_exit_cleanup(struct device *dev, void *bsp_priv)
{
	struct brcm_priv_data *brcm_priv = bsp_priv;
	struct pci_dev *pdev = to_pci_dev(dev);

	device_remove_software_node(&pdev->dev);
	software_node_unregister_node_group(brcm_priv->nodes);
}

static int brcm_pci_resume(struct device *dev, void *bsp_priv)
{
	/* Enable Switch Link */
	misc_iowrite(bsp_priv, XGMAC_PCIE_MISC_MII_CTRL_OFFSET,
		     XGMAC_PCIE_MISC_MII_CTRL_PAUSE_RX |
		     XGMAC_PCIE_MISC_MII_CTRL_PAUSE_TX |
		     XGMAC_PCIE_MISC_MII_CTRL_LINK_UP);

	return stmmac_pci_plat_resume(dev, bsp_priv);
}

static struct plat_stmmacenet_data *
brcm_plat_data_setup(struct pci_dev *pdev)
{
	struct plat_stmmacenet_data *plat;

	plat = stmmac_plat_dat_alloc(&pdev->dev);
	if (!plat)
		return NULL;

	plat->axi = devm_kzalloc_obj(&pdev->dev, *plat->axi);
	if (!plat->axi)
		return NULL;

	plat->core_type = DWMAC_CORE_XGMAC;
	plat->phy_interface = PHY_INTERFACE_MODE_XGMII;

	plat->dma_cfg->pbl = DEFAULT_DMA_PBL;
	plat->dma_cfg->pblx8 = true;
	plat->dma_cfg->eame = true;

	plat->axi->axi_wr_osr_lmt = 31;
	plat->axi->axi_rd_osr_lmt = 31;
	plat->axi->axi_blen_regval = DMA_AXI_BLEN64;
	plat->force_sf_dma_mode = true;
	plat->mac_port_sel_speed = SPEED_10000;
	plat->clk_ptp_rate = 125000000;
	plat->clk_ref_rate = 250000000;
	plat->tx_coe = true;
	plat->rx_coe = STMMAC_RX_COE_TYPE1;
	plat->rss_en = 1;
	plat->max_speed = SPEED_10000;
	plat->maxmtu = ETH_DATA_LEN;

	plat->tx_queues_to_use = BRCM_TX_Q_COUNT;
	plat->rx_queues_to_use = BRCM_RX_Q_COUNT;
	plat->tx_sched_algorithm = MTL_TX_ALGORITHM_SP;
	plat->rx_sched_algorithm = MTL_RX_ALGORITHM_SP;

	plat->init		= brcm_drv_init;
	plat->exit		= brcm_drv_exit_cleanup;
	plat->suspend		= stmmac_pci_plat_suspend;
	plat->resume		= brcm_pci_resume;

	return plat;
}

static int brcm_mac_setup(void *priv_data, struct mac_device_info *mac)
{
	struct stmmac_priv *priv = priv_data;

	/* The BCM8958X uses an early adopter version of XGMAC v4.00a.
	 * The MAC_Version register fields are reported by SoC as follows:
	 *     MAC_VERSION.SNPSVER : 0x32
	 *     MAC_VERSION.DEVID   : 0x76
	 * Override these values with first official DW25GMAC release
	 * versions so that the core driver treats this device as DW25GMAC.
	 */
	priv->synopsys_id = DW25GMAC_CORE_4_00;
	priv->dev_id = DW25GMAC_ID;
	dev_info(priv->device,
		 "Overriding MAC Versions: devid 0x%x, snpsver 0x%x\n",
		 priv->dev_id, priv->synopsys_id);

	dev_info(priv->device, "\tDW25GMAC\n");

	priv->dev->priv_flags |= IFF_UNICAST_FLT;
	mac->pcsr = priv->ioaddr;
	mac->multicast_filter_bins = priv->plat->multicast_filter_bins;
	mac->unicast_filter_entries = priv->plat->unicast_filter_entries;
	if (mac->multicast_filter_bins)
		mac->mcast_bits_log2 = ilog2(mac->multicast_filter_bins);

	mac->mii.addr = XGMAC_MDIO_ADDR;
	mac->mii.data = XGMAC_MDIO_DATA;
	mac->mii.addr_mask = GENMASK_U32(20, 16);
	mac->mii.reg_mask = GENMASK_U32(15, 0);
	mac->mii.clk_csr_mask = GENMASK_U32(21, 19);
	mac->link.caps = MAC_ASYM_PAUSE | MAC_SYM_PAUSE |
			 MAC_10000FD;
	mac->link.xgmii.speed10000 = XGMAC_CONFIG_SS_10000;
	mac->link.speed_mask = XGMAC_CONFIG_SS_MASK;
	mac->num_vlan = BRCM_MAX_VLANS;

	return 0;
}

static int dwxgmac_brcm_pci_probe(struct pci_dev *pdev,
				  const struct pci_device_id *id)
{
	struct plat_stmmacenet_data *plat;
	struct brcm_priv_data *brcm_priv;
	struct stmmac_resources res;
	int ret;

	brcm_priv = devm_kzalloc_obj(&pdev->dev, *brcm_priv);
	if (!brcm_priv)
		return -ENOMEM;

	plat = brcm_plat_data_setup(pdev);
	if (!plat)
		return -ENOMEM;
	plat->bsp_priv = brcm_priv;
	plat->mac_setup = brcm_mac_setup;

	/* Disable D3COLD as our device does not support it */
	pci_d3cold_disable(pdev);

	/* Enable PCI device */
	ret = pcim_enable_device(pdev);
	if (ret)
		return dev_err_probe(&pdev->dev, ret,
				     "failed to enable device\n");

	pci_set_master(pdev);

	memset(&res, 0, sizeof(res));
	res.addr = pcim_iomap_region(pdev, 0, pci_name(pdev));
	if (IS_ERR(res.addr))
		return dev_err_probe(&pdev->dev, PTR_ERR(res.addr),
				     "failed to map IO region\n");

	/* MISC Regs */
	brcm_priv->misc_regs = res.addr + BRCM_XGMAC_IOMEM_MISC_REG_OFFSET;
	res.addr += BRCM_XGMAC_IOMEM_CFG_REG_OFFSET;

	ret = brcm_config_multi_msi(pdev, plat, &res);
	if (ret)
		return dev_err_probe(&pdev->dev, ret,
				     "failed to configure IRQ\n");

	return stmmac_dvr_probe(&pdev->dev, plat, &res);
}

static void dwxgmac_brcm_pci_remove(struct pci_dev *pdev)
{
	stmmac_dvr_remove(&pdev->dev);
}

static const struct pci_device_id dwxgmac_brcm_id_table[] = {
	{ PCI_DEVICE(PCI_VENDOR_ID_BROADCOM, PCI_DEVICE_ID_BCM8958X) },
	{}
};

MODULE_DEVICE_TABLE(pci, dwxgmac_brcm_id_table);

static struct pci_driver dwxgmac_brcm_pci_driver = {
	.name = "brcm-bcm8958x",
	.id_table = dwxgmac_brcm_id_table,
	.probe	= dwxgmac_brcm_pci_probe,
	.remove = dwxgmac_brcm_pci_remove,
	.driver = {
		.pm = &stmmac_simple_pm_ops,
	},
};

module_pci_driver(dwxgmac_brcm_pci_driver);

MODULE_DESCRIPTION("Broadcom 10G Automotive Ethernet PCIe driver");
MODULE_LICENSE("GPL");
