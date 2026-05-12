/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#include "common.h"
#include "FreeRTOS.h"
#include <task.h>
#include "i2c_v2.h"
#include <i2c_v2_plat.h>
#include <string.h>
#include "portmacro.h"
#include <interrupt.h>
#include "drv_errno.h"

struct xMesonI2cPlatdata *plat;

//#define M_DEBUG

void prvSetBitsLe32(uint32_t *reg, uint32_t set)
{
	uint32_t val;

	val = REG32(reg);
	val |= (set);
	REG32(reg) = val;
}

void prvClrBitsLe32(uint32_t *reg, uint32_t clr)
{
	uint32_t val;

	val = REG32(reg);
	val &= (~(clr));
	REG32(reg) = val;
}

void prvClrSetBitsLe32(uint32_t *reg, uint32_t clr, uint32_t set)
{
	uint32_t val;

	val = REG32(reg);
	val &= (~(clr));
	val |= (set);
	REG32(reg) = val;
}

#ifdef M_DEBUG
void xi2cDumpReg(struct meson_i2c *i2c, const char func[23], int line)
{
	struct meson_i2c *i2c_tmp;
	u32 data;
	int i;

	i2c_tmp = i2c;
	for (i = 0 ; i < 8; i++) {
		data = readl((unsigned char *)i2c_tmp->regs + i * 4);
		printf(" line:%d meson i2c: i2c reg0x%p : 0x%x\n",
			line, (unsigned char *)i2c_tmp->regs + i * 4, data);
	} //avoid read RX/TX reg, beacasue this operation will change data in these regs.
	for (i = 0 ; i < 3; i++) {
		data = readl((unsigned char *)i2c_tmp->regs + 0x30 + i * 4);
		printf(" line:%d meson i2c: i2c reg0x%p : 0x%x\n",
			line, (unsigned char *)i2c_tmp->regs + 0x30 + i * 4, data);
	}

}
#endif

/*
 * Retrieve data for the current transfer (which can be at most 8
 * bytes) from the device internal buffer.
 */
static void i2c_push_data_to_user(struct meson_i2c *i2c, u8 data)
{
	u8 *buf;

	if (i2c->msg && i2c->msg->buf) {
		buf = i2c->msg->buf + i2c->pos;
		*buf = data;
		//debug("meson i2c: read data %08x\n", *buf);
	}
	i2c->count = 1;
}

/*
 * Write data for the current transfer (which can be at most 8 bytes)
 * to the device internal buffer.
 */
static void i2c_put_data(struct meson_i2c *i2c, u8 *buf, int len)
{
	int i;

	if (!buf) {//this i2c module when trans 0 byte, must put at least 1.
		writel(0x00, &i2c->regs->cfg_tx);
		return;
	}
	for (i = 0; i < len; i++, buf++) {
		writel(*buf, &i2c->regs->cfg_tx);
#ifdef I2C_LOOP_TEST
		vTaskDelay(pdMS_TO_TICKS(1));//b2b PXP test
#endif
		debug("meson i2c: write data %08x sequence %d\n", *buf, i);
	}
}

/*
 * Prepare the next transfer: pick the next 8 bytes in the remaining
 * part of message and write tokens and data (if needed) to the
 * device.
 */
static void i2c_prepare_xfer(struct meson_i2c *i2c)
{
	enum bool write = !(i2c->msg->flags & I2C_M_RD);

	if (write) {
		i2c->count = min(i2c->msg->len - i2c->pos, i2c->fifo_depth);
		i2c_put_data(i2c, i2c->msg->buf + i2c->pos, i2c->count);
	}
}

static void i2c_do_master_start(struct meson_i2c *i2c, struct xI2cMsg *msg)
{
	unsigned int reg_val, len = msg->len;

	reg_val = (msg->addr << 1) +
				((msg->flags & I2C_M_RD) ? START_READ : 0) +
				(len << 12);
	prvClrSetBitsLe32(&i2c->regs->cfg_start, START_SLAVE_ADDR | START_READ | START_LEN,
					reg_val);
#ifdef M_DEBUG
	xi2cDumpReg(i2c, __func__, __LINE__);
#endif

}

#ifdef SUPPORT_SLAVE
static void i2c_do_slave_start(struct meson_i2c *i2c, struct xI2cMsg *msg)
{
	unsigned int reg_val, len = msg->len;

	reg_val = ((msg->flags & I2C_M_RD) ? START_READ : 0) +
				(len << 12);
	//reg_val = len << 12;
	prvClrSetBitsLe32(&i2c->regs->cfg_start, START_READ | START_LEN,
					reg_val);
#ifdef M_DEBUG
	xi2cDumpReg(i2c, __func__, __LINE__);
#endif

}
#endif

static void i2c_reset_fifo(struct meson_i2c *i2c)
{
	writel(0x00, &i2c->regs->tx_rd_addr);
	writel(0x00, &i2c->regs->tx_wr_addr);
	writel(0x00, &i2c->regs->rx_rd_addr);
	writel(0x00, &i2c->regs->rx_wr_addr);
}

