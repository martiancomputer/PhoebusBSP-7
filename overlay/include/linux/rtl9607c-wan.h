/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_RTL9607C_WAN_H
#define _LINUX_RTL9607C_WAN_H

/* The switch owns SDS0 and synchronizes the external WAN port on open. */
void rtl9607c_wan_link_open(void);

#endif
