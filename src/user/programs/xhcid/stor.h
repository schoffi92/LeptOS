#pragma once

#include <stdint.h>
#include <rat/usb.h>

/*
 * USB storage in xhcid: stor.c speaks Bulk-Only Transport and SCSI and
 * serves the units on "usb" (rat/usb.h); xhcid.c moves the bytes.
 */

/* ---- what xhcid.c gives stor.c (dev: the device's index) ---- */

/* One bulk transfer of len bytes (at most 16 KiB) at phys, IN or OUT;
   *moved: how many went. 0; -1 the endpoint stalled (cleared again);
   -2 it failed or timed out (after ms); -3 the device is gone. */
int xhc_bulk(int dev, int in, uint64_t phys, uint32_t len, uint32_t *moved, uint32_t ms);
/* Reset recovery: Bulk-Only Mass Storage Reset, both endpoints afresh. */
int xhc_bot_reset(int dev);
int xhc_max_lun(int dev);       /* the highest LUN: 0 for most devices */
const char *xhc_where(int dev); /* "port 5.1" */
int xhc_subclass(int dev);      /* 6 SCSI; 2, 5 ATAPI (12-byte commands) */

/* ---- what stor.c gives xhcid.c ---- */

void stor_attach(int dev);      /* a storage device was configured */
void stor_detach(int dev);      /* it is gone */

/* A call on "usb" (it replies itself, or later: USB_WATCH). */
#define STOR_CALL_MAX (sizeof(struct usb_request) + BLOCK_SCSI_CALL_MAX)
void stor_call(uint64_t client, uint32_t uid, const uint8_t *call, uint64_t len);
void stor_tick(void);           /* the main loop: answer a waiting USB_WATCH */