static void meson_i2c_add_stop(struct meson_i2c *i2c)
{
	prvClrBitsLe32(&i2c->regs->cfg_bus, BUS_NO_STOP);
}

static void meson_i2c_add_nostop(struct meson_i2c *i2c)
{
	prvSetBitsLe32(&i2c->regs->cfg_bus, BUS_NO_STOP);
}

#ifdef SUPPORT_SLAVE
#ifdef SUPPORT_SLAVE_REC_ASYN
static void i2c_Slave_Irq_Rec_Data(struct meson_i2c *i2c)
{
	int32_t rd_val = 0;

	rd_val = readl(&i2c->regs->cfg_rx);
	while (!(rd_val & TX_RX_EMPTY)) {
		//iprintf("[%s]%d rd_val == 0x%x\n", __func__, __LINE__, rd_val);
		i2c_push_data_to_user(i2c, rd_val & TX_RX_DATA);
		if (readl(&i2c->regs->cfg_irq_state) & i2c->xfer_err_bits) {
			//iprintf("[%s]%d meson i2c: error 0x%x\n", __func__, __LINE__,
				//readl(&i2c->regs->cfg_irq_state));
			writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
			i2c_reset_fifo(i2c);
			i2c->trans_done = -1;
			return;
		}
		i2c->pos += i2c->count;
		rd_val = readl(&i2c->regs->cfg_rx);
	}
	i2c->trans_done = 0;
	i2c->i2c_transfer_num = ((readl(&i2c->regs->cfg_shake) >> 4) & 0x00001fff);
	if (i2c->complete)
		i2c->complete();
}
#endif

void i2c_Slave_IntHandler(struct meson_i2c *i2c)
{
	uint32_t irq_sts = 0;
	BaseType_t xHigherPriorityTaskWoken = pdFALSE;

	/*
	 *On ms1 mccs i2c
	 *Sometimes an interrupt occurs after writing the rx_fifo_irq bit
	 *in IRQ_ENABLE(why?)
	 *This interrupt occurs 100% of the time after resetting the I2C
	 *and then writing rx_fifo_irq.
	 */
	if (!((readl(&i2c->regs->cfg_shake) >> 4) & 0x00001fff)) {
		//iprintf("[%s]%d no data irq! 0x%x\n", __func__, __LINE__,
				//((readl(&i2c->regs->cfg_shake) >> 4) & 0x00001fff));
		writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
		return;
	}

	portMEMORY_BARRIER();
	irq_sts = readl(&i2c->regs->cfg_irq_state);
	if (irq_sts & 0x80) {
		if (i2c->slave_irq == 0xf) {
			//iprintf("W 0x%x\n", readl(&i2c->regs->cfg_irq_en));
			prvSetBitsLe32(&i2c->regs->cfg_start, START_START);
			if (i2c->complete)
				i2c->complete(I2C_M_TX);
		} else {
#ifdef SUPPORT_SLAVE_REC_ASYN
			if (i2c->slave_rec_data_mode == IRQ_GET_DATA_MODE) {
				i2c_Slave_Irq_Rec_Data(i2c);
				writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
				prvSetBitsLe32(&i2c->regs->cfg_start, START_START);
			} else
#endif
			{
				i2c->trans_done = 1;
				vUartPutc('R');
				vUartPutc('\r');
				vUartPutc('\n');
			//iprintf("1.R irq_sts 0x%x en 0x%x\n",
				//irq_sts, readl(&i2c->regs->cfg_irq_en));
			}
		}
		i2c->slave_irq = 0;
	} else {
		prvClrBitsLe32(&i2c->regs->cfg_irq_en, BIT(5));
		writel(0xff7f, &i2c->regs->cfg_irq_state);
		if (i2c->complete)
			i2c->complete(I2C_M_RD);
		//iprintf("0.R irq_sts 0x%x\n", irq_sts);
		vUartPutc('R');
		vUartPutc('\r');
		vUartPutc('\n');
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
		xSemaphoreGiveFromISR(i2c->data_ready_xsem, &xHigherPriorityTaskWoken);
		portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
#endif
	}
	portMEMORY_BARRIER();
}

void i2c_Slave_IntHandler0(void)
{
	struct meson_i2c *i2c;

	portDISABLE_INTERRUPTS();
	i2c = &i2cs[I2C_ID0];
	i2c_Slave_IntHandler(i2c);
	portENABLE_INTERRUPTS();
}

void i2c_Slave_IntHandler1(void)
{
	struct meson_i2c *i2c;

	portDISABLE_INTERRUPTS();
	i2c = &i2cs[I2C_ID1];
	i2c_Slave_IntHandler(i2c);
	portENABLE_INTERRUPTS();
}

void i2c_Slave_IntHandler2(void)
{
	struct meson_i2c *i2c;

	portDISABLE_INTERRUPTS();
	i2c = &i2cs[I2C_ID2];
	i2c_Slave_IntHandler(i2c);
	portENABLE_INTERRUPTS();
}

#endif

