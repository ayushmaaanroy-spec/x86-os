#ifndef KERNEL_TYPES_H
#define KERNEL_TYPES_H

/* stdint/stddef/stdbool are *freestanding* headers: the compiler provides them
 * itself, they declare no functions, and they need no C library behind them.
 * They are the only standard headers this kernel is allowed to include. */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef uint32_t paddr_t;   /* physical address */
typedef uint32_t vaddr_t;   /* virtual address (identity-mapped for now) */

#endif /* KERNEL_TYPES_H */
