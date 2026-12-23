// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2024-2026 Broadcom Corporation
 */
#include <linux/iopoll.h>
#include "stmmac.h"
#include "dwxgmac2.h"
#include "dw25gmac.h"

u32 dw25gmac_decode_vdma_count(u32 regval)
{
	/* compressed encoding for vdma count */
	if (regval < 16) /* Direct mapping */
		return regval + 1;
	else if (regval < 20) /* 20, 24, 28, 32 */
		return 20 + (regval - 16) * 4;
	else if (regval < 24) /* 40, 48, 56, 64 */
		return 40 + (regval - 20) * 8;
	else if (regval < 28) /* 80, 96, 112, 128 */
		return 80 + (regval - 24) * 16;
	else  /* not defined */
		return 0;
}

static int rd_dma_ch_ind(void __iomem *ioaddr, u8 mode, u32 channel, int *value)
{
	u32 reg_val = 0;
	int ret;

	reg_val |= FIELD_PREP(XXVGMAC_MODE_SELECT, mode);
	reg_val |= FIELD_PREP(XXVGMAC_ADDR_OFFSET, channel);
	reg_val |= XXVGMAC_CMD_TYPE | XXVGMAC_OB;
	writel(reg_val, ioaddr + XXVGMAC_DMA_CH_IND_CONTROL);
	ret = readl_poll_timeout(ioaddr + XXVGMAC_DMA_CH_IND_CONTROL, reg_val,
				 !(reg_val & XXVGMAC_OB), 100, 10000);
	if (ret) {
		pr_err("dw25gmac indirect read timedout on channel %d", channel);
		return ret;
	}
	*value = readl(ioaddr + XXVGMAC_DMA_CH_IND_DATA);
	return ret;
}

static int wr_dma_ch_ind(void __iomem *ioaddr, u8 mode, u32 channel, u32 val)
{
	u32 reg_val = 0;
	int ret;

	writel(val, ioaddr + XXVGMAC_DMA_CH_IND_DATA);
	reg_val |= FIELD_PREP(XXVGMAC_MODE_SELECT, mode);
	reg_val |= FIELD_PREP(XXVGMAC_ADDR_OFFSET, channel);
	reg_val |= XXVGMAC_OB;
	writel(reg_val, ioaddr + XXVGMAC_DMA_CH_IND_CONTROL);
	ret = readl_poll_timeout(ioaddr + XXVGMAC_DMA_CH_IND_CONTROL, reg_val,
				 !(reg_val & XXVGMAC_OB), 100, 10000);
	if (ret)
		pr_err("dw25gmac indirect write timedout on channel %d", channel);
	return ret;
}

static u32 dw25gmac_tc(const struct stmmac_dma_cfg *dma_cfg,
		       const u8 *map, u32 chan)
{
	if (map && chan < dma_cfg->dma_map_size)
		return map[chan];

	return chan < 8 ? chan : chan - 7;
}

void dw25gmac_dma_init(void __iomem *ioaddr,
		       struct stmmac_dma_cfg *dma_cfg)
{
	u32 tx_pdmas, rx_pdmas;
	u32 hw_cap;
	u32 value;
	int ret;
	u32 i;

	if (readl_poll_timeout(ioaddr + XGMAC_DMA_MODE, value,
			       value & XXVGMAC_HMIC, 10, 200000))
		pr_warn("dw25gmac: timeout waiting for HMIC\n");

	value = readl(ioaddr + XGMAC_DMA_SYSBUS_MODE);
	value &= ~(XGMAC_AAL | XGMAC_EAME);
	if (dma_cfg->aal)
		value |= XGMAC_AAL;
	if (dma_cfg->eame)
		value |= XGMAC_EAME;
	writel(value, ioaddr + XGMAC_DMA_SYSBUS_MODE);

	/* Get PDMA counts from HW */
	hw_cap = readl(ioaddr + XGMAC_HW_FEATURE2);
	tx_pdmas = FIELD_GET(XGMAC_HWFEAT_TXQCNT, hw_cap) + 1;
	rx_pdmas = FIELD_GET(XGMAC_HWFEAT_RXQCNT, hw_cap) + 1;

	/* Initialize all PDMAs with burst length fields */
	for (i = 0; i < tx_pdmas; i++) {
		ret = rd_dma_ch_ind(ioaddr, MODE_TXEXTCFG, i, &value);
		if (ret)
			continue;
		value &= ~(XXVGMAC_TXPBL | XXVGMAC_TPBLX8_MODE);
		if (dma_cfg->pblx8)
			value |= XXVGMAC_TPBLX8_MODE;
		value |= FIELD_PREP(XXVGMAC_TXPBL, dma_cfg->pbl);
		wr_dma_ch_ind(ioaddr, MODE_TXEXTCFG, i, value);
	}