static int32_t i2c_master_xfer_msg(struct xI2cMsg *msg, uint32_t module_id, int last)
{
	uint32_t time_count = 0;
	int32_t rd_val;
	struct meson_i2c *i2c;

	debug("meson i2c: %s addr 0x%x len %u\n",
	      (msg->flags & I2C_M_RD) ? "read" : "write",
	      msg->addr, msg->len);

	i2c = &i2cs[module_id];
	i2c->msg = msg;
	i2c->pos = 0;
	i2c->count = 0;

#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreTake(i2c->xsem_i2c, portMAX_DELAY);
	//printf("[%s]%d i2c->xsem_i2c = %p !!!\n", __func__, __LINE__, i2c->xsem_i2c);
#endif
	if (last)
		meson_i2c_add_stop(i2c);
	else
		meson_i2c_add_nostop(i2c);
	i2c->fifo_depth = FIFO_DEPTH;
	//fill trans len, slave addr and R/W cmd for this msg
	i2c_do_master_start(i2c, msg);
	/* start the transfer */
	prvSetBitsLe32(&i2c->regs->cfg_start, START_START);
	do {
		if (msg->flags & I2C_M_RD) {//for rx
			do {
				rd_val = readl(&i2c->regs->cfg_rx);
				//printf("[%s]%d rd_val == 0x%x\n", __func__, __LINE__,rd_val);
				if (time_count > I2C_TIMEOUT_MS) {
					prvClrBitsLe32(&i2c->regs->cfg_start, START_START);
					i2c_reset_fifo(i2c);
					writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
					xSemaphoreGive(i2c->xsem_i2c);
#endif
					printf("[%s]%d meson i2c: rx timeout\n",
						__func__, __LINE__);
					return -1;
				}
				vTaskDelay(pdMS_TO_TICKS(1));
				time_count++;
			} while (rd_val & TX_RX_EMPTY);//waiting data
			i2c_push_data_to_user(i2c, rd_val & TX_RX_DATA);
		} else { //for tx
			i2c_prepare_xfer(i2c);
			if (i2c->count == FIFO_DEPTH) {/*wait fifo empty*/
				while (!(readl(&i2c->regs->cfg_tx) & TX_RX_EMPTY)) {
					//printf("wait slave\n");
					/*time out*/
					if (time_count > I2C_TIMEOUT_MS) {
						prvClrBitsLe32(&i2c->regs->cfg_start, START_START);
						i2c_reset_fifo(i2c);
						writel(0xffff, &i2c->regs->cfg_irq_state);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
						xSemaphoreGive(i2c->xsem_i2c);
#endif
						printf("[%s]%d meson i2c: tx timeout\n",
							__func__, __LINE__);
						return -1;
					}
					vTaskDelay(pdMS_TO_TICKS(1));
					time_count++;
				}
			}
		}
		if (readl(&i2c->regs->cfg_irq_state) & i2c->xfer_err_bits) {
			printf("[%s]%d meson i2c: error 0x%x\n",
				__func__, __LINE__, readl(&i2c->regs->cfg_irq_state));
			writel(0xffff, &i2c->regs->cfg_irq_state);
			i2c_reset_fifo(i2c);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
			xSemaphoreGive(i2c->xsem_i2c);
#endif
			return -EREMOTEIO;
		}
		i2c->pos += i2c->count;
	} while (i2c->pos < msg->len);

	//wait trans done
	time_count = 0;
	while (!(readl(&i2c->regs->cfg_irq_state) & TRANS_DONE)) {
		if (time_count > I2C_TIMEOUT_MS) {
			prvClrBitsLe32(&i2c->regs->cfg_start, START_START);
			i2c_reset_fifo(i2c);
			writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
			xSemaphoreGive(i2c->xsem_i2c);
#endif
			printf("[%s]%d meson i2c: rx timeout\n",
				__func__, __LINE__);
			return -1;
		}
		vTaskDelay(pdMS_TO_TICKS(1));
		time_count++;
	}
	if (readl(&i2c->regs->cfg_irq_state) & i2c->xfer_err_bits) {
		printf("[%s]%d meson i2c: error 0x%x\n",
			__func__, __LINE__, readl(&i2c->regs->cfg_irq_state));
		writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
		i2c_reset_fifo(i2c);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
		xSemaphoreGive(i2c->xsem_i2c);
#endif
		return -EREMOTEIO;
	}
	writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreGive(i2c->xsem_i2c);
#endif

	return 0;
}

