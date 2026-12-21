// Interface to the QubeVM boot screen and setup utility.
//
// Copyright (C) 2026  NixelTech
// Copyright (C) 2026  Rhn
//
// This file may be distributed under the terms of the GNU LGPLv3 license.

#ifndef __QUBE_UI_H
#define __QUBE_UI_H

#include "types.h"
#include "qube_version.h" // QUBE_VERSION

#define QUBE_BIOS_VERSION_STR "QubeVM BIOS v" QUBE_VERSION

#define QUBE_MAX_BOOT_ITEMS 16

struct qube_boot_item {
    int type;
    int is_usb;
    const char *desc;
    void *handle;
};

int qube_get_boot_items(struct qube_boot_item *out, int max);
void qube_promote_boot_item(void *handle);
void qube_swap_boot_items(int idx_a, int idx_b);
void qube_promote_usb_items(void);
int qube_first_hd_is_usb(void);

void qube_mouse_byte(u8 data);
void qube_mouse_start(u16 max_w, u16 max_h);
void qube_mouse_stop(void);
void qube_mouse_set_speed(u8 speed);
void qube_mouse_state(int *x, int *y, int *btn, int *dirty);

int qube_interactive_boot(int menutime, int *boot_retry_time, int *check_floppy_sig);
int qube_gfx_is_active(void);
int qube_is_ru(void);
void qube_boot_stage(const char *msg, int filled_blocks);
void qube_boot_progress(int filled_blocks);
void qube_boot_error(const char *msg, int filled_blocks);
void qube_boot_noboot(int retry_time_ms, int offer_network);
int qube_confirm_network_boot(void);
void qube_network_starting(void);
void qube_resume_after_network(void);
void qube_boot_finish_and_exit(void);
void qube_gfx_exit(void);

#endif
