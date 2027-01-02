SECTIONS {
	.tu_data : {
		__tu_data_start = .;
		wlobj/wl.o(.data .data.rel .data.rel.local .sdata)
		wlobj/term.o(.data .data.rel .data.rel.local .sdata)
		wlobj/graphics.o(.data .data.rel .data.rel.local .sdata)
		wlobj/hot.o(.data .data.rel .data.rel.local .sdata)
		__tu_data_end = .;
	}
	.tu_bss (NOLOAD) : {
		__tu_bss_start = .;
		wlobj/wl.o(.bss .sbss)
		wlobj/term.o(.bss .sbss)
		wlobj/graphics.o(.bss .sbss)
		wlobj/hot.o(.bss .sbss)
		__tu_bss_end = .;
	}
} INSERT AFTER .bss;

ASSERT(__tu_data_end > __tu_data_start,
	"underterm.ld: .tu_data is empty; need -fno-lto -fno-data-sections")
ASSERT(__tu_bss_end > __tu_bss_start,
	"underterm.ld: .tu_bss is empty; need -fno-lto -fno-data-sections")
