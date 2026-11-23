.. SPDX-License-Identifier: GPL-2.0-only

Kernel driver qcom-bcl-hwmon
=============================

Supported chips:

  * Qualcomm SPMI PMIC Battery Current Limiting (BCL) peripheral

    Prefix: 'qcom-bcl-hwmon'

    Addresses scanned: none

    Datasheet: Not publicly available.

  Compatible strings:

    - qcom,pm7250b-bcl
    - qcom,pm7550ba-bcl
    - qcom,pm8350c-bcl
    - qcom,pm8550-bcl
    - qcom,pmh0101-bcl
    - qcom,pmih0108-bcl
    - qcom,smb2360-bcl
    - qcom,smb2370-bcl
    - qcom,pm7550-bcl (requires qcom,pm8550-bcl as a fallback compatible)

Author: Manaf Meethalavalappu Pallikunhi <manaf.pallikunhi@oss.qualcomm.com>

Description
-----------

This driver supports the Battery Current Limiting (BCL) peripheral found
on several Qualcomm SPMI PMICs. BCL monitors system/battery voltage and
battery current against three configurable threshold levels (LVL0, LVL1,
and LVL2/emergency) and raises an alarm interrupt when a threshold is
crossed.

Each alarm level has a dedicated IRQ. On an alarm interrupt, the driver
disables that level's IRQ, notifies hwmon of the change, and schedules a
delayed work item to poll the alarm status; the IRQ is re-enabled once
polling observes that the alarm condition has cleared. Not all PMIC
variants support both voltage and current monitoring, or both input and
threshold reporting on a given channel -- availability is determined by
devicetree-described hardware features.

Sysfs entries
--------------

The presence of individual sysfs attributes depends on the features
supported by the underlying PMIC hardware variant.

======================= =======================================
in0_input               Measured voltage (mV)
in0_min                 LVL0 (undervoltage) threshold, RW
in0_min_alarm           LVL0 undervoltage alarm
in0_lcrit               LVL1 (undervoltage) threshold, RW
in0_lcrit_alarm         LVL1 undervoltage alarm
in0_lemergency          LVL2 (undervoltage) threshold, RW
in0_lemergency_alarm    LVL2 undervoltage alarm
curr1_input             Measured current (mA)
curr1_max               LVL0 (overcurrent) threshold, RW
curr1_max_alarm         LVL0 overcurrent alarm
curr1_crit              LVL1 (overcurrent) threshold, RW
curr1_crit_alarm        LVL1 overcurrent alarm
curr1_emergency_alarm   LVL2 (overcurrent) alarm
======================= =======================================
