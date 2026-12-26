/*
 * Packing files onto media (bin packing with two constraints:
 * space in clusters and number of root directory entries).
 *
 *  1. Martello-Toth lower bound - lets us prove optimality,
 *  2. First Fit Decreasing on a segment tree - a quick start,
 *     plus a balanced variant for when the directory limit matters,
 *  3. Minimum Bin Slack - fill each medium as close to full as possible,
 *  4. local search: unpack a few media and repack them.
 *
 * Steps 3-4 run only while the result is still above
 * the lower bound. No floating point (386SX etc.).
 */
#include "pack.h"

#define MAXK 5

static const DWORD *SZ, *EN;
static DWORD g_seed;

static DWORD rnd(DWORD m)
{
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 8) % m;
}

/* ---------- lower bound ---------- */

/* first index with sz[i] <= v (sz descending) */
static DWORD first_le(DWORD n, U64 v)
{
    DWORD lo = 0, hi = n;
    while (lo < hi) {
        DWORD mid = lo + (hi - lo) / 2;
        if (SZ[mid] <= v) hi = mid; else lo = mid + 1;
    }
    return lo;
}

static DWORD lower_bound(DWORD n, DWORD cap, DWORD entCap, const U64 *pre)
{
    DWORD best, i, half;
    U64 ents = 0;

    best = (DWORD)((pre[n] + cap - 1) / cap);
    for (i = 0; i < n; i++) ents += EN[i];
    i = (DWORD)((ents + entCap - 1) / entCap);
    if (i > best) best = i;
    if (best == 0) best = 1;

    half = first_le(n, cap / 2);            /* [0,half) are files > cap/2 */
    if (half > best) best = half;
    for (i = half; i < n; i++) {            /* threshold = SZ[i] */
        DWORD big, l;
        U64 freeJ2, sumJ3;
        if (i + 1 < n && SZ[i + 1] == SZ[i]) continue;
        big = first_le(n, (U64)cap - SZ[i]); /* too big to share a medium */
        if (big > half) big = half;
        freeJ2 = (U64)(half - big) * cap - (pre[half] - pre[big]);
        sumJ3 = pre[i + 1] - pre[half];
        l = half;
        if (sumJ3 > freeJ2) l += (DWORD)((sumJ3 - freeJ2 + cap - 1) / cap);
        if (l > best) best = l;
    }
    return best;
}

/* ---------- First Fit Decreasing ---------- */

static DWORD *tR, *tE, tSize;

static DWORD ff_find(DWORD node, DWORD s, DWORD e)
{
    DWORD r;
    if (tR[node] < s || tE[node] < e) return 0;
    if (node >= tSize) return node;
    r = ff_find(node * 2, s, e);
    return r ? r : ff_find(node * 2 + 1, s, e);
}

static int ffd(DWORD n, DWORD cap, DWORD entCap, DWORD *bin, DWORD *bins)
{
    DWORD i, nb = 0;
    for (tSize = 1; tSize < n; tSize *= 2) ;
    tR = (DWORD *)mem_alloc(tSize * 2, sizeof(DWORD));
    tE = (DWORD *)mem_alloc(tSize * 2, sizeof(DWORD));
    if (!tR || !tE) { mem_free(tR); mem_free(tE); return PACK_NOMEM; }
    for (i = 1; i < tSize * 2; i++) { tR[i] = cap; tE[i] = entCap; }
    for (i = 0; i < n; i++) {
        DWORD v = ff_find(1, SZ[i], EN[i]);
        bin[i] = v - tSize;
        if (bin[i] + 1 > nb) nb = bin[i] + 1;
        tR[v] -= SZ[i];
        tE[v] -= EN[i];
        for (v /= 2; v; v /= 2) {
            tR[v] = tR[2 * v] > tR[2 * v + 1] ? tR[2 * v] : tR[2 * v + 1];
            tE[v] = tE[2 * v] > tE[2 * v + 1] ? tE[2 * v] : tE[2 * v + 1];
        }
    }
    mem_free(tR);
    mem_free(tE);
    *bins = nb;
    return PACK_OK;
}

/* ---------- Minimum Bin Slack ---------- */

/*
 * Finds a subset of c[0..m) that leaves the least free space.
 * c[0] (the largest) is always used. out[] gets ascending positions in c[].
 * Iterative, because one medium may hold thousands of files.
 */