	for (i = 0; i < rx_pdmas; i++) {
		ret = rd_dma_ch_ind(ioaddr, MODE_RXEXTCFG, i, &value);
		if (ret)
			continue;
		value &= ~(XXVGMAC_RXPBL | XXVGMAC_RPBLX8_MODE);
		if (dma_cfg->pblx8)
			value |= XXVGMAC_RPBLX8_MODE;
		value |= FIELD_PREP(XXVGMAC_RXPBL, dma_cfg->pbl);
		wr_dma_ch_ind(ioaddr, MODE_RXEXTCFG, i, value);
	}
}

static void
dw25gmac_dma_map_tx_chan(struct stmmac_priv *priv, void __iomem *ioaddr,
			 u32 chan)
{
	const struct dwxgmac_addrs *addrs = &priv->hw->dwxgmac_addrs;
	const struct stmmac_dma_cfg *dma_cfg = priv->plat->dma_cfg;
	u32 pdma_tc, vdma_tc;
	u32 value;

	pdma_tc = dw25gmac_tc(dma_cfg, dma_cfg->pdma_tc_map, chan);
	vdma_tc = dw25gmac_tc(dma_cfg, dma_cfg->vdma_tc_map, chan);

	if (rd_dma_ch_ind(ioaddr, MODE_TXEXTCFG, chan, &value))
		return;
	value = u32_replace_bits(value, pdma_tc, XXVGMAC_TP2TCMP);
	value = u32_replace_bits(value, 15, XXVGMAC_ORRQ);
	if (wr_dma_ch_ind(ioaddr, MODE_TXEXTCFG, chan, value))
		return;

	value = readl(ioaddr + XGMAC_DMA_CH_TX_CONTROL(addrs, chan));
	value = u32_replace_bits(value, vdma_tc, XXVGMAC_TVDMA2TCMP);
	writel(value, ioaddr + XGMAC_DMA_CH_TX_CONTROL(addrs, chan));
}

static void
dw25gmac_dma_map_rx_chan(struct stmmac_priv *priv, void __iomem *ioaddr,
			 u32 chan, bool enable_pdma)
{
	const struct dwxgmac_addrs *addrs = &priv->hw->dwxgmac_addrs;
	const struct stmmac_dma_cfg *dma_cfg = priv->plat->dma_cfg;
	u32 pdma_tc, vdma_tc;
	u32 value;

	pdma_tc = dw25gmac_tc(dma_cfg, dma_cfg->pdma_tc_map, chan);
	vdma_tc = dw25gmac_tc(dma_cfg, dma_cfg->vdma_tc_map, chan);

	if (rd_dma_ch_ind(ioaddr, MODE_RXEXTCFG, chan, &value))
		return;
	value = u32_replace_bits(value, pdma_tc, XXVGMAC_RP2TCMP);
	value = u32_replace_bits(value, 15, XXVGMAC_OWRQ);
	if (enable_pdma)
		value |= XXVGMAC_RXPEN;
	else
		value &= ~XXVGMAC_RXPEN;
	if (wr_dma_ch_ind(ioaddr, MODE_RXEXTCFG, chan, value))
		return;

	value = readl(ioaddr + XGMAC_DMA_CH_RX_CONTROL(addrs, chan));
	value = u32_replace_bits(value, vdma_tc, XXVGMAC_RVDMA2TCMP);
	writel(value, ioaddr + XGMAC_DMA_CH_RX_CONTROL(addrs, chan));
}

void dw25gmac_dma_init_tx_chan(struct stmmac_priv *priv,
			       void __iomem *ioaddr,
			       struct stmmac_dma_cfg *dma_cfg,
			       dma_addr_t dma_addr, u32 chan)
{
	const struct dwxgmac_addrs *addrs = &priv->hw->dwxgmac_addrs;
	u32 value;
	int ret;

	/* Descriptor cache size and prefetch threshold size */
	ret = rd_dma_ch_ind(ioaddr, MODE_TXDESCCTRL, chan, &value);
	if (ret)
		return;
	value &= ~XXVGMAC_TXDCSZ;
	value |= FIELD_PREP(XXVGMAC_TXDCSZ,
			    XXVGMAC_TXDCSZ_256BYTES);
	value &= ~XXVGMAC_TDPS;
	value |= FIELD_PREP(XXVGMAC_TDPS, XXVGMAC_TDPS_HALF);
	ret = wr_dma_ch_ind(ioaddr, MODE_TXDESCCTRL, chan, value);
	if (ret)
		return;

	dw25gmac_dma_map_tx_chan(priv, ioaddr, chan);

	writel(upper_32_bits(dma_addr),
	       ioaddr + XGMAC_DMA_CH_TxDESC_HADDR(addrs, chan));
	writel(lower_32_bits(dma_addr),
	       ioaddr + XGMAC_DMA_CH_TxDESC_LADDR(addrs, chan));
}

