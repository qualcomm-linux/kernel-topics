// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
/*
 * Qualcomm EUI-48 address nvmem layout driver
 *
 * Every cell node under this layout must carry qcom,byte-mask: bit i set means
 * physical byte i in the eFuse span contributes to the 6-byte output address.
 * Valid bytes are compacted in ascending bit-index order; remaining output bytes
 * are zeroed.  Even cells whose bytes are contiguous must set qcom,byte-mask
 * explicitly (e.g. <0x3f> to select all six bytes in order).
 *
 * Example (SA8797P eth1 — physical bytes 0-4,6 are selected, skipping byte 5
 * which belongs to eth0):
 *   reg            = <0x0 0x7>;   // physical span: bytes 0-6
 *   qcom,byte-mask = <0x5f>;      // bits 0,1,2,3,4,6 → output[0..5]
 *
 * QFPROM reads are 4-byte word-aligned; the driver aligns the read offset
 * down and uses byte_shift to skip the leading padding bytes during extraction.
 */
#include <linux/bitops.h>
#include <linux/etherdevice.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/nvmem-consumer.h>
#include <linux/nvmem-provider.h>
#include <linux/of.h>
#include <linux/overflow.h>

/* QFPROM register reads are 4-byte word aligned */
#define QCOM_QFPROM_WORD_SIZE    4U

/*
 * Cell parameters are packed into the priv pointer — no heap allocation,
 * no use-after-free risk if nvmem_unregister() races with nvmem_cell_read().
 * Bits [PRIV_SHIFT_BITS-1:0] hold byte_shift (0–3).
 * Bits [PRIV_SHIFT_BITS+31:PRIV_SHIFT_BITS] hold byte_mask (u32).
 * On 64-bit kernels this always fits (fls(u32) + 2 ≤ 34 ≤ 64).
 * On 32-bit kernels the driver rejects byte_mask values where
 * fls(byte_mask) + QCOM_EUI48_PRIV_SHIFT_BITS would exceed 32.
 */
#define QCOM_EUI48_PRIV_SHIFT_BITS	2U
#define QCOM_EUI48_PRIV_SHIFT_MASK	GENMASK(QCOM_EUI48_PRIV_SHIFT_BITS - 1, 0)

static int qcom_eui48_post_process(void *priv, const char *id, int index,
				   unsigned int offset, void *buf, size_t bytes)
{
	uintptr_t packed  = (uintptr_t)priv;
	u32 byte_shift    = packed & QCOM_EUI48_PRIV_SHIFT_MASK;
	u32 byte_mask     = packed >> QCOM_EUI48_PRIV_SHIFT_BITS;
	u32 nbits         = fls(byte_mask);
	u8 *out           = buf;
	u32 out_idx       = 0;
	u32 i;

	for (i = 0; i < nbits && out_idx < ETH_ALEN; i++) {
		if (byte_mask & BIT(i))
			out[out_idx++] = out[i + byte_shift];
	}
	memset(out + out_idx, 0, ETH_ALEN - out_idx);

	pr_debug("qcom-eui48: post_process exit: id=%s MAC=%pM\n", id, out);

	return 0;
}

static int qcom_eui48_validate_child(struct device *dev,
				     struct nvmem_device *nvmem,
				     struct device_node *child)
{
	u32 reg[2];
	u32 byte_mask = 0;
	u32 byte_shift;
	u32 raw_len;
	u32 offset;
	int mask_ret;

	if (of_property_read_u32_array(child, "reg", reg, 2)) {
		dev_err(dev, "missing reg in %pOF\n", child);
		return -EINVAL;
	}

	byte_shift = reg[0] % QCOM_QFPROM_WORD_SIZE;
	offset     = reg[0] - byte_shift;

	mask_ret = of_property_read_u32(child, "qcom,byte-mask", &byte_mask);
	if (mask_ret) {
		if (mask_ret == -EINVAL)
			dev_err(dev, "%pOF: missing qcom,byte-mask property\n",
				child);
		else
			dev_err(dev, "%pOF: malformed qcom,byte-mask: %d\n",
				child, mask_ret);
		return -EINVAL;
	}
	if (byte_mask == 0) {
		dev_err(dev, "%pOF: byte-mask must not be zero\n", child);
		return -EINVAL;
	}
	if (of_property_present(child, "bits")) {
		dev_err(dev, "%pOF: bits and qcom,byte-mask are mutually exclusive\n", child);
		return -EINVAL;
	}