#ifdef SUPPORT_SLAVE
int32_t i2c_slave_rx_data(struct xI2cMsg *msg, struct meson_i2c *i2c)
{
	int32_t rd_val;
	int32_t timeout_flag = 0;
	unsigned long long time_count = 0;
	unsigned long long s_time = 0, e_time = 0;

	(void)msg;
#ifndef CONFIG_UPGRADE_SERVER
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	//if (xSemaphoreTake(i2c->data_ready_xsem,
		//pdMS_TO_TICKS(20)) == pdPASS)//PXP test reset
	if (xSemaphoreTake(i2c->data_ready_xsem,
		portMAX_DELAY) == pdPASS)
#endif
#endif
	{
		do {
			s_time = timere_read_us();
			do {
				portMEMORY_BARRIER();
				if (i2c->trans_done)
					goto last_data;
				rd_val = readl(&i2c->regs->cfg_rx);
				//printf("[%s]%d rd_val == 0x%x\n", __func__, __LINE__, rd_val);
#ifdef I2C_LOOP_TEST
				vTaskDelay(pdMS_TO_TICKS(1));//b2b PXP test
#endif
				if (timeout_flag) {
					// pxp text time count = 1024
					if (time_count > 1024*10) {
						printf("[%s]%d rx timeout = 0x%llx\n",
							__func__, __LINE__, time_count);
						//vTaskDelay(pdMS_TO_TICKS(1));
						return -1;
					}
					time_count++;
				}
				e_time = timere_read_us() - s_time;
				/*PXP timeout 16000us, chip timeout I2C_TIMEOUT_MS*/
				//if (e_time > 16000) {
				if (e_time > 10000000) {
					printf("[%s]%d rx timeout time = 0x%llx\n",
						__func__, __LINE__, e_time);
					return -1;
				}
			} while (rd_val & TX_RX_EMPTY);
			time_count = 0;
			i2c_push_data_to_user(i2c, rd_val & TX_RX_DATA);
			if (readl(&i2c->regs->cfg_irq_state) & i2c->xfer_err_bits) {
				printf("[%s]%d meson i2c: error 0x%x\n", __func__, __LINE__,
					readl(&i2c->regs->cfg_irq_state));
				writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
				i2c_reset_fifo(i2c);
				i2c->trans_done = 0;
				return -EREMOTEIO;
			}
			timeout_flag = 1;
			i2c->pos += i2c->count;
		} while (!i2c->trans_done);

last_data:
		time_count = 0;
		rd_val = readl(&i2c->regs->cfg_rx);
		while (!(rd_val & TX_RX_EMPTY)) {
			//printf("[%s]%d rd_val == 0x%x\n", __func__, __LINE__, rd_val);
#ifdef I2C_LOOP_TEST
			vTaskDelay(pdMS_TO_TICKS(1));//b2b PXP test
#endif
			if (time_count > 200) {
				printf("[%s]%d meson i2c: rx timeout\n",
					__func__, __LINE__);
				return -1;
			}
			time_count++;
			i2c_push_data_to_user(i2c, rd_val & TX_RX_DATA);
			if (readl(&i2c->regs->cfg_irq_state) & i2c->xfer_err_bits) {
				printf("[%s]%d meson i2c: error 0x%x\n", __func__, __LINE__,
					readl(&i2c->regs->cfg_irq_state));
				writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
				i2c_reset_fifo(i2c);
				i2c->trans_done = 0;
				return -EREMOTEIO;
			}
			i2c->pos += i2c->count;
			rd_val = readl(&i2c->regs->cfg_rx);
		}
		i2c->trans_done = 0;
	}
#ifndef CONFIG_UPGRADE_SERVER
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	else {
		debug("[%s]%d no rec irq. timeout!\n", __func__, __LINE__);
		return -1;
	}
#endif
#endif
	printf("R end\n");
	return 0;
}

int32_t i2c_slave_tx_data_push_fifosize(struct xI2cMsg *msg, struct meson_i2c *i2c)
{
	uint32_t time_count = 0;

	i2c->fifo_depth = FIFO_DEPTH;
	do {
		i2c_prepare_xfer(i2c);
		if (i2c->count == FIFO_DEPTH) {/*wait fifo empty*/
			while (!(readl(&i2c->regs->cfg_tx) & TX_RX_EMPTY)) {
				/*time out*/
				if (time_count > I2C_TIMEOUT_MS) {
					prvClrBitsLe32(&i2c->regs->cfg_start, START_START);
					i2c_reset_fifo(i2c);
					writel(0xffff, &i2c->regs->cfg_irq_state);
					printf("meson i2c: tx timeout\n");
					return -1;
				}
				vTaskDelay(pdMS_TO_TICKS(1));
				time_count++;
			}
		}

		if (readl(&i2c->regs->cfg_irq_state) & i2c->xfer_err_bits) {
			printf("[%s]%d meson i2c: error 0x%x\n",
				__func__, __LINE__, readl(&i2c->regs->cfg_irq_state));
			writel(0xffff, &i2c->regs->cfg_irq_state);
			i2c_reset_fifo(i2c);
			return -EREMOTEIO;
		}
		i2c->pos += i2c->count;
	} while (i2c->pos < msg->len);
	return 0;
}

