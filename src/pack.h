#ifndef PACK_H
#define PACK_H
#include <windows.h>

typedef unsigned __int64 U64;

#define PACK_OK        0
#define PACK_CANCELLED 1
#define PACK_NOMEM     2

/* Called regularly; return nonzero to cancel. */
typedef int (*PACK_TICK)(DWORD bins, DWORD lowerBound);

/*
 * Distributes n files over as few media as possible.
 *   sz[]  - sizes in clusters, SORTED DESCENDING, each <= cap
 *   en[]  - directory entries (>= 1), each <= entCap
 *   bin[] - result: medium number from 0
 *   lb    - lower bound: fewer media are provably impossible
 */
int pack_run(DWORD n, const DWORD *sz, const DWORD *en, DWORD cap, DWORD entCap,
             DWORD maxMs, DWORD *bin, DWORD *bins, DWORD *lb, PACK_TICK tick);

void *mem_alloc(DWORD count, DWORD size);   /* zeroed; NULL on failure */
void  mem_free(void *p);

#endif
