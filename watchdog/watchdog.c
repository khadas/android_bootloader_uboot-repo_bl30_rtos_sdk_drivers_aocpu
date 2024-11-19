/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <unistd.h>
#include <FreeRTOS.h>
#include <timers.h>
#include <common.h>
#include "watchdog-data.h"

#define DRV_NAME_PREFIX			"WDT: "

#define CONFIG_WATCHDOG_TIMEOUT		20				/* Second */
#define CONFIG_WATCHDOG_PING		(CONFIG_WATCHDOG_TIMEOUT / 2)	/* Half */

#if !defined(BIT_WATCHDOG_RESET_EN)
#define BIT_WATCHDOG_RESET_EN		BIT(22)
#endif

static uint32_t prvRegBackup[3];
static TimerHandle_t prvFeedTimer;

static void prvWatchdogPing(void)
{
	REG32(REG_WATCHDOG_CLR) = 0;
#if defined(DEBUG)
	printf(DRV_NAME_PREFIX "PING\n");
#endif
}

static void prvWatchdogInit(uint32_t msec)
{
	/* Backup register  */
	prvRegBackup[0] = REG32(REG_WATCHDOG_CTRL);
	prvRegBackup[1] = REG32(REG_WATCHDOG_CNT);
#if defined(REG_WATCHDOG_DLY_CNT)
	prvRegBackup[2] = REG32(REG_WATCHDOG_DLY_CNT);
#endif

	/*
	 * Clock SRC: 24MHz
	 * Clock DIV: 24000 for 1ms
	 */
	REG32(REG_WATCHDOG_CTRL) = BIT(24) | BIT(25) |
				   BIT_WATCHDOG_RESET_EN |
				   (24000 - 1);

	/* Set timeout */
	REG32(REG_WATCHDOG_CNT) = msec;

#if defined(REG_WATCHDOG_DLY_CNT)
	/* Delay 10ms (reset acpu) */
	REG32(REG_WATCHDOG_DLY_CNT) = 240000 - 1;
#endif

	/* Enable */
	REG32(REG_WATCHDOG_CTRL) |= BIT(18);

	prvWatchdogPing();
}

static void prvWatchdogDeinit(void)
{
	prvWatchdogPing();

	/* Disable */
	REG32(REG_WATCHDOG_CTRL) &= ~BIT(18);
	printf(DRV_NAME_PREFIX "DIS\n");

	REG32(REG_WATCHDOG_CTRL) = prvRegBackup[0];
	REG32(REG_WATCHDOG_CNT) = prvRegBackup[1];
#if defined(REG_WATCHDOG_DLY_CNT)
	REG32(REG_WATCHDOG_DLY_CNT) = prvRegBackup[2];
#endif
}

static void prvWatchdogFeed(TimerHandle_t xTimer)
{
	(void)xTimer;
	prvWatchdogPing();
}

void vWatchdogEnable(void)
{
	if (!prvFeedTimer) {
		prvFeedTimer = xTimerCreate((const char *)"WatchdogTimer",
					    pdMS_TO_TICKS(CONFIG_WATCHDOG_PING * 1000),
					    pdTRUE, NULL,
					    (TimerCallbackFunction_t) prvWatchdogFeed);
		if (!prvFeedTimer) {
			printf(DRV_NAME_PREFIX "TIM FAIL\n");
			return;
		}
	}

	if (xTimerStart(prvFeedTimer, pdMS_TO_TICKS(100)) != pdPASS)
		printf(DRV_NAME_PREFIX "TIM EN FAIL\n");

	prvWatchdogInit(CONFIG_WATCHDOG_TIMEOUT * 1000);

	printf(DRV_NAME_PREFIX "EN %d/%d\n", CONFIG_WATCHDOG_TIMEOUT, CONFIG_WATCHDOG_PING);
}

void vWatchdogDisable(void)
{
	prvWatchdogDeinit();

	if (prvFeedTimer) {
		if (xTimerStop(prvFeedTimer, pdMS_TO_TICKS(100)) != pdPASS)
			printf(DRV_NAME_PREFIX "TIM DIS FAIL\n");
		if (xTimerDelete(prvFeedTimer, pdMS_TO_TICKS(100)) != pdPASS)
			printf(DRV_NAME_PREFIX "TIM DEL FAIL\n");
	}
	prvFeedTimer = NULL;
}