int32_t i2c_slave_tx_data(struct xI2cMsg *msg, struct meson_i2c *i2c)
{
	uint32_t time_count = 0;

	i2c->fifo_depth = 1;
	do {
		i2c_prepare_xfer(i2c);
		while ((readl(&i2c->regs->cfg_tx) & TX_RX_FULL)) {
			/*time out*/
			if (time_count > I2C_TIMEOUT_MS) {
				prvClrBitsLe32(&i2c->regs->cfg_start, START_START);
				i2c_reset_fifo(i2c);
				writel(0xffff, &i2c->regs->cfg_irq_state);
				printf("meson i2c: tx timeout\n");
				return -1;
			}
			vTaskDelay(pdMS_TO_TICKS(1));
			time_count++;
		}

		if (readl(&i2c->regs->cfg_irq_state) & i2c->xfer_err_bits) {
			printf("[%s]%d meson i2c: error 0x%x\n",
				__func__, __LINE__, readl(&i2c->regs->cfg_irq_state));
			writel(0xffff, &i2c->regs->cfg_irq_state);
			i2c_reset_fifo(i2c);
			return -EREMOTEIO;
		}
		i2c->pos += i2c->count;
	} while (i2c->pos < msg->len);
	printf("w end\n");
	return 0;
}


static int32_t i2c_slave_xfer_msg(struct xI2cMsg *msg, uint32_t module_id)
{
	int32_t ret = 0;
	struct meson_i2c *i2c = &i2cs[module_id];

	i2c->msg = msg;
	i2c->pos = 0;
	i2c->count = 0;
	/* start the transfer */
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreTake(i2c->xsem_i2c, portMAX_DELAY);
#endif
	if (msg->flags & I2C_M_RD) {
		i2c->i2c_transfer_num = 0;
		ret = i2c_slave_rx_data(msg, i2c);
		if (ret == -ETIMEDOUT) {
			writel(0x3ff, &i2c->regs->cfg_irq_state);//clear irq bit
			printf("[%s]%d ETIMEDOUT!\n", __func__, __LINE__);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
			xSemaphoreGive(i2c->xsem_i2c);
#endif
			return ret;
		}
#ifndef CONFIG_UPGRADE_SERVER
		prvSetBitsLe32(&i2c->regs->cfg_irq_en, 0xa1);
#endif
	} else {
		i2c_do_slave_start(i2c, msg);
		ret = i2c_slave_tx_data(msg, i2c);
		i2c->slave_irq = 0xf;
		portMEMORY_BARRIER();
	}
	if (ret < 0) {
		printf("[%s]%d i2c slave data error : %d\n",
			__func__, __LINE__, ret);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
		xSemaphoreGive(i2c->xsem_i2c);
#endif
		return ret;
	}
	i2c->i2c_transfer_num = ((readl(&i2c->regs->cfg_shake) >> 4) & 0x00001fff);
	writel(0xffff, &i2c->regs->cfg_irq_state);//clear irq bit
	prvSetBitsLe32(&i2c->regs->cfg_start, START_START);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreGive(i2c->xsem_i2c);
#endif
	return ret;
}
#endif

static void i2c_master_init(struct xMesonI2cPlatdata *cur_plat, struct meson_i2c *xi2c)
{
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	if (xi2c->xsem_i2c == NULL) {
		xi2c->xsem_i2c = xSemaphoreCreateMutex();
		configASSERT(xi2c->xsem_i2c != NULL);
		debug("[%s]%d xsem_i2c = %p\n",
			__func__, __LINE__, xi2c->xsem_i2c);
	}
#endif
	xi2c->clock_frequency = cur_plat->clock_frequency;
	if (cur_plat->clk_base)
		REG32_UPDATE_BITS(cur_plat->clk_base, BIT(cur_plat->clk_offset),
				  BIT(cur_plat->clk_offset));
	xi2c->clkin_rate = cur_plat->clkin_rate;

	prvClrBitsLe32(&xi2c->regs->cfg_bus, BUS_SLAVE_MODE);

	prvClrBitsLe32(&xi2c->regs->cfg_start, START_START);
	prvClrSetBitsLe32(&xi2c->regs->cfg_bus,
		BUS_FILTLE_MASK | BUS_NO_STOP, 1 << 12 | BUS_NO_STOP);
	//prvClrSetBitsLe32(&i2c->regs->cfg_bus, BUS_RATIO_MASK, 0x686);
	prvSetBitsLe32(&xi2c->regs->cfg_bus, BUS_SPEED_MODE);
	writel(0xffff, &xi2c->regs->cfg_irq_state);//clr irq, specific code.
	/*
	 * enable irq, we must enable phy done irq at least.
	 */
	prvSetBitsLe32(&xi2c->regs->cfg_irq_en, 0x81);
	//set fifo depth
	prvClrSetBitsLe32(&xi2c->regs->cfg_i2c,
		I2C_RX_THR | I2C_TX_THR,
		RX_WATER_LEVEL << 16 | TX_WATER_LEVEL << 8);
	i2c_reset_fifo(xi2c);

	xI2cSetBusSpeed(xi2c->clock_frequency, cur_plat->bus_num); /*init i2c work speed */

	//if (!already_init)
		//RegisterIrq(cur_plat->irq, 1, i2c_Master_IntHandler);
	//EnableIrq(cur_plat->irq);
	//xi2cDumpReg(i2c, __func__, __LINE__);
	//already_init = 1;

}

