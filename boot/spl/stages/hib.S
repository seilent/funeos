#define RTC_BASE	0xb0003000
#define RTC_RTCCR	0x00
#define RTC_HCR		0x20
#define RTC_HWFCR	0x24
#define RTC_HRCR	0x28
#define RTC_HWCR	0x2c
#define RTC_HWRSR	0x30
#define RTC_WENR	0x3c
#define RTCCR_WRDY	0x80
#define RTCCR_SELEXC	0x02
#define RTCCR_RTCE	0x01
#define WENR_WEN	0x80000000
#define WENR_WENPAT	0xa55a
#define HWFCR_1000MS	((0x7ff * 1000 / 2000) << 5)
#define HRCR_125MS	(1 << 11)
#define HCR_PD		1
#define WAIT_LOOPS	0x100000

	.set	noreorder

	.macro	wait_set off, bit
	li	$t0, WAIT_LOOPS
	li	$t2, \bit
1:
	lw	$t1, \off($s0)
	and	$t1, $t1, $t2
	bnez	$t1, 2f
	addiu	$t0, $t0, -1
	bnez	$t0, 1b
	nop
	b	halt
	nop
2:
	.endm

	.text
	.globl	stage
stage:
	li	$s0, RTC_BASE
	wait_set RTC_RTCCR, RTCCR_WRDY
	lw	$t1, RTC_RTCCR($s0)
	andi	$t1, $t1, RTCCR_SELEXC
	bnez	$t1, halt
	nop
	li	$a0, RTC_HWFCR
	li	$a1, HWFCR_1000MS
	bal	rtc_write
	nop
	li	$a0, RTC_HRCR
	li	$a1, HRCR_125MS
	bal	rtc_write
	nop
	li	$a0, RTC_HWRSR
	move	$a1, $zero
	bal	rtc_write
	nop
	li	$a0, RTC_HWCR
	move	$a1, $zero
	bal	rtc_write
	nop
	wait_set RTC_RTCCR, RTCCR_WRDY
	lw	$a1, RTC_RTCCR($s0)
	ori	$a1, $a1, RTCCR_RTCE
	li	$a0, RTC_RTCCR
	bal	rtc_write
	nop
	li	$a0, RTC_HCR
	li	$a1, HCR_PD
	bal	rtc_write
	nop
halt:
	b	halt
	nop

rtc_write:
	wait_set RTC_RTCCR, RTCCR_WRDY
	li	$t1, WENR_WENPAT
	sw	$t1, RTC_WENR($s0)
	wait_set RTC_WENR, WENR_WEN
	wait_set RTC_RTCCR, RTCCR_WRDY
	addu	$t3, $s0, $a0
	sw	$a1, 0($t3)
	wait_set RTC_RTCCR, RTCCR_WRDY
	jr	$ra
	nop
