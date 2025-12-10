/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>
#include <FreeRTOS.h>
#include <task.h>
#include <common.h>
#include <n200_func.h>
#include <timer_source.h>
#include <interrupt.h>
#include <irq.h>
#include <semphr.h>
#include <eth-data.h>
#include "mac.h"
#include "mac_eqos.h"
#include "phy.h"

#define DRV_NAME_PREFIX			"EMAC: "

#define MAC_EQOS_REG_BASE		ETH_REG_BASE

#ifdef IRQ_ETH_MAC
#define IRQ_ETH_MAC_NUM			IRQ_ETH_MAC
#endif

#define MAC_DMA_BUFFER(NAME, SIZE) uint8_t __section(".dma_buffer") NAME[SIZE]
#define MAC_DESC(NAME) struct eqos_desc __section(".dma_buffer") NAME

static volatile struct eqos_mac_regs *
mac_regs = (struct eqos_mac_regs *)(MAC_EQOS_REG_BASE);
static volatile struct eqos_mtl_regs *
mtl_regs = (struct eqos_mtl_regs *)(MAC_EQOS_REG_BASE + EQOS_MTL_REGS_BASE);
static volatile struct eqos_dma_regs *
dma_regs = (struct eqos_dma_regs *)(MAC_EQOS_REG_BASE + EQOS_DMA_REGS_BASE);

static volatile MAC_DMA_BUFFER(tx_dma_buf, EQOS_MAX_PACKET_SIZE);
static volatile MAC_DMA_BUFFER(rx_dma_buf, EQOS_MAX_PACKET_SIZE);
static volatile MAC_DESC(tx_desc);
static volatile MAC_DESC(rx_desc);

/* Count Tx/Rx */
#if defined(DEBUG)
static uint32_t debug_tx_count;
static uint32_t debug_rx_count;
static uint32_t debug_tx_count_last;
static uint32_t debug_rx_count_last;
static TaskHandle_t debugTask;
#endif

/* Only enabled if interrupt number is defined */
#if defined(IRQ_ETH_MAC_NUM)
static SemaphoreHandle_t rxSemaphore;
static SemaphoreHandle_t txSemaphore;

static void prvMacIrqHandler(void)
{
	BaseType_t txReschedule = pdFALSE;
	BaseType_t rxReschedule = pdFALSE;

	if (dma_regs->ch0_status & EQOS_DMA_CH0_INTERRUPT_TI)
		xSemaphoreGiveFromISR(txSemaphore, &txReschedule);

	if (dma_regs->ch0_status & EQOS_DMA_CH0_INTERRUPT_RI)
		xSemaphoreGiveFromISR(rxSemaphore, &rxReschedule);

	/* Clear TI/RI */
	dma_regs->ch0_status |= EQOS_DMA_CH0_INTERRUPT_NI;

	portYIELD_FROM_ISR(txReschedule || rxReschedule);
}
#endif

#if defined(DEBUG)
static void prvMacDebugTask(void *pvParameters)
{
	(void)pvParameters;

	while (1) {
		vTaskDelay(pdMS_TO_TICKS(1000));
		printf("Tx:%u Rx:%u [Tx %uf/S Rx %uf/S]\n", debug_tx_count, debug_rx_count,
		       debug_tx_count - debug_tx_count_last, debug_rx_count - debug_rx_count_last);
		debug_tx_count_last = debug_tx_count;
		debug_rx_count_last = debug_rx_count;
	}

	vTaskDelete(NULL);
}
#endif

void vMacGetHwAddr(uint8_t *hwaddr)
{
	uint32_t mac_addr_hi = mac_regs->address0_high;
	uint32_t mac_addr_lo = mac_regs->address0_low;

	memcpy(hwaddr, &mac_addr_lo, 4);
	memcpy(hwaddr + 4, &mac_addr_hi, 2);
}

