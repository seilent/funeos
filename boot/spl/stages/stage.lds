OUTPUT_ARCH(mips)
ENTRY(stage)
SECTIONS
{
	. = 0x80001000;
	.text : {
		*(.head)
		*(.text*)
	}
}
