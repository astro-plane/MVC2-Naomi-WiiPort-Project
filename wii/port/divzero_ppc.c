/*
 * divzero_ppc.c  PowerPC's divw/divwu don't trap and give an undefined result for a zero divisor, so the fix is
 * at build time: divzero_as.py (run as gcc's assembler, -B) makes each one give 0, as SHC's code did.
 */

void host_divzero_install(void) {
}
