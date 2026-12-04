/* SPDX-License-Identifier: GPL-2.0-only OR BSD-2-Clause */
/* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries. */

#ifndef __QCOM_PM8008_REGULATOR_H
#define __QCOM_PM8008_REGULATOR_H

/*
 * These constants may be used to specify modes for PM8010 regulator device
 * tree properties.
 *
 * PM8010_REGULATOR_MODE_LPM: Low power mode in which a small load current
 *				is allowed.
 * PM8010_REGULATOR_MODE_NPM: Normal power mode in which the full rated
 *				current of the LDO is allowed.
 */
#define PM8010_REGULATOR_MODE_LPM		0
#define PM8010_REGULATOR_MODE_NPM		1

#endif
