#define CPM_CLKGR0		0xb0000020
#define CLKGR0_TCU		(1 << 18)
#define TCU_TSCR		0xb000203c
#define WDT_TDR			0xb0002000
#define WDT_TCER		0xb0002004
#define WDT_TCNT		0xb0002008
#define WDT_TCSR		0xb000200c
#define TSCR_WDTSC		(1 << 16)
#define TCSR_PRESCALE_64	(3 << 3)
#define TCSR_RTC_EN		(1 << 1)
#define TCSR_CLRZ		(1 << 10)
#define TCER_TCEN		1
#define RTC_FREQ		32768
#define WDT_DIV			64
#define RESET_DELAY_MS		4

	.set	noreorder
	.text
	.globl	stage
stage:
	li	$t0, CPM_CLKGR0
	lw	$t1, 0($t0)
	li	$t2, ~CLKGR0_TCU
	and	$t1, $t1, $t2
	sw	$t1, 0($t0)
	li	$t0, TCU_TSCR
	li	$t1, TSCR_WDTSC
	sw	$t1, 0($t0)
	li	$t0, WDT_TCNT
	sw	$zero, 0($t0)
	li	$t0, WDT_TDR
	li	$t1, RTC_FREQ / WDT_DIV * RESET_DELAY_MS / 1000
	sw	$t1, 0($t0)
	li	$t0, WDT_TCSR
	li	$t1, TCSR_PRESCALE_64 | TCSR_RTC_EN | TCSR_CLRZ
	sw	$t1, 0($t0)
	li	$t0, WDT_TCER
	sw	$zero, 0($t0)
	li	$t1, TCER_TCEN
	sw	$t1, 0($t0)
1:
	b	1b
	nop
