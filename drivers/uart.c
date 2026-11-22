#include "uart.h"
#include "ringbuf.h"
#include <stdint.h>

/* ------------------------------------------------------------------ */
/*  Register map                                                        */
/* ------------------------------------------------------------------ */
#define UART0_BASE   0x4000C000UL

#define UART0_DR     (*(volatile uint32_t *)(UART0_BASE + 0x000))
#define UART0_FR     (*(volatile uint32_t *)(UART0_BASE + 0x018))
#define UART0_IBRD   (*(volatile uint32_t *)(UART0_BASE + 0x024))
#define UART0_FBRD   (*(volatile uint32_t *)(UART0_BASE + 0x028))
#define UART0_LCRH   (*(volatile uint32_t *)(UART0_BASE + 0x02C))
#define UART0_CTL    (*(volatile uint32_t *)(UART0_BASE + 0x030))

/* ------------------------------------------------------------------ */
/*  Additional registers for interrupt-driven operation                 */
/* ------------------------------------------------------------------ */
#define UART0_IFLS   (*(volatile uint32_t *)(UART0_BASE + 0x038))
#define UART0_IMSC   (*(volatile uint32_t *)(UART0_BASE + 0x03C))
#define UART0_MIS    (*(volatile uint32_t *)(UART0_BASE + 0x044))
#define UART0_ICR    (*(volatile uint32_t *)(UART0_BASE + 0x048))

/* Flag register bits */
#define UARTFR_TXFF  (1u << 5)   /* TX FIFO full  */
#define UARTFR_RXFE  (1u << 4)   /* RX FIFO empty */

/* LCRH bits */
#define UARTLCRH_WLEN_8  (0x3u << 5)  /* 8-bit word length */
#define UARTLCRH_FEN     (1u   << 4)  /* enable FIFOs      */

/* CTL bits */
#define UARTCTL_UARTEN   (1u << 0)
#define UARTCTL_TXE      (1u << 8)
#define UARTCTL_RXE      (1u << 9)

#define UART_IMSC_RXIM  (1u << 4)   /* RX interrupt mask */
#define UART_IMSC_TXIM  (1u << 5)   /* TX interrupt mask */
#define UART_MIS_RXMIS  (1u << 4)
#define UART_MIS_TXMIS  (1u << 5)

/* NVIC registers (Cortex-M3 standard) */
#define NVIC_ISER0   (*(volatile uint32_t *)0xE000E100UL)   /* enable set 0 */
#define UART0_IRQn   5u    /* UART0 is IRQ 5 → bit 5 of ISER0 */

/* ------------------------------------------------------------------ */
/*  Ring buffers: 64 bytes TX, 64 bytes RX                             */
/* ------------------------------------------------------------------ */
#if 0
static uint8_t   tx_storage[64];
static uint8_t   rx_storage[64];
#endif
static ringbuf_t tx_rb;
static ringbuf_t rx_rb;

#if 1
// polled
void uart0_init(void)
{
    /* 1. Disable UART during configuration */
    UART0_CTL = 0;

    /* 2. Set baud rate: 12 MHz / (16 * 115200) = 6.510...
          IBRD = 6, FBRD = round(0.510... * 64) = 33 */
    UART0_IBRD = 6;
    UART0_FBRD = 33;

    /* 3. 8-bit, no parity, 1 stop bit, enable FIFOs */
    UART0_LCRH = UARTLCRH_WLEN_8 | UARTLCRH_FEN;

    /* 4. Enable UART, TX, and RX */
    UART0_CTL = UARTCTL_UARTEN | UARTCTL_TXE | UARTCTL_RXE;
}
#endif

#if 0
// Interrupt-driven
void uart0_init(void)
{
    UART0_CTL = 0;

    UART0_IBRD = 6;
    UART0_FBRD = 33;
    UART0_LCRH = UARTLCRH_WLEN_8 | UARTLCRH_FEN;

    /* Init ring buffers */
    rb_init(&tx_rb, tx_storage, sizeof(tx_storage));
    rb_init(&rx_rb, rx_storage, sizeof(rx_storage));

    /* Trigger TX interrupt when TX FIFO ≤ 1/8 full (nearly empty),
       trigger RX interrupt when RX FIFO ≥ 1/8 full (even one byte). */
    UART0_IFLS = 0x00;   /* TX trigger: 1/8 full; RX trigger: 1/8 full */

    /* Enable RX interrupt only for now.
       TX interrupt will be enabled when we put something in the TX buffer. */
    UART0_IMSC = UART_IMSC_RXIM;

    UART0_CTL = UARTCTL_UARTEN | UARTCTL_TXE | UARTCTL_RXE;

    /* Enable UART0 IRQ in NVIC */
    NVIC_ISER0 = (1u << UART0_IRQn);
}
#endif


void uart0_putc_polled(char c)
{
    /* Spin until TX FIFO has space */
    while (UART0_FR & UARTFR_TXFF) { /* busy-wait */ }
    UART0_DR = (uint32_t)c;
}

void uart0_puts_polled(const char *s)
{
    while (*s) {
        uart0_putc_polled(*s++);
    }
}

int uart0_putc(char c)
{
    /*
     * Enqueue byte into TX ring buffer.
     * Disable UART TX interrupt around the rb_put to avoid
     * a race where the ISR drains the buffer between our
     * "not full" check and the actual put.
     */
    UART0_IMSC &= ~UART_IMSC_TXIM;      /* mask TX interrupt */
    int rc = rb_put(&tx_rb, (uint8_t)c);

    if(rc != 0) {// buffer full
        UART0_IMSC |= UART_IMSC_TXIM;       /* unmask TX interrupt — this will fire */
        return rc;
    }

    if (!(UART0_IMSC & UART_IMSC_TXIM)) {
        uint8_t byte;
        if (rb_get(&tx_rb, &byte) == 0) {
            UART0_DR = (uint32_t)byte;
        }
    }
    UART0_IMSC |= UART_IMSC_TXIM;       /* Unmask TX interrupt for remaining bytes */
    return 0;
}

int uart0_getc(char *c)
{
    /*
     * Dequeue byte from RX ring buffer.
     * Disable UART RX interrupt around rb_get to avoid race.
     */
    UART0_IMSC &= ~UART_IMSC_RXIM;
    int rc = rb_get(&rx_rb, (uint8_t *)c);
    UART0_IMSC |= UART_IMSC_RXIM;
    return rc;
}

void UART0_IRQHandler(void)
{
    uint32_t mis = UART0_MIS;

    /* ---- RX: drain hardware FIFO into rx_rb ---- */
    if (mis & UART_MIS_RXMIS) {
        UART0_ICR = UART_MIS_RXMIS;          /* clear interrupt */
        while (!(UART0_FR & UARTFR_RXFE)) {
            uint8_t byte = (uint8_t)(UART0_DR & 0xFFu);
            rb_put(&rx_rb, byte);             /* drop if full — OK for now */
        }
    }

    /* ---- TX: feed hardware FIFO from tx_rb ---- */
    if (mis & UART_MIS_TXMIS) {
        UART0_ICR = UART_MIS_TXMIS;
        /* Fill TX FIFO until full or buffer empty */
        while (!(UART0_FR & UARTFR_TXFF)) {
            uint8_t byte;
            if (rb_get(&tx_rb, &byte) != 0) {
                /* TX buffer empty: disable TX interrupt so we don't
                   keep firing with nothing to send */
                UART0_IMSC &= ~UART_IMSC_TXIM;
                break;
            }
            UART0_DR = byte;
        }
    }
}