void vMacInit(void)
{
	uint16_t i;
	uint32_t mac_addr_hi;
	uint32_t mac_addr_lo;
	char exist_irq = 'N';

	(void)mtl_regs;

	/* Backup MAC address */
	mac_addr_hi = mac_regs->address0_high;
	mac_addr_lo = mac_regs->address0_low;

	/*
	 * Software Reset:
	 * When this bit is set, the MAC and the DMA controller reset the
	 * logic and all internal registers of the DMA, MTL, and MAC
	 */
	dma_regs->mode |= EQOS_DMA_MODE_SWR;
	for (i = 1000; i && (dma_regs->mode & EQOS_DMA_MODE_SWR); i--)
		udelay(1);
	if (i == 0)
		printf(DRV_NAME_PREFIX "RST TO\n");

	mac_regs->configuration = EQOS_MAC_CONFIGURATION_CST |
				  EQOS_MAC_CONFIGURATION_ACS |
				  EQOS_MAC_CONFIGURATION_PS |
				  EQOS_MAC_CONFIGURATION_FES |
				  EQOS_MAC_CONFIGURATION_DM;

	/* Restore MAC address */
	mac_regs->address0_high = mac_addr_hi;
	mac_regs->address0_low = mac_addr_lo;

	/* DMA performance configuration */
	dma_regs->sysbus_mode = (2 << EQOS_DMA_SYSBUS_MODE_RD_OSR_LMT_SHIFT) |
				EQOS_DMA_SYSBUS_MODE_EAME | EQOS_DMA_SYSBUS_MODE_BLEN16 |
				EQOS_DMA_SYSBUS_MODE_BLEN8 | EQOS_DMA_SYSBUS_MODE_BLEN4;

	/* Set up descriptors */
	rx_desc.des0 = (uint32_t)rx_dma_buf;
	rx_desc.des3 = EQOS_RDES3_OWN | EQOS_RDES3_BUF1V;

#if defined(IRQ_ETH_MAC_NUM)
	rx_desc.des3 |= EQOS_RDES3_IOC;

	rxSemaphore = xSemaphoreCreateBinary();
	configASSERT(rxSemaphore != NULL);
	txSemaphore = xSemaphoreCreateBinary();
	configASSERT(txSemaphore != NULL);
	xSemaphoreGive(txSemaphore);

	/* Mask all MMC interrupts */
	mac_regs->mmc_rx_interrupt_mask = 0xffffffff;
	mac_regs->mmc_tx_interrupt_mask = 0xffffffff;
	mac_regs->mmc_ipc_rx_interrupt_mask = 0xffffffff;

	/* Enable MAC IRQ */
	RegisterIrq(IRQ_ETH_MAC_NUM, 2, prvMacIrqHandler);
	EnableIrq(IRQ_ETH_MAC_NUM);
	/* Change to level trigger to ensure interrupts can be handled correctly */
	eclic_set_level_trig(GetIrqInner(IRQ_ETH_MAC_NUM));
	/* Enable DMA CH0 interrupt */
	dma_regs->ch0_interrupt_enable |= EQOS_DMA_CH0_INTERRUPT_NI |
					  EQOS_DMA_CH0_INTERRUPT_TI |
					  EQOS_DMA_CH0_INTERRUPT_RI;
	exist_irq = 'Y';
#endif

	/* Configure channel 0 */
	dma_regs->ch0_txdesc_list_haddress = 0;
	dma_regs->ch0_txdesc_list_address = (uint32_t)&tx_desc;
	dma_regs->ch0_txdesc_ring_length = 0; /* One desc */
	dma_regs->ch0_rxdesc_list_haddress = 0;
	dma_regs->ch0_rxdesc_list_address = (uint32_t)&rx_desc;
	dma_regs->ch0_rxdesc_ring_length = 0; /* One desc */

	/* Transmitter/Receiver Start */
	dma_regs->ch0_tx_control = (16 << EQOS_DMA_CH0_TX_CONTROL_TXPBL_SHIFT) |
				   EQOS_DMA_CH0_TX_CONTROL_OSP |
				   EQOS_DMA_CH0_TX_CONTROL_ST;
	dma_regs->ch0_rx_control = (16 << EQOS_DMA_CH0_RX_CONTROL_RXPBL_SHIFT) |
				   (EQOS_MAX_PACKET_SIZE << EQOS_DMA_CH0_RX_CONTROL_RBSZ_SHIFT) |
				   EQOS_DMA_CH0_RX_CONTROL_SR;

	dma_regs->ch0_rxdesc_tail_pointer = (uint32_t)&rx_desc;

	/* Transmitter/Receiver Enable */
	mac_regs->configuration |= EQOS_MAC_CONFIGURATION_TE |
				   EQOS_MAC_CONFIGURATION_RE;

#if defined(DEBUG)
	debug_tx_count = 0;
	debug_rx_count = 0;
	debug_tx_count_last = 0;
	debug_rx_count_last = 0;
	xTaskCreate(prvMacDebugTask, "MacDebugTask", configMINIMAL_STACK_SIZE,
		    NULL, tskIDLE_PRIORITY + 3, &debugTask);
#endif

	printf(DRV_NAME_PREFIX "UP (IRQ:%c)\n", exist_irq);

	/* DMA CH0 bus check */
	if (dma_regs->ch0_status & (BIT(21) | BIT(20) | BIT(19) | BIT(18) | BIT(17) | BIT(16)))
		printf(DRV_NAME_PREFIX "DMA BUS ERROR (0x%08x)\n", dma_regs->ch0_status);
}

