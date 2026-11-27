Emulator check of wii/port/coro_ppc.c and divzero_as.py (needs clang, ld.lld, llvm-objcopy, Python unicorn).
Build test.c + coro_ppc.c for powerpc-unknown-eabi (-ffreestanding), run the assembly of test.c through
divzero_as.fix(), link with link.ld to t.elf/t.bin, then run_unicorn.py in the same folder.
Result: coroutine switches keep int and double state; divw/divwu by 0 give 0.
