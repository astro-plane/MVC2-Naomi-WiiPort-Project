SECTIONS{ . = 0x10000; .text : {*(.text*)} .rodata : {*(.rodata*) *(.sdata2*) *(.sdata*)} .data : {*(.data*) *(.bss*) *(COMMON) *(.sbss*)} }
