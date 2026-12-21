# CRISP - Compiled RISP

Point of contact: Jackson Mowry

CRISP is a drop-in replacement for RISP that JIT compiles each network into
native code (x86-64, AArch64, RISC-V 64). It accepts RISP parameter files and
produces bit-for-bit identical results.

## Mirrored Charge Table

```c
// One copy of the table, mapped twice back to back
int fd = memfd_create("crisp_charge_table", 0);
ftruncate(fd, bytes);
uint8_t *base = mmap(NULL, 2 * bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
mmap(base,         bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
mmap(base + bytes, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);

// Before: wrap every synapse's destination row
cell = table + ((ts + delay) % rows) * row_stride + to;

// After: base[i] and base[bytes + i] are the same memory, so no wrap.
// row + delay * row_stride + to is a constant inlined into each instruction.
row  = table + (ts % rows) * row_stride;   // once per timestep
cell = row + delay * row_stride + to;      // per synapse: add [r11 + disp32], ax
```

## Performance

Simulation speedup over RISP (time per timestep, random networks):

| Network (neurons / fan-out) | x86-64 (Ryzen 9 7950X) | ARM (Cortex-A76) | RISC-V (SpacemiT X60) |
|-----------------------------|------------------------|------------------|-----------------------|
| 130 / 7                     | 29x                    | 10x              | 22x                   |
| 200 / 8                     | 30x                    | 10x              | 18x                   |
| 1000 / 16                   | 38x                    | 17x              | 56x                   |

End to end, training a digits classify network (10 EONS epochs, 4 threads,
same EONS/encoder/decoder settings everywhere):

| Platform                        | RISP    | CRISP  | Speedup |
|---------------------------------|---------|--------|---------|
| x86-64 (Ryzen 9 7950X)          | 14.8 s  | 1.9 s  | 7.8x    |
| x86-64 (i7-8650U)               | 47.5 s  | 6.1 s  | 7.8x    |
| ARM (Cortex-A76)                | 31.8 s  | 6.1 s  | 5.2x    |
| RISC-V (SpacemiT X60)           | 231.7 s | 25.8 s | 9.0x    |
