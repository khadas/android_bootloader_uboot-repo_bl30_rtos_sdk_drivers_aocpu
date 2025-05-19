/*
 * Copyright (c) 2021-2022 Amlogic, Inc. All rights reserved.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef __MAC_H__
#define __MAC_H__

#define MAC_ADDR_LEN		6

#ifdef __cplusplus
extern "C" {
#endif

void vMacGetHwAddr(uint8_t *hwaddr);
void vMacInit(void);
int xMacRecv(uint8_t **packetp);
int xMacFreePkt(uint8_t *packet);
void vMacSendTo(uint8_t *dst, uint8_t *src, uint16_t type, void *payload, int length);
void vMacSend(void *packet, int length);
void vMacDeinit(void);

#ifdef __cplusplus
}
#endif

#endif /* __MAC_H__ */
