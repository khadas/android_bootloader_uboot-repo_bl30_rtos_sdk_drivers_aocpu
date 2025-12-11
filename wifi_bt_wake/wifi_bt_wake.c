/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <string.h>

#include "FreeRTOS.h"
#include "suspend.h"
#include "task.h"
#include "gpio.h"

#include "queue.h"    /* RTOS queue related API prototypes. */
#include "timers.h"   /* Software timer related API prototypes. */
#include "semphr.h"   /* Semaphore related API prototypes. */

#include "timer_source.h"
#include "mailbox-api.h"
#ifdef CONFIG_STICK_MEM
#include "stick_mem.h"
#endif
#include "wifi_bt_cfg.h"
#include "wifi_bt_wake.h"

#define ONE_TICK_MS (1000 / configTICK_RATE_HZ)
#define BT_DELAY_INTERVAL 40
#define BT_WAKEUP_SPECIAL_DELAY 1000
#define WIFI_DELAY_INTERVAL (ONE_TICK_MS * 2)

#define MBTAG "AOCPU"

#ifdef WIFI_WAKE_CFG

#ifndef WIFI_WAKE_HOST
#define WIFI_WAKE_HOST GPIOX_7
#endif

#ifndef WIFI_PWREN
#define WIFI_PWREN GPIOX_6
#endif

#endif

#ifdef BT_WAKE_CFG

#ifndef BT_WAKE_HOST
#define BT_WAKE_HOST GPIOX_18
#endif

#ifndef BT_EN
#define BT_EN GPIOX_17
#endif

/* amlbt waveform sample */
#define BIT_PERIOD_VAL   5  // ms
#define BIT_PERIOD       (BIT_PERIOD_VAL*1000)
#define BIT_QUANTITY     16

#define ERROR_RANGE	    300

typedef enum {
	STATE_IDLE = 0,
	STATE_RUN  = 1,
} SAMPLE_FSM;

typedef struct {
	SAMPLE_FSM state;
	uint32_t key_code;
	unsigned long long last_us;
	uint16_t offset;
	uint16_t value;
} rcu_sample_info;

static rcu_sample_info sample_info = {
	.state = STATE_IDLE,
	.key_code = 0,
	.last_us = 0,
	.offset = 0,
	.value = 0,
};

#if (DBG_IO == true)
/* bt wake spec */
typedef struct {
	uint32_t key_code;
	unsigned long long diff_time;
	uint16_t offset;
	uint16_t value;
} test_info;

static test_info test[BIT_QUANTITY*2] = {{0}};
static uint16_t test_cnt = 0;
#endif

/* bt wake spec */
typedef struct {
	uint32_t wake_reason;
	uint32_t key_code;
} rcu_wake_info;

static rcu_wake_info rcu_info[] = {
	{BT_WAKEUP,         0xFE00},
	{REMOTE_CUS_WAKEUP, 0xFF4A},
	{BT_WAKEUP,         0xFAAA},
};

#endif

typedef struct {
	unsigned int idx;
	char *dev_name;
} dev_info;

static const dev_info bt_info[] = {
	{BT_IDX_AML,      "aml_w1u"},
	{BT_IDX_AML,      "aml_w2_"},
	{BT_IDX_QCA6174,  "qca6174"},
	{BT_IDX_RTL,      "rtl"    },
};

static unsigned int bt_mod_idx = 0;

static void read_bt_mod_idx(void)
{
#ifdef CONFIG_STICK_MEM
	stick_mem_read(STICK_BT_MOD_IDX, &bt_mod_idx);
	INFO("read bt_mod_idx:%u", bt_mod_idx);
#endif
}

unsigned int get_bt_mod_idx(void)
{
	return bt_mod_idx;
}

static void set_bt_mod_idx(unsigned int idx)
{
#ifndef CONFIG_STICK_MEM
	(void)idx;
#else
	INFO("set bt_mod_idx:%u", idx);
	stick_mem_write(STICK_BT_MOD_IDX, idx);
#endif
}

static void mbox_bt_name(void *msg)
{
	unsigned int i;

	INFO("[%s]:from ARM REE:%s", MBTAG, (char *)msg);

	for (i = 0; i < sizeof(bt_info)/sizeof(dev_info); i++) {
		if (memcmp(msg, bt_info[i].dev_name, strlen(bt_info[i].dev_name)) == 0) {
			bt_mod_idx = bt_info[i].idx;
			break;
		}
	}

	set_bt_mod_idx(bt_mod_idx);
}