int32_t xI2cXfer(struct xI2cMsg *msg, uint32_t nmsgs, struct xI2cModule *i2c)
{
	uint32_t i, ret = 0;
#ifdef SUPPORT_SLAVE
	struct meson_i2c *xi2c;

	xi2c = &i2cs[i2c->I2C_Module_id];
#endif

	for (i = 0; i < nmsgs; i++) {
		if (i2c->I2C_Mode == I2C_MODE_MASTER)
			ret = i2c_master_xfer_msg(msg + i, i2c->I2C_Module_id,  i == nmsgs - 1);
		else {
#ifdef SUPPORT_SLAVE
#ifdef SUPPORT_SLAVE_REC_ASYN
			if (i2c->I2C_Slave_Rec_Mode == IRQ_GET_DATA_MODE
				&& (msg->flags & I2C_M_RD)) {
				xi2c->msg = msg;
				portMEMORY_BARRIER();
				ret = xi2c->trans_done;
				if (xi2c->trans_done == 0)
					xi2c->trans_done = -1;
				portMEMORY_BARRIER();
			} else
#endif
				ret = i2c_slave_xfer_msg(msg + i,
					i2c->I2C_Module_id, i == nmsgs - 1);
#endif
		}
		if (ret)
			return ret;
	}

	return 0;
}

uint32_t xI2cTransferNum(struct xI2cModule *i2c)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];

	return xi2c->i2c_transfer_num;
}

static void xI2cClearNum(struct xI2cModule *i2c)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];

	xi2c->i2c_transfer_num = 0;
}


static int i2c_set_bus_speed(unsigned int speed, uint32_t module_id)
{
	struct meson_i2c *i2c = &i2cs[module_id];
	uint32_t clk_rate = i2c->clkin_rate;
	unsigned int div;

	div = DIV_ROUND_UP(clk_rate, speed);

	/* clock divider has 12 bits */
	if (div >= (1 << 12)) {
		printf("meson i2c: requested bus frequency too low\n");
		div = (1 << 12) - 1;
	} else if (div <= 8) {
		//if b_ratio<=8, chip will set SCL = clk/8
		printf("meson i2c: requested bus frequency too high\n");
	}

	prvClrSetBitsLe32(&i2c->regs->cfg_bus, BUS_SPEED_MODE, BUS_SPEED_MODE);
	/*CFG_BUS reg:11 - 0 bits*/
	prvClrSetBitsLe32(&i2c->regs->cfg_bus, BUS_RATIO_MASK, div);

	debug(" meson i2c %s: clk %u, freq %u, div %u\n",
		__func__, clk_rate, speed, div);

	return 0;
}

int32_t xI2cSetBusSpeed(uint32_t speed, uint32_t module_id)
{
	BaseType_t ret = 0;
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	struct meson_i2c *i2c = &i2cs[module_id];

	ret = xSemaphoreTake(i2c->xsem_i2c, portMAX_DELAY);
#endif
	i2c_set_bus_speed(speed, module_id);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	ret = xSemaphoreGive(i2c->xsem_i2c);
#endif
	return ret;
}

#ifdef SUPPORT_SLAVE_REC_ASYN
void xI2cSetIrqGetDataMode(struct xI2cModule *i2c, size_t num)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];

	xi2c->slave_rec_data_mode = i2c->I2C_Slave_Rec_Mode;
	if (i2c->I2C_Slave_Rec_Mode == IRQ_GET_DATA_MODE) {
		prvClrBitsLe32(&xi2c->regs->cfg_irq_en, BIT(5));
		prvClrSetBitsLe32(&xi2c->regs->cfg_i2c,
			I2C_RX_THR,
			num << 16);
		xi2c->trans_done = -1;
	} else {
		prvSetBitsLe32(&xi2c->regs->cfg_irq_en, BIT(5));
		prvClrSetBitsLe32(&xi2c->regs->cfg_i2c,
			I2C_RX_THR,
			num << 16);
		xi2c->trans_done = 0;
	}
}
#endif

#ifdef TEST_EN_IRQ
void test_en_irq(struct xI2cModule *i2c)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];

	prvSetBitsLe32(&xi2c->regs->cfg_irq_en, 0xa1);
}
#endif

static void i2c_clearIrq(struct xI2cModule *i2c)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];

	writel(0xffff, &xi2c->regs->cfg_irq_state);//clr irq, specific code.
}

