#ifndef KERNEL_ALLOC_FLAGS_H
#define KERNEL_ALLOC_FLAGS_H

#define ALLOC_FLAG_ATOMIC    0x01 // do not sleep nor evict
#define ALLOC_FLAG_OOM       0x02 // trigger OOM if cannot allocate memory
#define ALLOC_FLAG_EMERGENCY 0x04 // use emegency pages
#define ALLOC_FLAG_RESERVE   0x08 // use reserved objects
#define ALLOC_FLAG_FAST_FIT  0x10
#define ALLOC_FLAG_BEST_FIT  0x20
#define ALLOC_FLAG_NEXT_FIT  0x40
#define ALLOC_FLAG_FITS      0x70

#endif
