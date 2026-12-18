/*
 * Author: andip71, 01.09.2017
 *
 * Version 1.1.0
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 */

#ifndef _BOEFFLA_WL_BLOCKER_H
#define _BOEFFLA_WL_BLOCKER_H

#define BOEFFLA_WL_BLOCKER_VERSION	"1.1.0"

/* Conservative MSM8953 idle-spam defaults (Wi-Fi/BT/timerfd kept intact) */
#define LIST_WL_DEFAULT			"qcom_rx_wakelock;wlan_extscan_wl;IPA_WS;netmgr_wl"

#define LENGTH_LIST_WL			1024
#define LENGTH_LIST_WL_DEFAULT		256
#define LENGTH_LIST_WL_SEARCH		(LENGTH_LIST_WL + LENGTH_LIST_WL_DEFAULT + 5)

extern char list_wl_search[LENGTH_LIST_WL_SEARCH];
extern bool wl_blocker_active;
extern bool wl_blocker_debug;

#endif /* _BOEFFLA_WL_BLOCKER_H */
