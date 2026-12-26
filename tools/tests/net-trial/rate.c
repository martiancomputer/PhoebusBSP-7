/* Host fixture. This tests the aggregation selector, not firmware rate control.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef uint8_t u8;
typedef uint16_t u16;
enum { TRAFFIC_MODE_UNKNOWN, TRAFFIC_MODE_TX, TRAFFIC_MODE_RX };
typedef struct {
  int is5g;
  struct {
    struct {
      unsigned amsdu_tp_thresh, txbf_mu, txbf_mu_amsdu;
    } wifi_mib;
  } registrypriv;
} _adapter;
struct sta_info {
  u16 cur_tx_data_rate;
  int nss, traffic_mode, smooth_traffic_mode, txsc_amsdu_max;
  struct {
    unsigned tx_tp_kbits, tx_retry_recent_total_pkts,
        tx_retry_recent_retry_pkts;
  } sta_stats;
};
#define WIFI_ROLE_IS_ON_5G(a) ((a)->is5g)
#define rtw_get_sta_tx_nss(a, s) ((s)->nss)
#include "rate-source.h"
int main(void) {
  _adapter a = {.is5g = 1, .registrypriv.wifi_mib.amsdu_tp_thresh = 25};
  struct sta_info s = {.cur_tx_data_rate = RTW_DATA_RATE_VHT_NSS1_MCS8,
                       .nss = 2,
                       .traffic_mode = TRAFFIC_MODE_TX,
                       .smooth_traffic_mode = TRAFFIC_MODE_TX,
                       .txsc_amsdu_max = 5,
                       .sta_stats = {100 << 10, 100, 1}};
  assert(sta_amsdu_num_by_rate(&a, &s) == 1);
  s.sta_stats.tx_retry_recent_retry_pkts = 6;
  assert(sta_amsdu_num_by_rate(&a, &s) == 0);
  s.sta_stats.tx_retry_recent_retry_pkts = 0;
  s.sta_stats.tx_retry_recent_total_pkts = 99;
  assert(sta_amsdu_num_by_rate(&a, &s) == 0);
  s.sta_stats.tx_retry_recent_total_pkts = 100;
  s.cur_tx_data_rate = RTW_DATA_RATE_HE_NSS2_MCS4;
  assert(sta_amsdu_num_by_rate(&a, &s) == 1);
  s.txsc_amsdu_max = 2;
  assert(sta_amsdu_num_by_rate(&a, &s) == 0);
  s.txsc_amsdu_max = 5;
  s.sta_stats.tx_tp_kbits = 24 << 10;
  assert(sta_amsdu_num_by_rate(&a, &s) == 0);
  s.sta_stats.tx_tp_kbits = 100 << 10;
  a.is5g = 0;
  assert(sta_amsdu_num_by_rate(&a, &s) == 0);
  a.is5g = 1;
  s.cur_tx_data_rate = RTW_DATA_RATE_HE_NSS2_MCS2;
  assert(sta_amsdu_num_by_rate(&a, &s) == 0);
  s.cur_tx_data_rate = RTW_DATA_RATE_VHT_NSS2_MCS9;
  assert(sta_amsdu_num_by_rate(&a, &s) == 2);
  s.cur_tx_data_rate = RTW_DATA_RATE_VHT_NSS1_MCS9;
  s.nss = 1;
  assert(sta_amsdu_num_by_rate(&a, &s) == 2);
  puts("PASS mixed VHT/HE rate selection and fallback guards");
}