	if (hweight32(byte_mask) > ETH_ALEN) {
		dev_err(dev, "%pOF: byte-mask 0x%x has more than %d bits set\n",
			child, byte_mask, ETH_ALEN);
		return -EINVAL;
	}
	if ((u32)fls(byte_mask) > reg[1]) {
		dev_err(dev, "%pOF: byte-mask 0x%x references bytes beyond reg size %u\n",
			child, byte_mask, reg[1]);
		return -EINVAL;
	}
	if ((u32)fls(byte_mask) + QCOM_EUI48_PRIV_SHIFT_BITS > BITS_PER_LONG) {
		dev_err(dev, "%pOF: byte-mask 0x%x too large for pointer packing on %u-bit kernel\n",
			child, byte_mask, BITS_PER_LONG);
		return -EINVAL;
	}
	raw_len = ALIGN((u32)fls(byte_mask) + byte_shift, QCOM_QFPROM_WORD_SIZE);

	if (size_add(offset, raw_len) > nvmem_dev_size(nvmem)) {
		dev_err(dev, "%pOF: offset %u + raw_len %u exceeds device size %zu\n",
			child, offset, raw_len, nvmem_dev_size(nvmem));
		return -EINVAL;
	}

	return 0;
}

static void qcom_eui48_parse_child(struct device_node *child,
				   struct nvmem_cell_info *info)
{
	u32 reg[2];
	u32 byte_mask;
	u32 byte_shift;

	of_property_read_u32_array(child, "reg", reg, 2);
	of_property_read_u32(child, "qcom,byte-mask", &byte_mask);
	pr_info("qcom-eui48: %s: byte_mask=0x%08x\n", child->name, byte_mask);

	info->np   = of_node_get(child);
	info->name = child->name;

	byte_shift              = reg[0] % QCOM_QFPROM_WORD_SIZE;
	info->offset            = reg[0] - byte_shift;
	info->bytes             = ETH_ALEN;
	info->raw_len           = ALIGN((u32)fls(byte_mask) + byte_shift,
					QCOM_QFPROM_WORD_SIZE);
	info->read_post_process = qcom_eui48_post_process;
	info->priv              = (void *)((uintptr_t)byte_mask <<
				 QCOM_EUI48_PRIV_SHIFT_BITS | byte_shift);
}

static int qcom_eui48_add_cells(struct nvmem_layout *layout)
{
	struct nvmem_device *nvmem = layout->nvmem;
	struct device *dev = &layout->dev;
	struct device_node *layout_node;
	struct device_node *child;
	int ret = 0;

	layout_node = of_nvmem_layout_get_container(nvmem);
	if (!layout_node) {
		dev_err(dev, "add_cells: no nvmem-layout container node\n");
		return -ENOENT;
	}

	/* 1: validate all cells before registering any */
	for_each_child_of_node(layout_node, child) {
		ret = qcom_eui48_validate_child(dev, nvmem, child);
		if (ret) {
			of_node_put(child);
			goto out;
		}
	}

	/* 2: register cells */
	for_each_child_of_node(layout_node, child) {
		struct nvmem_cell_info info = {};

		qcom_eui48_parse_child(child, &info);
		ret = nvmem_add_one_cell(nvmem, &info);
		if (ret) {
			of_node_put(info.np);
			dev_err(dev, "failed to add cell %s: %d\n", info.name, ret);
			of_node_put(child);
			goto out;
		}

		dev_dbg(dev, "%pOF: added EUI-48 cell '%s' offset=%u bytes=%u raw_len=%zu\n",
			child, info.name, info.offset, info.bytes, info.raw_len);
	}

out:
	of_node_put(layout_node);
	return ret;
}

static int qcom_eui48_probe(struct nvmem_layout *layout)
{
	layout->add_cells = qcom_eui48_add_cells;

	return nvmem_layout_register(layout);
}

static void qcom_eui48_remove(struct nvmem_layout *layout)
{
	nvmem_layout_unregister(layout);
}

static const struct of_device_id qcom_eui48_of_match[] = {
	{ .compatible = "qcom,eui-48-addr" },
	{ }
};
MODULE_DEVICE_TABLE(of, qcom_eui48_of_match);

static struct nvmem_layout_driver qcom_eui48_layout = {
	.driver = {
		.name           = "qcom-eui48-addr-layout",
		.of_match_table = qcom_eui48_of_match,
	},
	.probe  = qcom_eui48_probe,
	.remove = qcom_eui48_remove,
};
module_nvmem_layout_driver(qcom_eui48_layout);

MODULE_DESCRIPTION("Qualcomm EUI-48 address nvmem layout driver");
MODULE_LICENSE("GPL");