void register_bt_rpc_callback(void)
{
	xInstallRemoteMessageCallbackFeedBack(REE2AO_CHANNEL,
					      MBX_CMD_SET_MID,
					      (void *)mbox_bt_name,
					      0);
}

#if defined(BT_WAKE_CFG)
/* In case of wifi/bt wake host gpio is pulled down already;
 * irq won't be triggered, wakeup directly.
 * Currently not used by wifi on trunk.
 */
static void wakeup_special_handle(uint16_t gpio_en, uint16_t gpio_wake, uint32_t key_val)
{
	if (xGpioGetValue(gpio_en)) {  //enabled
		if (!xGpioGetValue(gpio_wake)) {
			INFO("already low, wakeup:%u", key_val);
			STR_Wakeup_src_Queue_Send(&key_val);
		}
	}
}
#endif

#if defined(WIFI_WAKE_CFG) || defined(BT_WAKE_CFG)
static void wakeup_task_init(TaskFunction_t task_callback, const char * const name,
	TaskHandle_t * const task, void * const pvParameters)
{
	int32_t ret;

	ret = xTaskCreate(task_callback, name, configMINIMAL_STACK_SIZE, pvParameters, 3, task);
	if (ret != pdPASS)
		INFO("%s:create failed", name);
	else
		DBG("%s:create success", name);
}

static void wakeup_task_deinit(TaskHandle_t task, uint16_t gpio)
{
	if (task != NULL) {
		DBG("free irq gpio:%u", gpio);
		vFreeGpioIRQ(gpio);
		vTaskDelete(task);
		task = NULL;
	}
}
#endif

#ifdef WIFI_WAKE_CFG
static TaskHandle_t wifi_task;
static uint8_t wifi_wakeup_flag;

enum {
	WIFI_WAKEUP_DETECTED = 0x1,
	WIFI_WAKEUP_REPORTED = 0x2,
};

static void vWIFIWakeup(void)
{
	uint32_t key_val = WIFI_WAKEUP;

	vDisableGpioIRQ(WIFI_WAKE_HOST);
	if (wifi_wakeup_flag & WIFI_WAKEUP_REPORTED)
		return;
	if (wifi_wakeup_flag & WIFI_WAKEUP_DETECTED)
		goto report;
	if (!xGpioGetValue(WIFI_PWREN)) {
		INFO("wifi power off");
		return;
	}
	INFO("wifi wakeup detected from ISR");
	wifi_wakeup_flag |= WIFI_WAKEUP_DETECTED;
report:
	if (!get_suspend_flag())
		return;
	INFO("wifi wakeup reported from ISR");
	wifi_wakeup_flag |= WIFI_WAKEUP_REPORTED;
	STR_Wakeup_src_Queue_Send_FromISR(&key_val);
};

static void wifi_wakeup_task(void *args)
{
	uint32_t key_val = WIFI_WAKEUP, delay_us = 10;
	int32_t n;

	UNUSED(args);

	while (1) {
		if (wifi_wakeup_flag & WIFI_WAKEUP_REPORTED)
			goto suspend;
		if (wifi_wakeup_flag & WIFI_WAKEUP_DETECTED)
			goto report;
		if (!xGpioGetValue(WIFI_PWREN)) {
			INFO("wifi power off");
			goto suspend;
		}
		n = ONE_TICK_MS * 1000 / delay_us / 2;
		while (n > 0) {
			if (!xGpioGetValue(WIFI_WAKE_HOST))
				goto wakeup;
			n--;
			udelay(delay_us);
		}
		vTaskDelay(pdMS_TO_TICKS(WIFI_DELAY_INTERVAL));
		if (!xGpioGetValue(WIFI_WAKE_HOST))
			goto wakeup;
		else
			continue;
wakeup:
		if (wifi_wakeup_flag & WIFI_WAKEUP_DETECTED)
			goto report;
		INFO("wifi wakeup detected");
		wifi_wakeup_flag |= WIFI_WAKEUP_DETECTED;
report:
		if (wifi_wakeup_flag & WIFI_WAKEUP_REPORTED)
			goto suspend;
		if (!get_suspend_flag()) {
			//Give the system a chance to set the flag.
			vTaskDelay(pdMS_TO_TICKS(WIFI_DELAY_INTERVAL));
			continue;
		}
		INFO("wifi wakeup reported");
		wifi_wakeup_flag |= WIFI_WAKEUP_REPORTED;
		STR_Wakeup_src_Queue_Send(&key_val);

suspend:
		vTaskSuspend(wifi_task);
	}
}
#endif

#ifdef BT_WAKE_CFG
static TaskHandle_t bt_task;
static TaskHandle_t bt_special_handle;

