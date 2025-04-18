/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef __ETH_H__
#define __ETH_H__

#include <stdint.h>
#include <stdbool.h>

#if defined(CONFIG_ETHERNET_CFG)
#include <eth_cfg.h>
#endif /* CONFIG_ETHERNET_CFG */

#ifdef __cplusplus
extern "C" {
#endif

extern void vETHInit(void);
extern void vETHDeint(void);
extern void vETHEnableIrq(void);
extern bool xETHIsExternalPhy(void);
extern void vETHMailboxCallback(void);

#if defined(CONFIG_SOC_T5) || defined(CONFIG_SOC_T5D) || \
	defined(CONFIG_SOC_T5W) || defined(CONFIG_SOC_TXHD2)
#define ETH_T5_APPLY_WORKAROUND
#endif /* SOC_T5 / SOC_T5D / SOC_T5W / SOC_TXHD2 */

#ifdef __cplusplus
}
#endif
#endif /* __ETH_H__ */
