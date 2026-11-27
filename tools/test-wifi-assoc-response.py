#!/usr/bin/env python3
"""Check response ownership for NEW_STATION versus userspace-SME events."""
from pathlib import Path
import subprocess
import tempfile
import sys

root = Path(__file__).resolve().parents[1]
source = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'overlay/drivers/net/wireless/realtek/g6_wifi_driver/core/rtw_mlme_ext.c'
text = source.read_text()
start = text.index('static inline u8 issue_assoc_rsp_by_driver(')
end = text.index('#endif /* CONFIG_IOCTL_CFG80211 */', start)
functions = text[start:end]
shim = '''
#include <assert.h>
typedef unsigned char u8;
#define ASSOC_REQ_HAS_PMKID 1U
#define ASSOC_REQ_DEFAULT_VALUE 0U
struct sta_info {unsigned process_assoc_req_by_hapd;};
'''
checks = '''
int main(void) {
 for (unsigned flags=0;flags<8;flags++) {
  struct sta_info s={flags};
  unsigned driver = DRIVER_SME ? !(flags & ~1U) : !flags;
  assert(issue_assoc_rsp_by_driver(&s)==driver);
  assert(send_assoc_rsp_by_hostapd(&s)==!driver);
  assert(s.process_assoc_req_by_hapd==ASSOC_REQ_DEFAULT_VALUE);
 }
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='assoc-response-') as tmp:
    c = Path(tmp) / 'test.c'; binary = Path(tmp) / 'test'
    c.write_text(shim + functions + checks)
    for defines in (['-DRTW_USE_CFG80211_STA_EVENT', '-DDRIVER_SME=1'],
                    ['-DCOMPAT_KERNEL_RELEASE', '-DDRIVER_SME=1'], ['-DDRIVER_SME=0']):
        subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        *defines, str(c), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
print('PASS: cached PMKID response ownership, normal association, FT/OWE flags, legacy SME, flag reset')