static void vBTWakeup(void)
{
	vDisableGpioIRQ(BT_WAKE_HOST);
	xTaskResumeFromISR(bt_task);
}

/* For some modules, bt_wake_host level has been low since entering suspend */
static void bt_special_task(void *args)
{
	unsigned int *p_flag = (unsigned int *)args;

	vTaskDelay(pdMS_TO_TICKS(BT_WAKEUP_SPECIAL_DELAY));
	INFO("spec handle flag:%u", *p_flag);
	if (!(*p_flag))
		wakeup_special_handle(BT_EN, BT_WAKE_HOST, BT_WAKEUP);
	else
		INFO("found trigger falling");
	vTaskSuspend(bt_special_handle);
}

static void bt_wakeup_task(void *args)
{
	uint32_t key_val, flag = 0;

	UNUSED(args);

	wakeup_task_init(bt_special_task, "bt_wakeup_special", &bt_special_handle,
		(void *)(&flag));

	while (1) {
		vTaskSuspend(bt_task);
		flag = 0;

		vTaskDelay(pdMS_TO_TICKS(BT_DELAY_INTERVAL));  // waiting fall to low level
		while (flag < 20) {
			if (!xGpioGetValue(BT_WAKE_HOST)) {  // detected as low level
				flag++;
			} else {
				break;
			}
			vTaskDelay(pdMS_TO_TICKS(BT_DELAY_INTERVAL));
		}

/* power key: 200ms low level; judgment range <=240ms; netflix key: 400ms~500ms low level;
 * judgment range 240~560ms; correcting clock inaccuracies 2 ticks≈40ms
 */
		if ((flag > 0) && (flag <= 7)) {
			INFO("power key:%u ms", (flag*BT_DELAY_INTERVAL));
			key_val = BT_WAKEUP;
			STR_Wakeup_src_Queue_Send(&key_val);
		} else if ((flag > 7) && (flag <= 14)) {
			INFO("netflix key:%u ms", (flag*BT_DELAY_INTERVAL));
			key_val = REMOTE_CUS_WAKEUP;
			STR_Wakeup_src_Queue_Send(&key_val);
		} else if (flag > 14) {
			INFO("any key:%u ms", (flag*BT_DELAY_INTERVAL));
			key_val = BT_WAKEUP;
			STR_Wakeup_src_Queue_Send(&key_val);
		} else {
			INFO("unknown key:%u ms, redetect", (flag*BT_DELAY_INTERVAL));
			vEnableGpioIRQ(BT_WAKE_HOST);
		}
	}
}

static void vBTWakeup_aml(void)
{
	unsigned long long current_us, offset;
	uint16_t value;

	current_us = timere_read_us();

	if (!xGpioGetValue(BT_WAKE_HOST)) {
		value = 0;
	} else {
		value = 1;
	}

	if (sample_info.state == STATE_IDLE) {
		if (value == 0) {  // keycode msb bit low level
			sample_info.key_code = 0;
			sample_info.last_us = 0;
			sample_info.offset = 0;
			sample_info.value = 0;
			sample_info.state = STATE_RUN;
			xTaskResumeFromISR(bt_task);
		} else {
			INFO("mismatch start bit");
		}
	} else {
		offset = (current_us - sample_info.last_us)/(BIT_PERIOD - ERROR_RANGE);

#if (DBG_IO == true)
		if (offset == 0) {
			if (test_cnt < (sizeof(test)/sizeof(test_info))) {
				test[test_cnt].key_code = sample_info.key_code;
				test[test_cnt].diff_time = current_us - sample_info.last_us;
				test[test_cnt].offset = 0xff;
				test[test_cnt].value = 0xff;
				test_cnt++;
			}
		}
#endif
		while (offset--) {
			if (sample_info.offset >= BIT_QUANTITY)
				return;

			sample_info.key_code |= (sample_info.value << sample_info.offset);
			sample_info.offset++;

#if (DBG_IO == true)
			if (test_cnt < (sizeof(test)/sizeof(test_info))) {
				test[test_cnt].key_code = sample_info.key_code;
				test[test_cnt].diff_time = current_us - sample_info.last_us;
				test[test_cnt].offset = sample_info.offset;
				test[test_cnt].value = sample_info.value;
				test_cnt++;
			}
#endif
		}
	}

	sample_info.last_us = current_us;
	sample_info.value = value;
}

