/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef _I2C_V2_H_
#define _I2C_V2_H_
#include "common.h"
#include "semphr.h"

//#define DEBUG
#ifdef DEBUG
#define debug printf
#else
#define debug(...)
#endif

typedef void (*i2cs_callback_t)(uint32_t dir);

//#define I2C_LOOP_TEST
#ifdef I2C_LOOP_TEST
#define I2C_TIMEOUT_MS		0xffffffff
#else
#define I2C_TIMEOUT_MS		(1000 * 100)
#endif

#define I2C_MODE_MASTER      0
#define I2C_MODE_SLAVE       1
#define FIFO_DEPTH			16

/*Must be greater than 0 and less than 32*/
#define RX_WATER_LEVEL		1
#define TX_WATER_LEVEL		1

//#define SUPPORT_SLAVE_REC_ASYN
#ifdef SUPPORT_SLAVE_REC_ASYN
#define POLLING_GET_DATA_MODE	0
#define IRQ_GET_DATA_MODE		1
#endif

/* CFG RDY fields */
#define RDY_TEE_ONLY		BIT(1)
#define RDY_IF			BIT(0)

/* CFG I2C fields */
#define I2C_RX_THR		GENMASK(23, 16)
#define I2C_TX_THR		GENMASK(15, 8)
#define I2C_DMA			BIT(4)
#define I2C_HW_NEG		BIT(3)
#define I2C_HW_POS		BIT(2)
#define I2C_JOIN_RX		BIT(1)
#define I2C_JOIN_TX		BIT(0)

/* CFG BUS fields */
#define BUS_SLAVE_MODE		BIT(16)
#define BUS_SPEED_MODE		BIT(17)
#define BUS_FILTLE_MASK		GENMASK(15, 12)
#define BUS_RATIO_MASK		GENMASK(11, 0)
#define BUS_NO_STOP		BIT(18)//after soc c5 support this bit. others invalid.

/* CFG START fields */
#define START_START		BIT(31)
#define START_LEN		GENMASK(23, 12)
#define START_10_BITS		BIT(11) /*only 7bit now*/
#define START_SLAVE_ADDR	GENMASK(10, 1)
#define START_READ		BIT(0)

/* CFG TX_RX fields */
#define TX_RX_EMPTY		BIT(9)
#define TX_RX_FULL		BIT(8)
#define TX_RX_DATA		GENMASK(7, 0)

/*CGF IRQ fields */
#define NCK_ERROR		BIT(0)
#define RX_EMPTY		BIT(1)
#define RX_FULL		BIT(2)
#define TX_EMPTY		BIT(3)
#define TX_FULL			BIT(4)
#define RX_FIFO_READ		BIT(5)
#define TX_FIFO_WRITE		BIT(6)
#define PHY_DONE		BIT(7)
/*
 * when phy error occur, no transfer done irq.
 */
#define TRANS_DONE		(PHY_DONE | NCK_ERROR)
#define TRANS_ERROR		NCK_ERROR

/*A9 and new IRQ fields*/
#define A9_NCK_ERROR		BIT(0)
#define A9_RX_EMPTY		BIT(1)
#define A9_RX_FULL		BIT(2)
#define A9_TX_EMPTY		BIT(3)
#define A9_TX_FULL		BIT(4)
#define A9_RX_FIFO_READ		BIT(5)
#define A9_TX_FIFO_WRITE	BIT(6)
#define A9_PHY_DONE		BIT(7)
#define A9_TASK_DONE		BIT(8)
#define A9_ALL_DONE		BIT(9)

#define A9_TRANS_DONE		(A9_PHY_DONE | A9_NCK_ERROR)
#define A9_TRANS_ERROR		(A9_NCK_ERROR)

#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))

#define writel(v, c)  (*(volatile uint32_t *)(c) = v)
#define readl(c)  (*(volatile uint32_t *)(c))

#ifndef min
#define min(x, y) ({ x < y ? x : y; })
#endif

#define I2C_M_RD 0x1
#define I2C_M_TX 0x0
#define MESON_I2C_CLK_RATE 166666667

#define	EREMOTEIO	121	/* Remote I/O error */

enum bool {
	false,
	true
};

/**
 * struct i2c_msg - an I2C message
 *
 * @addr:	Slave address
 * @flags:	Flags (see enum dm_i2c_msg_flags)
 * @len:	Length of buffer in bytes, may be 0 for a probe
 * @buf:	Buffer to send/receive, or NULL if no data
 */
struct xI2cMsg {
	uint32_t addr;
	uint32_t flags;
	uint32_t len;
	uint8_t *buf;
};