int xMacFreePkt(uint8_t *packet)
{
	if (packet != (uint8_t *)rx_dma_buf) {
		printf(DRV_NAME_PREFIX "PKT FAIL\n");
		return -pdFREERTOS_ERRNO_EINVAL;
	}

	rx_desc.des0 = (uint32_t)packet;
	rx_desc.des1 = 0;
	rx_desc.des2 = 0;
	rx_desc.des3 = EQOS_RDES3_OWN | EQOS_RDES3_BUF1V;
#if defined(IRQ_ETH_MAC_NUM)
	rx_desc.des3 |= EQOS_RDES3_IOC;
#endif

	dma_regs->ch0_rxdesc_tail_pointer = (uint32_t)&rx_desc;

	return 0;
}

int xMacRecv(uint8_t **packetp)
{
	int length;

#if defined(IRQ_ETH_MAC_NUM)
	if (xSemaphoreTake(rxSemaphore, pdMS_TO_TICKS(40)) != pdTRUE) {
		if (dma_regs->ch0_status & EQOS_DMA_CH0_INTERRUPT_RI) {
			printf(DRV_NAME_PREFIX "R-IRQ MIS\n");
			dma_regs->ch0_status |= EQOS_DMA_CH0_INTERRUPT_RI;
		} else {
			return -pdFREERTOS_ERRNO_EAGAIN;
		}
	}
#else
	uint16_t i;

	for (i = 40000; i && (rx_desc.des3 & EQOS_RDES3_OWN); i--)
		udelay(1);
	if (i == 0)
		return -pdFREERTOS_ERRNO_EAGAIN;
#endif

	*packetp = (uint8_t *)rx_dma_buf;
	length = rx_desc.des3 & 0x7fff;

	/* Invalid frame */
	if (length == 0) {
		xMacFreePkt((uint8_t *)rx_dma_buf);
		return -pdFREERTOS_ERRNO_EAGAIN;
	}

#if defined(DEBUG)
	debug_rx_count++;
#endif

	return length;
}

void vMacSendTo(uint8_t *dst, uint8_t *src, uint16_t type, void *payload, int length)
{
#if defined(IRQ_ETH_MAC_NUM)
	if (xSemaphoreTake(txSemaphore, pdMS_TO_TICKS(40)) != pdTRUE) {
		if (dma_regs->ch0_status & EQOS_DMA_CH0_INTERRUPT_TI) {
			printf(DRV_NAME_PREFIX "T-IRQ MIS\n");
			dma_regs->ch0_status |= EQOS_DMA_CH0_INTERRUPT_TI;
		} else {
			printf(DRV_NAME_PREFIX "SEND TO\n");	// Last time
		}
	}
#else
	uint16_t i;

	/* Waiting for the last data transfer to complete */
	for (i = 40000; i && (tx_desc.des3 & EQOS_TDES3_OWN); i--)
		udelay(1);
	if (i == 0)
		printf(DRV_NAME_PREFIX "SEND TO\n");
#endif

	if (length > (EQOS_MAX_PACKET_SIZE - 14) || length < 0) {
		printf(DRV_NAME_PREFIX "INVAL LEN\n");
		return;
	}

	memcpy((void *)(tx_dma_buf + 0), dst, 6);
	memcpy((void *)(tx_dma_buf + 6), src, 6);
	memcpy((void *)(tx_dma_buf + 12), &type, 2);
	memcpy((void *)(tx_dma_buf + 14), payload, length);

	tx_desc.des0 = (uint32_t)tx_dma_buf;
	tx_desc.des1 = 0;
	tx_desc.des2 = 14 + length;
	tx_desc.des3 = EQOS_TDES3_OWN | EQOS_TDES3_FD | EQOS_TDES3_LD | length;
#if defined(IRQ_ETH_MAC_NUM)
	tx_desc.des2 |= EQOS_TDES2_IOC;
#endif

	dma_regs->ch0_txdesc_tail_pointer = (uint32_t)&tx_desc;

#if defined(DEBUG)
	debug_tx_count++;
#endif
}

