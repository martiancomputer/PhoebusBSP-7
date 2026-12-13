// SPDX-License-Identifier: GPL-2.0-only
#ifndef RTW_TX_POOL_H
#define RTW_TX_POOL_H

#ifndef CONFIG_DYN_ALLOC_XMITFRAME
int rtw_prepare_tx_pool(_adapter *adapter);
void rtw_release_idle_tx_pool(_adapter *adapter);
#endif

#endif