static void bt_wakeup_task_aml(void *args)
{
	uint32_t i;

	UNUSED(args);
	sample_info.state = STATE_IDLE;

	while (1) {
		vTaskSuspend(bt_task);
		INFO("bt_wakeup_task wakeup");
		if (sample_info.state == STATE_IDLE) {
			INFO("abnormal sample state");
			continue;
		}

		/* wait exceed (BIT_PERIOD_VAL*BIT_PERIOD) ms */
		vTaskDelay(pdMS_TO_TICKS((BIT_PERIOD_VAL*BIT_QUANTITY) + 20));
		vDisableGpioIRQ(BT_WAKE_HOST);

#if (DBG_IO == true)
		DBG("test_cnt:%d,remain bit:%d", test_cnt, (BIT_QUANTITY - sample_info.offset));
		for (i = 0; i < test_cnt; i++) {
			DBG("key_code:0x%08X", test[i].key_code);
			DBG("diff_time:%u", (uint32_t)test[i].diff_time);
			DBG("offset:%d,value:%d", test[i].offset, test[i].value);
		}
		memset(test, 0, sizeof(test));
		test_cnt = 0;
#endif

		while (sample_info.offset < BIT_QUANTITY) {
			sample_info.key_code |= (sample_info.value << sample_info.offset);
			DBG("remain offset:%d,value:%d", sample_info.offset, sample_info.value);
			DBG("remain key_code:0x%08X", sample_info.key_code);
			sample_info.offset++;
		}

		INFO("key_code:0x%08X,offset:%d", sample_info.key_code, sample_info.offset);

		for (i = 0; i < sizeof(rcu_info)/sizeof(rcu_wake_info); i++) {
			if (rcu_info[i].key_code == sample_info.key_code) {
				INFO("wake_reason:%d", rcu_info[i].wake_reason);
				STR_Wakeup_src_Queue_Send(&(rcu_info[i].wake_reason));
				break;
			}

			DBG("key_code:0x%08X,i:%d", sample_info.key_code, i);
		}

		if (i >= sizeof(rcu_info)/sizeof(rcu_wake_info)) {
			INFO("mismatch key_code:0x%08X,retry", sample_info.key_code);
			sample_info.state = STATE_IDLE;
			vEnableGpioIRQ(BT_WAKE_HOST);
		}
	}
}
#endif

void wifi_bt_wakeup_init(void)
{
#if defined(WIFI_WAKE_CFG) || defined(BT_WAKE_CFG)
	read_bt_mod_idx();
#endif

#ifdef WIFI_WAKE_CFG
	wifi_wakeup_flag = 0;
	wakeup_task_init(wifi_wakeup_task, "wifi_wakeup", &wifi_task, NULL);
	xPinmuxSet(WIFI_WAKE_HOST, PIN_FUNC0);
	xGpioSetDir(WIFI_WAKE_HOST, GPIO_DIR_IN);
	xPinconfSet(WIFI_WAKE_HOST, PINF_CONFIG_BIAS_PULL_UP);
	xRequestGpioIRQ(WIFI_WAKE_HOST, vWIFIWakeup, IRQF_TRIGGER_FALLING);
#endif

#ifdef BT_WAKE_CFG
	if (get_bt_mod_idx() != BT_IDX_AML) {
		wakeup_task_init(bt_wakeup_task, "bt_wakeup", &bt_task, NULL);
		xPinmuxSet(BT_WAKE_HOST, PIN_FUNC0);
		xGpioSetDir(BT_WAKE_HOST, GPIO_DIR_IN);
		xPinconfSet(BT_WAKE_HOST, PINF_CONFIG_BIAS_PULL_UP);
		xRequestGpioIRQ(BT_WAKE_HOST, vBTWakeup, IRQF_TRIGGER_FALLING);
	} else {
		wakeup_task_init(bt_wakeup_task_aml, "bt_wakeup", &bt_task, NULL);
		xPinmuxSet(BT_WAKE_HOST, PIN_FUNC0);
		xGpioSetDir(BT_WAKE_HOST, GPIO_DIR_IN);
		xPinconfSet(BT_WAKE_HOST, PINF_CONFIG_BIAS_PULL_UP);
		xRequestGpioIRQ(BT_WAKE_HOST, vBTWakeup_aml, IRQF_TRIGGER_BOTH);
	}
#endif
}

void wifi_bt_wakeup_deinit(void)
{
#ifdef WIFI_WAKE_CFG
	wakeup_task_deinit(wifi_task, WIFI_WAKE_HOST);
#endif

#ifdef BT_WAKE_CFG
	if (get_bt_mod_idx() != BT_IDX_AML) {
		vTaskDelete(bt_special_handle);
	}
	wakeup_task_deinit(bt_task, BT_WAKE_HOST);
#endif
}

