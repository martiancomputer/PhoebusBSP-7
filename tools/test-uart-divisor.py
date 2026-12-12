#!/usr/bin/env python3
"""Compile and exercise the actual RTL9607C 8250 divisor callback."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'overlay/drivers/tty/serial/8250/8250_of.c').read_text()
function = re.search(r'static unsigned int rtl9607c_get_divisor\(.*?\n}', source, re.S).group()
# Compile the production function with only its kernel arithmetic helpers stubbed.
program = '''#include <stdint.h>
#include <stdio.h>
typedef uint64_t u64;
struct uart_port { unsigned int uartclk; };
#define DIV_ROUND_CLOSEST_ULL(n, d) (((n) + (d) / 2) / (d))
#define clamp_val(v, lo, hi) ((v) < (lo) ? (lo) : ((v) > (hi) ? (hi) : (v)))
''' + function + '''
int main(void) {
    struct uart_port port = {200000000};
    unsigned int rates[] = {9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 0, 1, 5000000, 4294967295U};
    for (unsigned int i = 0; i < sizeof(rates)/sizeof(rates[0]); i++) {
        unsigned int frac = 99;
        unsigned int div = rtl9607c_get_divisor(&port, rates[i], &frac);
        printf("%u %u %u\\n", rates[i], div, frac);
    }
}
'''
with tempfile.TemporaryDirectory() as directory:
    src = Path(directory) / 'test.c'
    exe = Path(directory) / 'test'
    src.write_text(program)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(src), '-o', str(exe)], check=True)
    rows = [tuple(map(int, row.split())) for row in subprocess.check_output([str(exe)], text=True).splitlines()]
for baud, divisor, frac in rows:
    assert frac == 0
    if baud in (0, 5000000, 4294967295):
        assert divisor == 1
    elif baud == 1:
        assert divisor == 65535
    else:
        actual = 200000000 / (16 * divisor + 24)
        error = abs(actual / baud - 1)
        assert error < 0.02, (baud, divisor, actual, error)
        if baud == 115200:
            assert divisor == 107
        if baud == 921600:
            assert divisor == 12
        print(f'{baud}: divisor {divisor}, actual {actual:.2f}, error {error:.3%}')
# Other generic UARTs must not receive the board-specific callback.
assert re.search(r'if \(of_device_is_compatible\(np, "realtek,rtl9607c-uart"\)\)\s+port->get_divisor = rtl9607c_get_divisor;', source)
dts = (root / 'overlay/arch/mips/boot/dts/realtek/rtl9607c_soc.dtsi').read_text()
uart0 = dts.split('uart0: serial@18002000 {', 1)[1].split('};', 1)[0]
assert 'compatible = "realtek,rtl9607c-uart", "ns16550a";' in uart0
assert 'clock-frequency = <200000000>;' in uart0
print('PASS: divisor callback, physical clock, compatible gating and arithmetic boundaries')