struct xI2cModule {
	uint32_t I2C_Module_id;
	uint32_t I2C_Mode;
#ifdef SUPPORT_SLAVE_REC_ASYN
	uint32_t I2C_Slave_Rec_Mode;
#endif
	uint32_t irq_num;
	i2cs_callback_t complete;
};

struct xMesonI2cPlatdata {
	uint32_t bus_num;
	unsigned long reg;
	uint32_t irq;
	uint8_t slave_addr;
	uint32_t clock_frequency; /* i2c rate */
	uint32_t clkin_rate;
	uint32_t clk_base;
	uint32_t clk_offset;
	uint32_t top_reset_reg;
	uint32_t reset_num;
	uint32_t xfer_done_bits;
	uint32_t xfer_err_bits;
};

/**
 * struct i2c_msg_list - a list of I2C messages
 *
 * This is called i2c_rdwr_ioctl_data in Linux but the name does not seem
 * appropriate in U-Boot.
 *
 * @msg:	Pointer to i2c_msg array
 * @nmsgs:	Number of elements in the array
 */
struct i2c_msg_list {
	struct xI2cMsg *msgs;
	uint32_t nmsgs;
};

struct i2c_regs {
	u32 cfg_rdy;
	u32 cfg_i2c;
	u32 cfg_start;
	u32 cfg_bus;
	u32 tx_rd_addr;
	u32 tx_wr_addr;
	u32 rx_rd_addr;
	u32 rx_wr_addr;
	u32 cfg_tx;
	u32 cfg_rx;
	u32 reserved1;
	u32 reserved2;
	u32 cfg_irq_state;
	u32 cfg_irq_en;
	u32 cfg_shake;
};

struct meson_i2c {
	struct i2c_regs *regs;
	struct xI2cMsg *msg;	/* Current I2C message */
	uint32_t count;		/* Number of bytes in the current transfer */
	uint32_t pos;		/* Position of current transfer in message */
	uint32_t fifo_depth;
	uint32_t clock_frequency; /* i2c rate */
	uint32_t clkin_rate;
	uint32_t clk_base;
	uint32_t clk_offset;
	uint32_t i2c_transfer_num;
	volatile uint32_t slave_irq;
	volatile int32_t trans_done;
#ifdef SUPPORT_SLAVE_REC_ASYN
	uint32_t slave_rec_data_mode;
#endif
	i2cs_callback_t complete;
#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
	SemaphoreHandle_t xsem_i2c;
	SemaphoreHandle_t data_ready_xsem;
#endif
	uint32_t top_reset_reg;
	uint32_t reset_num;
	uint32_t already_init;
	uint32_t xfer_done_bits;
	uint32_t xfer_err_bits;
};

#if (configSUPPORT_DYNAMIC_ALLOCATION == 1)
//static SemaphoreHandle_t xsem_i2c;
#endif

void prvSetBitsLe32(uint32_t *reg, uint32_t set);
void prvClrBitsLe32(uint32_t *reg, uint32_t clr);
void prvClrSetBitsLe32(uint32_t *reg, uint32_t clr, uint32_t set);

int32_t xI2cPortInit(struct xI2cModule *i2c);
int32_t xI2cPortdeInit(struct xI2cModule *i2c);
int32_t xI2cSetBusSpeed(uint32_t speed, uint32_t module_id);
int32_t xI2cXfer(struct xI2cMsg *msg, uint32_t nmsgs, struct xI2cModule *i2c);
uint32_t xI2cTransferNum(struct xI2cModule *i2c);
//void test_en_irq(struct xI2cModule *i2c);
void xI2cReset(struct xI2cModule *i2c);
void xI2cJoinFifo(struct xI2cModule *i2c, uint32_t dir, uint32_t enable_flag);

#ifdef SUPPORT_SLAVE_REC_ASYN
void xI2cSetIrqGetDataMode(struct xI2cModule *i2c, size_t num);
#endif
void xi2cDumpReg(struct meson_i2c *i2c, const char func[23], int line);

int32_t xI2cMesonWrite(struct xI2cModule *i2c, uint32_t addr, uint8_t offset,
		       uint8_t *buffer, uint32_t len);
int32_t xI2cMesonRead(struct xI2cModule *i2c, uint32_t addr, uint8_t offset,
		      uint8_t *buffer, uint32_t len);
int xI2cMesonWrite16(struct xI2cModule *i2c, unsigned int addr, unsigned int offset,
			unsigned char *buffer, unsigned int len);
int xI2cMesonRead16(struct xI2cModule *i2c, unsigned int addr, unsigned int offset,
		       unsigned char *buffer, unsigned int len);

#endif	/* _I2C_V2_H_ */