#ifdef SUPPORT_SLAVE
static void i2c_slave_init(struct xMesonI2cPlatdata *cur_plat, struct meson_i2c *xi2c)
{
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	if (xi2c->data_ready_xsem == NULL) {
		xi2c->data_ready_xsem
			= xSemaphoreCreateBinary();
		configASSERT(xi2c->data_ready_xsem != NULL);
		debug("[%s]%d data_ready_xsem = %p\n",
			__func__, __LINE__, xi2c->data_ready_xsem);
	}

	if (xi2c->xsem_i2c == NULL) {
		xi2c->xsem_i2c = xSemaphoreCreateMutex();
		configASSERT(xi2c->xsem_i2c != NULL);
		debug("[%s]%d xsem_i2c = %p\n",
			__func__, __LINE__, xi2c->xsem_i2c);
	}
#endif
	prvSetBitsLe32(&xi2c->regs->cfg_bus, BUS_SLAVE_MODE);
	prvClrSetBitsLe32(&xi2c->regs->cfg_start, START_SLAVE_ADDR,
		cur_plat->slave_addr << 1);

	prvClrBitsLe32(&xi2c->regs->cfg_start, START_START);
	prvClrSetBitsLe32(&xi2c->regs->cfg_bus, BUS_FILTLE_MASK, 1 << 12);
	prvSetBitsLe32(&xi2c->regs->cfg_bus, BIT(17));
	writel(0xffff, &xi2c->regs->cfg_irq_state);//clr irq, specific code.
	/*
	 * enable irq, we must enable phy done irq at least.
	 */
	//set fifo depth
	prvClrSetBitsLe32(&xi2c->regs->cfg_i2c,
		I2C_RX_THR | I2C_TX_THR,
		RX_WATER_LEVEL << 16 | TX_WATER_LEVEL << 8);
	i2c_reset_fifo(xi2c);
#ifndef CONFIG_UPGRADE_SERVER
	prvSetBitsLe32(&xi2c->regs->cfg_irq_en, 0xa1);
#else
	prvSetBitsLe32(&xi2c->regs->cfg_irq_en, 0x81);
#endif
	debug("[%s]%d cfg_irq_en[0x%p] : 0x%x\n", __func__, __LINE__,
		&xi2c->regs->cfg_irq_en, xi2c->regs->cfg_irq_en);
	debug("[%s]%d cfg_irq_state[0x%p] : 0x%x\n", __func__, __LINE__,
		&xi2c->regs->cfg_irq_state, xi2c->regs->cfg_irq_state);
	debug("[%s]%d cfg_i2c[0x%p] : 0x%x\n", __func__, __LINE__,
		&xi2c->regs->cfg_i2c, xi2c->regs->cfg_i2c);
	debug("[%s]%d cfg_tx [0x%p] : 0x%x\n", __func__, __LINE__,
		&xi2c->regs->cfg_tx, xi2c->regs->cfg_tx);
	debug("[%s]%d cfg_rx [0x%p] : 0x%x\n", __func__, __LINE__,
		&xi2c->regs->cfg_rx, xi2c->regs->cfg_rx);

	xi2c->slave_irq = 0;
	xi2c->trans_done = 0;
	if (!xi2c->already_init) {
		if (cur_plat->bus_num == I2C_ID0)
			RegisterIrq(cur_plat->irq, 1, i2c_Slave_IntHandler0);
		else if (cur_plat->bus_num == I2C_ID1)
			RegisterIrq(cur_plat->irq, 1, i2c_Slave_IntHandler1);
		else if (cur_plat->bus_num == I2C_ID2)
			RegisterIrq(cur_plat->irq, 1, i2c_Slave_IntHandler2);
	}
	EnableIrq(cur_plat->irq);
	xi2c->already_init = 1;
	prvSetBitsLe32(&xi2c->regs->cfg_start, START_START);
	//xi2cDumpReg(i2c, __func__, __LINE__);

}
#endif

/*
 *i2c master platform data init
 */
int32_t xI2cPortInit(struct xI2cModule *i2c)
{
	struct xMesonI2cPlatdata *cur_plat = NULL;
	struct meson_i2c *xi2c;

	plat = i2c_plat_data;

	cur_plat = &plat[i2c->I2C_Module_id];
	xi2c = &i2cs[i2c->I2C_Module_id];
	xi2c->regs = (struct i2c_regs *)cur_plat->reg;
	xi2c->top_reset_reg = cur_plat->top_reset_reg;
	xi2c->reset_num = cur_plat->reset_num;
	i2c->irq_num = cur_plat->irq;
	xi2c->xfer_done_bits = cur_plat->xfer_done_bits;
	xi2c->xfer_err_bits = cur_plat->xfer_err_bits;
#ifdef SUPPORT_SLAVE
	if (i2c->I2C_Mode == I2C_MODE_MASTER)
#endif
		i2c_master_init(cur_plat, xi2c);
#ifdef SUPPORT_SLAVE
	else
		i2c_slave_init(cur_plat, xi2c);
#endif
	xi2c->complete = i2c->complete;

	return 0;
}

static void top_i2c_reset(struct xI2cModule *i2c)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];

	debug("[%s]%d i2c top reset [0x%x , 0x%x]\n",
		__func__, __LINE__, xi2c->top_reset_reg,
		xi2c->reset_num);
	REG32((uint32_t *)xi2c->top_reset_reg)
		= 1 << xi2c->reset_num;
}

int32_t xI2cPortdeInit(struct xI2cModule *i2c)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];

