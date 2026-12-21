// Centralized theme, layout, and timing configuration for QubeVM BIOS.
//
// Copyright (C) 2026 NixelTech
// Copyright (C) 2026 Rhn
//
// This file may be distributed under the terms of the GNU LGPLv3 license.

#ifndef __QUBE_CONFIG_H
#define __QUBE_CONFIG_H

// Branding and version
#define QUBE_VERSION "1.1"
#define QUBE_BIOS_VERSION_STR "QubeVM BIOS v" QUBE_VERSION

// Splash and progress bar layout
#define QUBE_BAR_BLOCKS 12
#define QUBE_BAR_W 288
#define QUBE_BAR_H 12
#define QUBE_LOGO_Y_OFFSET (-60) // vertical offset from screen center
#define QUBE_STATUS_GAP_Y 34 // gap between cube bottom and status text
#define QUBE_FOOTER_MARGIN_Y 26 // distance from bottom edge to footer row
#define QUBE_HINT_PAD_X 16 // horizontal margin for F2 and Esc pills

// Splash fade and timing
#define QUBE_FADE_STEPS 6
#define QUBE_FADE_STEP_MS 28
#define QUBE_BAR_STEP_MS 32
#define QUBE_ERROR_HOLD_MS 500
#define QUBE_DEFAULT_TIMEOUT_MS 2500
#define QUBE_DEFAULT_RETRY_MS 60000

// Cube logo gradient and face shading
#define QUBE_CUBE_TOP_R 185 // #b9c3ff (0%)
#define QUBE_CUBE_TOP_G 195
#define QUBE_CUBE_TOP_B 255

#define QUBE_CUBE_MID_R 118 // #7684d8 (55%)
#define QUBE_CUBE_MID_G 132
#define QUBE_CUBE_MID_B 216

#define QUBE_CUBE_BOT_R 55 // #37448f (100%)
#define QUBE_CUBE_BOT_G 68
#define QUBE_CUBE_BOT_B 143

#define QUBE_CUBE_LEFT_SHADE 80 // 20% black overlay leaves 80% base
#define QUBE_CUBE_RIGHT_BASE 78 // 22% tint overlay leaves 78% base
#define QUBE_CUBE_RIGHT_TINT_W 22
#define QUBE_CUBE_RIGHT_TINT_R 228 // #e4b9e5
#define QUBE_CUBE_RIGHT_TINT_G 185
#define QUBE_CUBE_RIGHT_TINT_B 229

// Theme colors (0xRRGGBB)
#define COL_BLACK 0x000000
#define COL_WHITE 0xF8FAFC
#define COL_SILVER 0xCBD5E1
#define COL_MUTED 0x64748B
#define COL_CYAN 0x38BDF8
#define COL_LAVENDER 0x818CF8
#define COL_BAR_EMPTY 0x1E2536
#define COL_BAR_FILL 0x7684D8
#define COL_ERR_RED 0xFB7185
#define COL_OK_GREEN 0x34D399
#define COL_WARN_AMBER 0xFBBF24

#define COL_BG_DARK 0x090B10
#define COL_HDR_BG 0x10141F
#define COL_PANEL_BG 0x141926
#define COL_CARD_BG 0x181F2E
#define COL_HELP_BG 0x101520
#define COL_BORDER 0x252E42
#define COL_TAB_ACTIVE 0x1C2538
#define COL_SEL_BG 0x1E3A5F
#define COL_FOOTER_BG 0x0D111A

#endif // qube_config.h
