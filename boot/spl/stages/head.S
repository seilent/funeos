#define PPB	(64 / 32)
#define BPP	((2048 + 64) / 1024)

	.section .head, "ax"
	.word	0x03040506
	.word	0x55aa5502
	.word	(PPB << 16) | (BPP << 24)
	.word	0
	.space	512 - 16, 0
	.space	1536, 0
