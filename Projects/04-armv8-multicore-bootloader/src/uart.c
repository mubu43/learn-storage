/* ==========================================================================
 *  uart.c - PL011 UART driver for the QEMU 'virt' machine.
 *
 *  The 'virt' machine maps a PrimeCell PL011 UART at 0x0900_0000. Because there
 *  is no MMU set up yet, this is a raw physical-address MMIO access: we cast the
 *  address to a volatile pointer and read/write registers directly. This is the
 *  most primitive form of a device driver -- exactly what a first-stage boot
 *  loader has to do before any OS abstractions exist.
 * ========================================================================== */
#include "uart.h"

/* PL011 register block base on QEMU 'virt'. */
#define UART0_BASE   0x09000000UL

/* Register offsets (from the ARM PL011 TRM). */
#define UART_DR      0x00   /* Data Register           */
#define UART_FR      0x18   /* Flag Register           */
#define UART_IBRD    0x24   /* Integer Baud Rate Div   */
#define UART_FBRD    0x28   /* Fractional Baud Rate Div*/
#define UART_LCRH    0x2C   /* Line Control            */
#define UART_CR      0x30   /* Control                 */

/* Flag Register bits. */
#define FR_TXFF      (1 << 5)   /* Transmit FIFO full  */

/* Line Control bits. */
#define LCRH_FEN     (1 << 4)   /* Enable FIFOs        */
#define LCRH_WLEN_8  (3 << 5)   /* 8-bit words         */

/* Control Register bits. */
#define CR_UARTEN    (1 << 0)   /* UART enable         */
#define CR_TXE       (1 << 8)   /* Transmit enable     */
#define CR_RXE       (1 << 9)   /* Receive enable      */

/* Helper: access a UART register as a 32-bit MMIO location. */
static inline volatile uint32_t *reg(uint32_t off) {
    return (volatile uint32_t *)(UART0_BASE + off);
}

void uart_init(void) {
    /* Disable the UART while we reconfigure it. */
    *reg(UART_CR) = 0;

    /* 8N1, FIFOs enabled. (Baud divisors are nominal; QEMU ignores exact
       timing but real hardware needs IBRD/FBRD for the target baud rate.) */
    *reg(UART_IBRD) = 13;             /* ~115200 @ 24 MHz reference clock */
    *reg(UART_FBRD) = 1;
    *reg(UART_LCRH) = LCRH_FEN | LCRH_WLEN_8;

    /* Enable UART, TX and RX. */
    *reg(UART_CR) = CR_UARTEN | CR_TXE | CR_RXE;
}

void uart_putc(char c) {
    /* Wait until the transmit FIFO has room. */
    while (*reg(UART_FR) & FR_TXFF) {
        /* busy-wait */
    }
    *reg(UART_DR) = (uint32_t)c;
}

void uart_puts(const char *s) {
    while (*s) {
        if (*s == '\n') {
            uart_putc('\r');   /* CRLF for terminals */
        }
        uart_putc(*s++);
    }
}

void uart_puthex(uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    uart_puts("0x");
    for (int shift = 60; shift >= 0; shift -= 4) {
        uart_putc(digits[(value >> shift) & 0xF]);
    }
}
