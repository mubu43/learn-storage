/* ==========================================================================
 *  uart.h - minimal PL011 UART interface for the bare-metal bootloader.
 * ========================================================================== */
#ifndef UART_H_
#define UART_H_

#include <stdint.h>

/* Initialize the UART (QEMU 'virt' PL011 is already usable, but we set the
 * line up explicitly so the code is honest about what real hardware needs). */
void uart_init(void);

/* Blocking single-character and string output. */
void uart_putc(char c);
void uart_puts(const char *s);

/* Print a 64-bit value as hex ("0x...."), used for boot progress/telemetry. */
void uart_puthex(uint64_t value);

#endif /* UART_H_ */