void dw25gmac_dma_init_rx_chan(struct stmmac_priv *priv,
			       void __iomem *ioaddr,
			       struct stmmac_dma_cfg *dma_cfg,
			       dma_addr_t dma_addr, u32 chan)
{
	const struct dwxgmac_addrs *addrs = &priv->hw->dwxgmac_addrs;
	u32 value;
	int ret;

	/* Descriptor cache size and prefetch threshold size */
	ret = rd_dma_ch_ind(ioaddr, MODE_RXDESCCTRL, chan, &value);
	if (ret)
		return;
	value &= ~XXVGMAC_RXDCSZ;
	value |= FIELD_PREP(XXVGMAC_RXDCSZ,
			    XXVGMAC_RXDCSZ_256BYTES);
	value &= ~XXVGMAC_RDPS;
	value |= FIELD_PREP(XXVGMAC_RDPS, XXVGMAC_RDPS_HALF);
	ret = wr_dma_ch_ind(ioaddr, MODE_RXDESCCTRL, chan, value);
	if (ret)
		return;

	dw25gmac_dma_map_rx_chan(priv, ioaddr, chan, true);

	writel(upper_32_bits(dma_addr),
	       ioaddr + XGMAC_DMA_CH_RxDESC_HADDR(addrs, chan));
	writel(lower_32_bits(dma_addr),
	       ioaddr + XGMAC_DMA_CH_RxDESC_LADDR(addrs, chan));
}

void dw25gmac_dma_map_tx_offline_chan(struct stmmac_priv *priv,
				      void __iomem *ioaddr, u32 chan)
{
	const struct dwxgmac_addrs *addrs = &priv->hw->dwxgmac_addrs;
	u32 value;

	if (rd_dma_ch_ind(ioaddr, MODE_TXDESCCTRL, chan, &value))
		return;
	value &= ~(XXVGMAC_TXDCSZ | XXVGMAC_TDPS);
	if (wr_dma_ch_ind(ioaddr, MODE_TXDESCCTRL, chan, value))
		return;

	dw25gmac_dma_map_tx_chan(priv, ioaddr, chan);

	value = readl(ioaddr + XGMAC_DMA_CH_TX_CONTROL(addrs, chan));
	value &= ~XGMAC_TXST;
	writel(value, ioaddr + XGMAC_DMA_CH_TX_CONTROL(addrs, chan));
}

void dw25gmac_dma_map_rx_offline_chan(struct stmmac_priv *priv,
				      void __iomem *ioaddr, u32 chan)
{
	const struct dwxgmac_addrs *addrs = &priv->hw->dwxgmac_addrs;
	u32 value;

	if (rd_dma_ch_ind(ioaddr, MODE_RXDESCCTRL, chan, &value))
		return;
	value &= ~(XXVGMAC_RXDCSZ | XXVGMAC_RDPS);
	if (wr_dma_ch_ind(ioaddr, MODE_RXDESCCTRL, chan, value))
		return;

	dw25gmac_dma_map_rx_chan(priv, ioaddr, chan, false);

	value = readl(ioaddr + XGMAC_DMA_CH_RX_CONTROL(addrs, chan));
	value &= ~XGMAC_RXST;
	writel(value, ioaddr + XGMAC_DMA_CH_RX_CONTROL(addrs, chan));
}

void dw25gmac_desc_cache_compute(void __iomem *ioaddr)
{
	u32 value;

	value = readl(ioaddr + XGMAC_DMA_MODE);
	value |= XXVGMAC_DSCB;
	writel(value, ioaddr + XGMAC_DMA_MODE);

	if (readl_poll_timeout(ioaddr + XGMAC_DMA_MODE, value,
			       !(value & XXVGMAC_DSCB), 10, 200))
		pr_warn("dw25gmac: timeout waiting for DSCB completion\n");
}