void vMacSend(void *packet, int length)
{
	uint8_t *p = (uint8_t *)packet;

	vMacSendTo(p, p + 6, *(uint16_t *)(p + 12), p + 14, length - 14);
}

void vMacDeinit(void)
{
	mac_regs->configuration &= ~(EQOS_MAC_CONFIGURATION_TE |
				     EQOS_MAC_CONFIGURATION_RE);

#if defined(IRQ_ETH_MAC_NUM)
	DisableIrq(IRQ_ETH_MAC_NUM);
	UnRegisterIrq(IRQ_ETH_MAC_NUM);
	vSemaphoreDelete(rxSemaphore);
	vSemaphoreDelete(txSemaphore);
#endif

#if defined(DEBUG)
	vTaskDelete(debugTask);
#endif

	printf(DRV_NAME_PREFIX "DOWN\n");
}

#if defined(CONFIG_ETHERNET_PHY)
static int xMdioTransfer(uint8_t phyAddr, uint8_t regAddr, bool is_read)
{
	int16_t timeout = 10000;
	uint32_t io_type = is_read ? EQOS_MAC_MDIO_ADDRESS_GOC_READ :
			   EQOS_MAC_MDIO_ADDRESS_GOC_WRITE;

	/* Set the phy address */
	mac_regs->mdio_address &= ~(0x1f << EQOS_MAC_MDIO_ADDRESS_PA_SHIFT);
	mac_regs->mdio_address |= (phyAddr & 0x1f) << EQOS_MAC_MDIO_ADDRESS_PA_SHIFT;

	/* Set the phy chip register address */
	mac_regs->mdio_address &= ~(0x1f << EQOS_MAC_MDIO_ADDRESS_RDA_SHIFT);
	mac_regs->mdio_address |= (regAddr & 0x1f) << EQOS_MAC_MDIO_ADDRESS_RDA_SHIFT;

	/* Configure the MDC clock frequency of MDIO */
	mac_regs->mdio_address &= ~(0xf << EQOS_MAC_MDIO_ADDRESS_CR_SHIFT);
	mac_regs->mdio_address |= (EQOS_MAC_MDIO_ADDRESS_CR_150_250 <<
				   EQOS_MAC_MDIO_ADDRESS_CR_SHIFT);
	mac_regs->mdio_address &= ~(0x1f << EQOS_MAC_MDIO_ADDRESS_RDA_SHIFT);
	mac_regs->mdio_address |= (regAddr & 0x1f) << EQOS_MAC_MDIO_ADDRESS_RDA_SHIFT;

	mac_regs->mdio_address &= ~(0xf << EQOS_MAC_MDIO_ADDRESS_CR_SHIFT);
	mac_regs->mdio_address |= (EQOS_MAC_MDIO_ADDRESS_CR_150_250 <<
				   EQOS_MAC_MDIO_ADDRESS_CR_SHIFT);

	/* Set [Read/Write] mode */
	mac_regs->mdio_address &= ~(0x3 << EQOS_MAC_MDIO_ADDRESS_GOC_SHIFT);
	mac_regs->mdio_address |= (io_type << EQOS_MAC_MDIO_ADDRESS_GOC_SHIFT);

	/* Start Transfer */
	mac_regs->mdio_address |= EQOS_MAC_MDIO_ADDRESS_GB;

	/* Waiting for completion */
	while ((mac_regs->mdio_address & EQOS_MAC_MDIO_ADDRESS_GB) && timeout--)
		udelay(1);

	return timeout < 0 ? -pdFREERTOS_ERRNO_ETIMEDOUT : 0;
}