static DWORD mbs(const DWORD *c, DWORD m, DWORD rem, DWORD ent,
                 DWORD limit, DWORD *st, DWORD *out)
{
    DWORD sp = 0, i = 0, nodes = 0, bestRem = 0xFFFFFFFF, bestN = 0, j;
    for (;;) {
        if (ent == 0) i = m;
        if (i < m && SZ[c[i]] > rem) {
            DWORD lo = i, hi = m;
            while (lo < hi) {
                DWORD mid = lo + (hi - lo) / 2;
                if (SZ[c[mid]] <= rem) hi = mid; else lo = mid + 1;
            }
            i = lo;
        }
        while (i < m && EN[c[i]] > ent) i++;
        if (i < m) {
            st[sp++] = i;
            rem -= SZ[c[i]];
            ent -= EN[c[i]];
            i++;
            nodes++;
            continue;
        }
        if (rem < bestRem) {
            for (j = 0; j < sp; j++) out[j] = st[j];
            bestRem = rem;
            bestN = sp;
        }
        if (rem == 0 || nodes >= limit || sp <= 1) break;
        j = st[--sp];
        rem += SZ[c[j]];
        ent += EN[c[j]];
        for (i = j + 1; i < m && SZ[c[i]] == SZ[c[j]] && EN[c[i]] == EN[c[j]]; i++) ;
    }
    return bestN;
}

/* removes positions pos[] (ascending) from c[]; returns the new length */
static DWORD drop(DWORD *c, DWORD m, const DWORD *pos, DWORD k)
{
    DWORD i, p = 0, w = 0;
    for (i = 0; i < m; i++) {
        if (p < k && pos[p] == i) p++;
        else c[w++] = c[i];
    }
    return w;
}

static void sort_dw(DWORD *a, DWORD n)
{
    DWORD gap, i, j, t;
    for (gap = 1; gap < n / 3; gap = gap * 3 + 1) ;
    for (; gap; gap /= 3)
        for (i = gap; i < n; i++) {
            t = a[i];
            for (j = i; j >= gap && a[j - gap] > t; j -= gap) a[j] = a[j - gap];
            a[j] = t;
        }
}

/*
 * When both space and directory entries are scarce: alternate large and small
 * files on each medium so that both resources run out together.
 */
static DWORD balanced(DWORD *c, DWORD m, DWORD cap, DWORD entCap, DWORD maxBins, DWORD *bin)
{
    DWORD k, i, w;
    for (k = 0; m && k < maxBins; k++) {
        DWORD r = cap, e = entCap, hi = 0, lo = m;   /* free positions: [hi, lo) */
        w = 0;
        while (hi < lo) {
            DWORD x;
            if (e == 0) break;
            if ((U64)r * entCap < (U64)e * cap) {
                x = c[lo - 1];
                if (SZ[x] <= r && EN[x] <= e) { lo--; bin[x] = k; r -= SZ[x]; e -= EN[x]; continue; }
            }
            x = c[hi++];
            if (SZ[x] <= r && EN[x] <= e) { bin[x] = k; r -= SZ[x]; e -= EN[x]; }
            else c[w++] = x;
        }
        for (i = hi; i < lo; i++) c[w++] = c[i];
        m = w;
    }
    return m ? 0xFFFFFFFF : k;
}

/* the more unevenly free space is spread, the better */
static U64 score(DWORD rem, DWORD ent, DWORD cap, DWORD entCap)
{
    DWORD a = (DWORD)(((U64)rem << 24) / cap);
    DWORD b = (DWORD)(((U64)ent << 24) / entCap);
    return (U64)a * a + (U64)b * b;
}