#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreTake(xi2c->xsem_i2c, portMAX_DELAY);
#endif
	i2c_clearIrq(i2c);
	DisableIrq(i2c->irq_num);
	UnRegisterIrq(i2c->irq_num);
	// ClearPendingIrq(i2c->irq_num);

	top_i2c_reset(i2c);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreGive(xi2c->xsem_i2c);
	if (xi2c->xsem_i2c)
		vSemaphoreDelete(xi2c->xsem_i2c);
	if (xi2c->data_ready_xsem)
		vSemaphoreDelete(xi2c->data_ready_xsem);
#endif
	memset(xi2c, 0, sizeof(struct meson_i2c));

	return 0;
}

void xI2cReset(struct xI2cModule *i2c)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreTake(xi2c->xsem_i2c, portMAX_DELAY);
#endif
	i2c_clearIrq(i2c);
	DisableIrq(i2c->irq_num);
	// ClearPendingIrq(i2c->irq_num);
	top_i2c_reset(i2c);

	xI2cPortInit(i2c);
	xI2cClearNum(i2c);
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	xSemaphoreGive(xi2c->xsem_i2c);
#endif
}

void xI2cJoinFifo(struct xI2cModule *i2c, uint32_t dir, uint32_t enable_flag)
{
	struct meson_i2c *xi2c = &i2cs[i2c->I2C_Module_id];
	uint32_t enable = 0;

	if (enable_flag != 0)
		enable = 1;

	printf("[%s]%d dir : 0x%x, enable_flag : 0x%x",
		__func__, __LINE__, dir, enable);
	if (dir == I2C_M_RD)
		prvClrSetBitsLe32(&xi2c->regs->cfg_i2c,
			I2C_JOIN_RX,
			enable << 1);
	else
		prvClrSetBitsLe32(&xi2c->regs->cfg_i2c,
			I2C_JOIN_TX,
			enable << 0);

}

int xI2cMesonRead16(struct xI2cModule *i2c, unsigned int addr, unsigned int offset,
		       unsigned char *buffer, unsigned int len)
{
	struct xI2cMsg msg[2], *ptr;
	char offset_buf[2];
	unsigned int msg_count;
	int ret;

	if (!len) {
		iprintf("invalid length\n");
		return -1;
	}

	offset_buf[0] = offset >> 8;
	offset_buf[1] = offset & 0xff;
	ptr = msg;

	ptr->addr = addr;
	ptr->flags = 0;
	ptr->len = 2;
	ptr->buf = (uint8_t *)offset_buf;
	ptr++;

	ptr->addr = addr;
	ptr->flags = I2C_M_RD;
	ptr->len = len;
	ptr->buf = buffer;
	ptr++;

	msg_count = ptr - msg;
	ret = xI2cXfer(msg, msg_count, i2c);
	if (ret < 0) {
		iprintf("meson i2c: read failed\n");
		return ret;
	}

	return 0;
}

int xI2cMesonWrite16(struct xI2cModule *i2c, unsigned int addr, unsigned int offset,
			unsigned char *buffer, unsigned int len)
{
	struct xI2cMsg msg[1];
	int ret = 0;
	unsigned char buf[len + 2];

	buf[0] = offset >> 8;
	buf[1] = offset & 0xff;
	msg->addr = addr;
	msg->len = len + 2;/* addr's length + len */
	msg->buf = buf;
	msg->flags = 0;

	memcpy(&buf[2], buffer, len);
	ret = xI2cXfer(msg, 1, i2c);
	if (ret < 0) {
		iprintf("meson i2c: write failed\n");
		return ret;
	}

	return 0;
}

int32_t xI2cMesonRead(struct xI2cModule *i2c, uint32_t addr, uint8_t offset,
		      uint8_t *buffer, uint32_t len)
{
	struct xI2cMsg msg[2], *ptr;
	uint32_t msg_count;
	int32_t ret;

	if (!len) {
		iprintf("invalid length\n");
		return -1;
	}

	ptr = msg;

	ptr->addr = addr;
	ptr->flags = 0;
	ptr->len = 1;
	ptr->buf = &offset;
	ptr++;

	ptr->addr = addr;
	ptr->flags = I2C_M_RD;
	ptr->len = len;
	ptr->buf = buffer;
	ptr++;

	msg_count = ptr - msg;
	ret = xI2cXfer(msg, msg_count, i2c);
	if (ret < 0) {
		iprintf("i2c transfer read failed\n");
		return ret;
	}

	return 0;
}

int32_t xI2cMesonWrite(struct xI2cModule *i2c, uint32_t addr, uint8_t offset,
		       uint8_t *buffer, uint32_t len)
{
	struct xI2cMsg msg[1];
	int32_t ret = 0;
	uint8_t buf[len + 1];

	buf[0] = offset;

	msg->addr = addr;
	msg->len = len + 1;	/* addr's length + len */
	msg->buf = buf;
	msg->flags = 0;

	memcpy(&buf[1], buffer, len);
	ret = xI2cXfer(msg, 1, i2c);
	if (ret < 0) {
		iprintf("i2c transfer write failed\n");
		return ret;
	}

	return 0;
}