int xMdioRead(uint8_t phyAddr, uint8_t regAddr)
{
	int ret;

	ret = xMdioTransfer(phyAddr, regAddr, true);
	if (ret)
		return ret;

	return (int)mac_regs->mdio_data;
}

int xMdioWrite(uint8_t phyAddr, uint8_t regAddr, uint16_t value)
{
	mac_regs->mdio_data = value;

	return xMdioTransfer(phyAddr, regAddr, false);
}
#endif

#if defined(MAC_EQOS_SELF_TEST)
static volatile uint32_t tx_count;
static volatile uint32_t rx_count;
static volatile bool tx_en;
static volatile bool rx_en;

static void prvMacSelfTestRxTask(void *pvParameters)
{
	TaskHandle_t testTask = (TaskHandle_t)pvParameters;
	uint8_t *rxbuff;

	xTaskNotifyGive(testTask);

	while (rx_en) {
		if (xMacRecv(&rxbuff) < 0)
			continue;
		rx_count++;
		xMacFreePkt(rxbuff);
	}

	xTaskNotifyGive(testTask);

	vTaskDelete(NULL);
}

static void prvMacSelfTestTxTask(void *pvParameters)
{
	TaskHandle_t testTask = (TaskHandle_t)pvParameters;
	uint8_t i = 0;
	uint8_t hwaddr[6];
	uint8_t send_buf[] = {
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	// dst
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00,	// src
		0xff, 0xff,				// type
		'A', 'B', 'C', 'D', 'E', '1', '2',	// data
	};

	vMacGetHwAddr(hwaddr);
	printf("MAC Address: ");
	for (i = 0; i < 6; i++)
		printf("%02X%c", hwaddr[i], i < (6-1) ? ':' : '\n');

	memcpy(send_buf, hwaddr, 6);
	memcpy(send_buf + 6, hwaddr, 6);

	xTaskNotifyGive(testTask);

	while (tx_en) {
		vMacSend(send_buf, sizeof(send_buf));
		tx_count++;
	}

	xTaskNotifyGive(testTask);

	vTaskDelete(NULL);
}

static void prvMacSelfTestTask(void *pvParameters)
{
	TaskHandle_t testTask = xTaskGetCurrentTaskHandle();

	(void)pvParameters;

	vTaskDelay(pdMS_TO_TICKS(1000));

	printf("MAC Self-Test\n");

	vMacInit();

	/* Set loopback */
	mac_regs->configuration |= EQOS_MAC_CONFIGURATION_LM;
	vTaskDelay(pdMS_TO_TICKS(40));

	/* Rx task */
	rx_count = 0;
	rx_en = true;
	xTaskCreate(prvMacSelfTestRxTask, "MacSelfTestRxTask", configMINIMAL_STACK_SIZE,
		    (void *)testTask, tskIDLE_PRIORITY + 3, NULL);
	ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

	/* Tx task */
	tx_count = 0;
	tx_en = true;
	xTaskCreate(prvMacSelfTestTxTask, "MacSelfTestTxTask", configMINIMAL_STACK_SIZE,
		    (void *)testTask, tskIDLE_PRIORITY + 3, NULL);
	ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

	/* Count 1 second */
	vTaskDelay(pdMS_TO_TICKS(1000));
	tx_en = false;
	ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
	rx_en = false;
	ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

	/* Clear loopback */
	mac_regs->configuration &= ~EQOS_MAC_CONFIGURATION_LM;

	vMacDeinit();

	printf("Tx: %u, Rx:%u\n", tx_count, rx_count);

	vTaskDelete(NULL);
}

void vMacSelfTest(void)
{
	xTaskCreate(prvMacSelfTestTask, "MacSelfTestTask", configMINIMAL_STACK_SIZE,
		    NULL, tskIDLE_PRIORITY + 3, NULL);
}
#endif