int pack_run(DWORD n, const DWORD *sz, const DWORD *en, DWORD cap, DWORD entCap,
             DWORD maxMs, DWORD *bin, DWORD *bins, DWORD *lb, PACK_TICK tick)
{
    DWORD i, nb, m, k, t0 = GetTickCount();
    int rc = PACK_NOMEM;
    U64 *pre;
    DWORD *list, *st, *out, *alt, *nxt, *nbin, *cand, *head = NULL, *rem = NULL, *ent = NULL;

    SZ = sz; EN = en;
    g_seed = 12345;
    *bins = *lb = 0;
    if (n == 0) return PACK_OK;

    pre  = (U64 *)mem_alloc(n + 1, sizeof(U64));
    list = (DWORD *)mem_alloc(n, sizeof(DWORD));
    st   = (DWORD *)mem_alloc(n, sizeof(DWORD));
    out  = (DWORD *)mem_alloc(n, sizeof(DWORD));
    alt  = (DWORD *)mem_alloc(n, sizeof(DWORD));
    nxt  = (DWORD *)mem_alloc(n, sizeof(DWORD));
    nbin = (DWORD *)mem_alloc(n, sizeof(DWORD));
    cand = (DWORD *)mem_alloc(n, sizeof(DWORD));
    if (!pre || !list || !st || !out || !alt || !nxt || !nbin || !cand) goto done;

    for (i = 0; i < n; i++) pre[i + 1] = pre[i] + sz[i];
    *lb = lower_bound(n, cap, entCap, pre);

    rc = ffd(n, cap, entCap, bin, &nb);
    if (rc != PACK_OK) goto done;
    *bins = nb;
    if (nb <= *lb) goto done;

    /* --- balanced packing --- */
    for (i = 0; i < n; i++) list[i] = i;
    k = balanced(list, n, cap, entCap, nb - 1, alt);
    if (k < nb) {
        for (i = 0; i < n; i++) bin[i] = alt[i];
        nb = k;
        *bins = nb;
        if (nb <= *lb) goto done;
    }

    /* --- full MBS packing --- */
    for (i = 0; i < n; i++) list[i] = i;
    m = n;
    for (k = 0; m && k + 1 < nb; k++) {
        DWORD c = mbs(list, m, cap, entCap, 2000, st, out);
        if (tick && tick(nb, *lb)) { rc = PACK_CANCELLED; goto done; }
        if (GetTickCount() - t0 > maxMs) break;
        for (i = 0; i < c; i++) alt[list[out[i]]] = k;
        m = drop(list, m, out, c);
    }
    if (m == 0) {
        for (i = 0; i < n; i++) bin[i] = alt[i];
        nb = k;
        *bins = nb;
        if (nb <= *lb) goto done;
    }

    /* --- local search --- */
    head = (DWORD *)mem_alloc(nb, sizeof(DWORD));
    rem  = (DWORD *)mem_alloc(nb, sizeof(DWORD));
    ent  = (DWORD *)mem_alloc(nb, sizeof(DWORD));
    if (!head || !rem || !ent) goto done;    /* we already have a valid result */
#define NIL 0xFFFFFFFF
    for (i = 0; i < nb; i++) { head[i] = NIL; rem[i] = cap; ent[i] = entCap; }
    for (i = 0; i < n; i++) {
        nxt[i] = head[bin[i]];
        head[bin[i]] = i;
        rem[bin[i]] -= sz[i];
        ent[bin[i]] -= en[i];
    }

    while (nb > *lb) {
        DWORD sel[MAXK], nr[MAXK], ne[MAXK], ks, used, x;
        U64 oldS = 0, newS = 0;

        if (tick && tick(nb, *lb)) { rc = PACK_CANCELLED; goto done; }
        if (GetTickCount() - t0 > maxMs) break;

        ks = 2 + rnd(MAXK - 1);
        if (ks > nb) ks = nb;
        for (k = 0; k < ks; k++) {
            DWORD b;
            if (k == 0 && rnd(2)) {          /* the emptiest medium */
                for (b = 0, i = 1; i < nb; i++) if (rem[i] > rem[b]) b = i;
            } else {
                for (;;) {
                    b = rnd(nb);
                    for (i = 0; i < k && sel[i] != b; i++) ;
                    if (i == k) break;
                }
            }
            sel[k] = b;
        }

        m = 0;
        for (k = 0; k < ks; k++) {
            for (i = head[sel[k]]; i != NIL; i = nxt[i]) list[m++] = i;
            oldS += score(rem[sel[k]], ent[sel[k]], cap, entCap);
        }
        sort_dw(list, m);

        for (used = 0; used < ks && m; used++) {
            DWORD nc = 0, c, r = cap, e = entCap, w;
            /* randomly leave some files out to try different layouts */
            cand[nc++] = 0;
            for (i = 1; i < m; i++) if (rnd(6)) cand[nc++] = i;
            for (i = 0; i < nc; i++) alt[i] = list[cand[i]];
            c = mbs(alt, nc, cap, entCap, 400, st, out);
            for (i = 0; i < c; i++) {
                x = alt[out[i]];
                nbin[x] = used;
                r -= sz[x]; e -= en[x];
                list[cand[out[i]]] = NIL;
            }
            for (i = w = 0; i < m; i++) {    /* top up with the ones left out */
                x = list[i];
                if (x == NIL) continue;
                if (sz[x] <= r && en[x] <= e) { nbin[x] = used; r -= sz[x]; e -= en[x]; }
                else list[w++] = x;
            }
            m = w;
            nr[used] = r;
            ne[used] = e;
        }
        if (m) continue;                     /* did not fit */
        for (k = used; k < ks; k++) { nr[k] = cap; ne[k] = entCap; }
        for (k = 0; k < ks; k++) newS += score(nr[k], ne[k], cap, entCap);
        if (newS < oldS && rnd(50)) continue;

        m = 0;
        for (k = 0; k < ks; k++) {
            for (i = head[sel[k]]; i != NIL; i = nxt[i]) list[m++] = i;
            head[sel[k]] = NIL;
            rem[sel[k]] = nr[k];
            ent[sel[k]] = ne[k];
        }
        for (i = 0; i < m; i++) {
            x = list[i];
            k = sel[nbin[x]];
            nxt[x] = head[k];
            head[k] = x;
        }
        for (i = 0; i < nb; ) {              /* remove empty media */
            if (head[i] == NIL) {
                nb--;
                head[i] = head[nb]; rem[i] = rem[nb]; ent[i] = ent[nb];
            } else i++;
        }
    }
    for (k = 0; k < nb; k++)
        for (i = head[k]; i != NIL; i = nxt[i]) bin[i] = k;
    *bins = nb;

done:
    mem_free(pre); mem_free(list); mem_free(st); mem_free(out); mem_free(alt);
    mem_free(nxt); mem_free(nbin); mem_free(cand);
    mem_free(head); mem_free(rem); mem_free(ent);
    return rc;
}
