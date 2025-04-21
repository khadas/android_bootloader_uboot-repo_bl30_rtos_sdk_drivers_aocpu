/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include "FreeRTOS.h"
#include "suspend.h"
#include "interrupt.h"
#include "mailbox-api.h"
#include "irq.h"
#include "eth.h"
#include "common.h"
#ifdef CONFIG_N200_REVA
#include "interrupt_control_pic.h"
#endif

#define DRV_NAME_PREFIX			"ETH: "

#define ETH_WAKEUP_IRQ_NUM		IRQ_ETH_PMT_NUM

#define ETH_CTRL_FLAG_PHY_TYPE		BIT(0)		/* 0:External  1:Internal */
#define ETH_CTRL_FLAG_NO_WOL		BIT(1)		/* 0:Enable  1:Disable */

static bool ignoreOnceIrq;
static uint32_t ctrlFlag;

static void prvETHIrqHandler(void)
{
	uint32_t buf[4] = { 0 };

#if defined(ETH_T5_APPLY_WORKAROUND)
	if (ignoreOnceIrq) {
		ignoreOnceIrq = false;
		return;
	}
#endif
	buf[0] = ETH_PMT_WAKEUP;
	STR_Wakeup_src_Queue_Send_FromISR(buf);
	DisableIrq(ETH_WAKEUP_IRQ_NUM);
}

#if defined(ETH_WAKEUP_GPIO_NUM)
static void prvETHGpioHandler(void)
{
	uint32_t buf[4] = { 0 };

	buf[0] = ETH_PHY_GPIO;
	STR_Wakeup_src_Queue_Send_FromISR(buf);
}
#endif

void vETHInit(void)
{
	if (ctrlFlag & ETH_CTRL_FLAG_PHY_TYPE) {
		/* Internal Phy */
		if (!(ctrlFlag & ETH_CTRL_FLAG_NO_WOL)) {
			/* Enable WOL */
			RegisterIrq(ETH_WAKEUP_IRQ_NUM, 2, prvETHIrqHandler);
#if defined(ETH_T5_APPLY_WORKAROUND) && defined(CONFIG_N200_REVA)
			pic_complete_interrupt(ETH_WAKEUP_IRQ_NUM);
#endif
			printf(DRV_NAME_PREFIX "I-WOL EN\n");
		}
	} else {
		/* External Phy */
		if (!(ctrlFlag & ETH_CTRL_FLAG_NO_WOL)) {
#if defined(ETH_WAKEUP_GPIO_NUM)
			/* Enable WOL */
			xPinmuxSet(ETH_WAKEUP_GPIO_NUM, PIN_FUNC0);
			xGpioSetDir(ETH_WAKEUP_GPIO_NUM, GPIO_DIR_IN);
			xPinconfSet(ETH_WAKEUP_GPIO_NUM, ETH_WAKEUP_EDGE == IRQF_TRIGGER_FALLING ?
							 PINF_CONFIG_BIAS_PULL_UP :
							 PINF_CONFIG_BIAS_PULL_DOWN);
			xRequestGpioIRQ(ETH_WAKEUP_GPIO_NUM, prvETHGpioHandler, ETH_WAKEUP_EDGE);
			printf(DRV_NAME_PREFIX "E-WOL EN\n");
#endif
		} else {
#if defined(ETH_RESET_GPIO_NUM)
			/* Control reset to put phy into low power mode */
			xPinmuxSet(ETH_RESET_GPIO_NUM, PIN_FUNC0);
			xGpioSetDir(ETH_RESET_GPIO_NUM, GPIO_DIR_OUT);
			xGpioSetValue(ETH_RESET_GPIO_NUM, ETH_RESET_ACTIVE_LEVEL);
			printf(DRV_NAME_PREFIX "E-RST SET\n");
#endif
		}
	}
}

void vETHDeint(void)
{
	if (ctrlFlag & ETH_CTRL_FLAG_PHY_TYPE) {
		/* Internal Phy */
		if (!(ctrlFlag & ETH_CTRL_FLAG_NO_WOL)) {
			/* Disable WOL */
#if defined(ETH_T5_APPLY_WORKAROUND)
			ignoreOnceIrq = true;
#endif
			DisableIrq(ETH_WAKEUP_IRQ_NUM);
			UnRegisterIrq(ETH_WAKEUP_IRQ_NUM);
			printf(DRV_NAME_PREFIX "I-WOL DIS\n");
		}
	} else {
		/* External Phy */
		if (!(ctrlFlag & ETH_CTRL_FLAG_NO_WOL)) {
#if defined(ETH_WAKEUP_GPIO_NUM)
			/* Disable WOL */
			vFreeGpioIRQ(ETH_WAKEUP_GPIO_NUM);
			printf(DRV_NAME_PREFIX "E-WOL DIS\n");
#endif
		} else {
#if defined(ETH_RESET_GPIO_NUM)
			xGpioSetValue(ETH_RESET_GPIO_NUM, !ETH_RESET_ACTIVE_LEVEL);
			printf(DRV_NAME_PREFIX "E-RST CLR\n");
#endif
		}
	}
}

void vETHEnableIrq(void)
{
	/* Enable interrupt only when using internal phy WOL */
	if ((ctrlFlag & ETH_CTRL_FLAG_NO_WOL) || !(ctrlFlag & ETH_CTRL_FLAG_PHY_TYPE))
		return;

	EnableIrq(ETH_WAKEUP_IRQ_NUM);
}

bool xETHIsExternalPhy(void)
{
	return !(ctrlFlag & ETH_CTRL_FLAG_PHY_TYPE);
}

static void *prvETHSetWol(void *msg)
{
	uint32_t flag = *(uint32_t *)msg;

	/*
	 * 0x00000000: External Phy / Enable WOL
	 * 0x00000001: Internal Phy / Enable WOL
	 * 0x00000002: External Phy / Disable WOL
	 */
	ctrlFlag = flag;

	printf(DRV_NAME_PREFIX "FLAG (%08x)\n", ctrlFlag);

	return NULL;
}

void vETHMailboxCallback(void)
{
	xInstallRemoteMessageCallbackFeedBack(AOREE_CHANNEL, MBX_CMD_SET_ETHERNET_WOL,
					      prvETHSetWol, 1);
}
