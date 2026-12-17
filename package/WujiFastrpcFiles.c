/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The file service of the sensors domain (wuji_fr_dispatch). On Android the DSP reads its sensor configuration and keeps its registry
 * through the remote file calls of /vendor/bin/sscrpcd; here the same files come from one archive, and what the DSP writes stays in
 * memory for this boot (the DSP rebuilds about 350 small registry files from the configuration at every start anyway).
 * Interface facts: Qualcomm's BSD-licensed github.com/qualcomm/fastrpc (inc/apps_std.h, src/apps_std_skel.c, src/apps_remotectl_skel.c,
 * inc/listener_buf.h) and a trace of sscrpcd on this tablet. */
#include "WujiFastrpc.h"
#include <string.h>
#ifdef KERNEL
#include <IOKit/IOLib.h>
#include "WujiLog.h"
#define FR_ALLOC(n) IOMallocZeroData(n)
#define FR_FREE(p, n) IOFreeData(p, n)
#define FR_LOG WUJI_LOG
#else
#include <stdio.h>
#include <stdlib.h>
#define FR_ALLOC(n) calloc(1, n)
#define FR_FREE(p, n) free(p)
#define FR_LOG printf
#endif
#ifdef KERNEL
#define FR_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define FR_CONST
#endif

enum {kNodes = 1024, kOpen = 32, kDirs = 8, kPath = 256, kMaxFile = 1 << 20, kArgs = 12};
enum {kErrNoent = 2, kErrBadf = 9, kErrNomem = 12, kErrInval = 22};
#define AEE(n) ((int32_t)(0x80000400u + (n)))
#define AEE_EBADPARM AEE(0x0e)
#define AEE_EUNSUPPORTED AEE(0x14)
#define AEE_ENOSUCHMOD AEE(0x3e)
enum {kHandleRemotectl = 0, kHandleStd = 0x101};

static const char kStd[] FR_CONST = "apps_std";
static const char kMagic[8] FR_CONST = {'W', 'S', 'N', 'S', 'R', 'E', 'G', '1'};

struct Node {
    char *path;                  /* NULL: free; into the archive, or owned (path_size) */
    uint8_t *data;
    uint32_t length, capacity;   /* capacity 0: data is the archive's */
    uint32_t path_size;          /* allocation of an owned path, 0: the archive's */
};
struct Open {uint32_t node1, at; uint8_t write, append;};   /* node1: node + 1, 0 free */
struct Dir {uint32_t next; uint8_t used; char path[kPath];};
struct WujiFrFiles {
    struct Node node[kNodes];
    uint32_t nodes;
    struct Open open[kOpen];
    struct Dir dir[kDirs];
    uint32_t absent_logged;
};
volatile int32_t wuji_fr_file_stats[8];

static uint32_t get32(const uint8_t *p) {return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}
static void put32(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);}
static void put64(uint8_t *p, uint64_t v) {put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32));}
static void count(unsigned i) {wuji_fr_file_stats[i] = wuji_fr_file_stats[i] + 1;}

WujiFrFiles *wuji_fr_files(const uint8_t *b, size_t length)
{
    if (length < 16 || length > 0x7fffffffu || memcmp(b, kMagic, 8)) return 0;
    const uint32_t entries = get32(b + 8);
    if (entries > kNodes - 64) return 0;
    WujiFrFiles *f = (WujiFrFiles *)FR_ALLOC(sizeof *f);
    if (!f) return 0;
    size_t at = 16;
    for (uint32_t i = 0; i < entries; ++i) {
        /* path size (with its NUL), data size, path, data; each padded to 8 */
        if (length - at < 8) goto bad;
        const uint32_t p = get32(b + at), n = get32(b + at + 4);
        at += 8;
        if (!p || p > kPath || n > kMaxFile) goto bad;
        const size_t pp = ((size_t)p + 7) & ~(size_t)7, nn = ((size_t)n + 7) & ~(size_t)7;
        if (length - at < pp + nn || b[at + p - 1]) goto bad;
        f->node[i].path = (char *)(uintptr_t)(b + at);
        f->node[i].data = (uint8_t *)(uintptr_t)(b + at + pp);
        f->node[i].length = n;
        at += pp + nn;
    }
    f->nodes = entries;
    wuji_fr_file_stats[7] = (int32_t)entries;
    return f;
bad:
    FR_FREE(f, sizeof *f);
    return 0;
}

static int find(const WujiFrFiles *f, const char *path)
{
    for (uint32_t i = 0; i < f->nodes; ++i)
        if (f->node[i].path && !strcmp(f->node[i].path, path)) return (int)i;
    return -1;
}
/* A directory exists while a file is below it. */
static int isDir(const WujiFrFiles *f, const char *path)
{
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') --n;
    for (uint32_t i = 0; i < f->nodes; ++i)
        if (f->node[i].path && !strncmp(f->node[i].path, path, n) && f->node[i].path[n] == '/') return 1;
    return 0;
}
static int setPath(struct Node *n, const char *path)
{
    const uint32_t size = (uint32_t)strlen(path) + 1;
    char *p = size <= kPath ? (char *)FR_ALLOC(size) : 0;
    if (!p) return kErrNomem;
    memcpy(p, path, size);
    if (n->path_size) FR_FREE(n->path, n->path_size);
    n->path = p;
    n->path_size = size;
    return 0;
}
static void dropData(struct Node *n)
{
    if (n->capacity) FR_FREE(n->data, n->capacity);
    n->data = 0;
    n->length = n->capacity = 0;
}
static int create(WujiFrFiles *f, const char *path)
{
    uint32_t i = 0;
    while (i < f->nodes && f->node[i].path) ++i;
    if (i == kNodes) return -1;
    memset(&f->node[i], 0, sizeof f->node[i]);
    if (setPath(&f->node[i], path)) return -1;
    if (i == f->nodes) f->nodes++;
    return (int)i;
}
static void removeNode(WujiFrFiles *f, uint32_t i)
{
    for (unsigned k = 0; k < kOpen; ++k)
        if (f->open[k].node1 == i + 1) f->open[k].node1 = 0;
    dropData(&f->node[i]);
    if (f->node[i].path_size) FR_FREE(f->node[i].path, f->node[i].path_size);
    memset(&f->node[i], 0, sizeof f->node[i]);
}
static int reserve(struct Node *n, uint32_t length)
{
    if (n->capacity >= length && n->capacity) return 0;
    if (length > kMaxFile) return kErrNomem;
    uint32_t capacity = 256;
    while (capacity < length) capacity *= 2;
    uint8_t *p = (uint8_t *)FR_ALLOC(capacity);
    if (!p) return kErrNomem;
    if (n->length) memcpy(p, n->data, n->length);
    if (n->capacity) FR_FREE(n->data, n->capacity);
    n->data = p;
    n->capacity = capacity;
    return 0;
}

/* Descriptors are 1.. (0 would read as "no file"). */
static struct Open *file(WujiFrFiles *f, uint32_t fd)
{
    return fd && fd <= kOpen && f->open[fd - 1].node1 ? &f->open[fd - 1] : 0;
}
static int32_t openFile(WujiFrFiles *f, const char *path, const char *mode, uint32_t *fd)
{
    count(1);
    if (wuji_fr_file_stats[1] <= 24) FR_LOG("wuji fastrpc: open %s (%s)\n", path, mode);
    int n = find(f, path);
    if (mode[0] == 'r' ? n < 0 : 0) {
        count(2);
        if (f->absent_logged++ < 24) FR_LOG("wuji fastrpc: no file %s\n", path);
        return kErrNoent;
    }
    if (n < 0 && (n = create(f, path)) < 0) return kErrNomem;
    if (mode[0] == 'w') dropData(&f->node[n]);
    for (unsigned k = 0; k < kOpen; ++k)
        if (!f->open[k].node1) {
            f->open[k].node1 = (uint32_t)n + 1;
            f->open[k].at = 0;
            f->open[k].write = mode[0] != 'r' || strchr(mode, '+') != 0;
            f->open[k].append = mode[0] == 'a';
            *fd = k + 1;
            return 0;
        }
    return 24;   /* EMFILE */
}

struct Arg {const uint8_t *p; uint32_t n;};
struct Out {uint8_t *p; uint32_t n;};

/* The string in input buffer i whose length (with its NUL) the first buffer's word w gives; NULL when it is not one. */
static const char *text(const struct Arg *in, unsigned ins, unsigned i, unsigned w)
{
    if (i >= ins || in[0].n < 4 * (w + 1)) return 0;
    const uint32_t n = get32(in[0].p + 4 * w);
    return n && n <= in[i].n && n <= kPath && !in[i].p[n - 1] ? (const char *)in[i].p : 0;
}

static int32_t remotectl(uint32_t method, const struct Arg *in, unsigned ins, struct Out *out, unsigned outs)
{
    if (method == 0 && outs == 2 && out[0].n >= 8) {   /* open(name) -> handle, error */
        const char *name = text(in, ins, 1, 0);
        if (!name) return AEE_EBADPARM;
        const int known = strnstr(name, kStd, kPath) != 0;
        FR_LOG("wuji fastrpc: the DSP opens \"%s\": %d\n", name, known);
        if (!known) {put32(out[0].p, 0); put32(out[0].p + 4, (uint32_t)AEE_ENOSUCHMOD); return 0;}
        put32(out[0].p, kHandleStd);
        put32(out[0].p + 4, 0);
        return 0;
    }
    if (method == 1 && outs == 2 && out[0].n >= 4) {put32(out[0].p, 0); return 0;}   /* close */
    return AEE_EUNSUPPORTED;
}

static int32_t std(WujiFrFiles *f, uint32_t method, const struct Arg *in, unsigned ins, struct Out *out, unsigned outs)
{
    if (!ins) return AEE_EBADPARM;
    const uint8_t *a = in[0].p;
    const uint32_t an = in[0].n;
    struct Open *o;
    struct Node *n;
    unsigned shift = 0;
    if (method == 31) {   /* methods above 30: the number is the first word */
        if (an < 4) return AEE_EBADPARM;
        method = get32(a);
        shift = 1;
        if (method < 31) return AEE_EUNSUPPORTED;
    }
    const uint32_t w0 = an >= 4 * (shift + 1) ? get32(a + 4 * shift) : 0, w1 = an >= 4 * (shift + 2) ? get32(a + 4 * shift + 4) : 0;
    switch (method) {
    case 0: {   /* fopen(name, mode) -> fd */
        const char *name = text(in, ins, 1, 0), *mode = text(in, ins, 2, 1);
        uint32_t fd = 0;
        if (!name || !mode || outs != 1 || out[0].n < 4) return AEE_EBADPARM;
        const int32_t r = openFile(f, name, mode, &fd);
        put32(out[0].p, fd);
        return r;
    }
    case 19: {   /* fopen_with_env(variable, delimiter, name, mode) -> fd: no search path here */
        const char *name = text(in, ins, 3, 2), *mode = text(in, ins, 4, 3);
        uint32_t fd = 0;
        if (!name || !mode || outs != 1 || out[0].n < 4) return AEE_EBADPARM;
        const int32_t r = openFile(f, name, mode, &fd);
        put32(out[0].p, fd);
        return r;
    }
    case 34: case 36: {   /* fopen_fd, fopen_with_env_fd: dynamic libraries, mapped into the DSP: none are offered */
        const char *name = method == 34 ? text(in, ins, 1, 1) : text(in, ins, 3, 3);
        count(2);
        if (name && f->absent_logged++ < 24) FR_LOG("wuji fastrpc: no library %s\n", name);
        return kErrNoent;
    }
    case 2: case 23: case 14:   /* fflush, fsync, clearerr */
        return file(f, w0) ? 0 : kErrBadf;
    case 3:   /* fclose */
        if (!(o = file(f, w0))) return kErrBadf;
        o->node1 = 0;
        return 0;
    case 4:     /* fread(fd, length) -> {read, eof}, data */
    case 20: {  /* fgets(fd, length) -> {eof}, line */
        if (!(o = file(f, w0))) return kErrBadf;
        if (outs != 2 || out[0].n < (method == 4 ? 8u : 4u) || out[1].n < w1 || !w1) return AEE_EBADPARM;
        n = &f->node[o->node1 - 1];
        count(3);
        const uint32_t left = o->at < n->length ? n->length - o->at : 0;
        if (method == 4) {
            const uint32_t take = left < w1 ? left : w1;
            if (take) memcpy(out[1].p, n->data + o->at, take);
            o->at += take;
            put32(out[0].p, take);
            put32(out[0].p + 4, take < w1);   /* feof: only after a short read */
            return 0;
        }
        uint32_t take = 0;
        while (take < left && take < w1 - 1) if (n->data[o->at + take++] == '\n') break;
        if (take) memcpy(out[1].p, n->data + o->at, take);
        out[1].p[take] = 0;
        o->at += take;
        put32(out[0].p, !take);
        return 0;
    }
    case 5: {   /* fwrite(fd, length), data -> {written, eof} */
        if (!(o = file(f, w0)) || !o->write) return kErrBadf;
        if (ins != 2 || in[1].n < w1 || outs != 1 || out[0].n < 8) return AEE_EBADPARM;
        n = &f->node[o->node1 - 1];
        count(4);
        if (o->append) o->at = n->length;
        if (o->at > kMaxFile || w1 > kMaxFile - o->at || reserve(n, o->at + w1)) return kErrNomem;
        if (o->at > n->length) memset(n->data + n->length, 0, o->at - n->length);
        if (w1) memcpy(n->data + o->at, in[1].p, w1);
        o->at += w1;
        if (o->at > n->length) n->length = o->at;
        put32(out[0].p, w1);
        put32(out[0].p + 4, 0);
        return 0;
    }
    case 8: case 12: case 13:   /* ftell, feof, ferror */
        if (!(o = file(f, w0))) return kErrBadf;
        if (outs != 1 || out[0].n < 4) return AEE_EBADPARM;
        put32(out[0].p, method == 8 ? o->at : method == 12 ? o->at >= f->node[o->node1 - 1].length : 0);
        return 0;
    case 9: {   /* fseek(fd, offset, whence: 0 set, 1 current, 2 end) */
        if (!(o = file(f, w0))) return kErrBadf;
        if (an < 12) return AEE_EBADPARM;
        const uint32_t whence = get32(a + 8);
        const int64_t to = (int64_t)(int32_t)w1 + (whence == 0 ? 0 : whence == 1 ? o->at : f->node[o->node1 - 1].length);
        if (whence > 2 || to < 0 || to > kMaxFile) return kErrInval;
        o->at = (uint32_t)to;
        return 0;
    }
    case 10:   /* flen -> u64 */
        if (!(o = file(f, w0))) return kErrBadf;
        if (outs != 1 || out[0].n < 8) return AEE_EBADPARM;
        put64(out[0].p, f->node[o->node1 - 1].length);
        return 0;
    case 11:   /* rewind */
        if (!(o = file(f, w0))) return kErrBadf;
        o->at = 0;
        return 0;
    case 15: {   /* print_string */
        const char *s = text(in, ins, 1, 0);
        if (s) FR_LOG("wuji fastrpc: DSP: %s\n", s);
        return 0;
    }
    case 16: case 21:   /* getenv, get_search_paths_with_env: no environment */
        return kErrNoent;
    case 17: case 18:   /* setenv, unsetenv */
        return 0;
    case 22: {   /* fileExists(name) -> bool */
        const char *name = text(in, ins, 1, 0);
        if (!name || outs != 1 || !out[0].n) return AEE_EBADPARM;
        out[0].p[0] = find(f, name) >= 0 || isDir(f, name);
        return 0;
    }
    case 24: {   /* fremove(name) */
        const char *name = text(in, ins, 1, 0);
        const int i = name ? find(f, name) : -1;
        if (i < 0) return kErrNoent;
        removeNode(f, (uint32_t)i);
        return 0;
    }
    case 25:   /* fdopen_decrypt: nothing is encrypted */
        if (!file(f, w0)) return kErrBadf;
        if (outs != 1 || out[0].n < 4) return AEE_EBADPARM;
        put32(out[0].p, w0);
        return 0;
    case 26: {   /* opendir(name) -> u64 */
        const char *name = text(in, ins, 1, 0);
        if (!name || outs != 1 || out[0].n < 8) return AEE_EBADPARM;
        if (!isDir(f, name)) return kErrNoent;
        for (unsigned k = 0; k < kDirs; ++k)
            if (!f->dir[k].used) {
                size_t len = strlen(name);
                while (len > 1 && name[len - 1] == '/') --len;
                memcpy(f->dir[k].path, name, len);
                f->dir[k].path[len] = 0;
                f->dir[k].next = 0;
                f->dir[k].used = 1;
                put64(out[0].p, k + 1);
                return 0;
            }
        return 24;
    }
    case 27:   /* closedir */
        if (!w0 || w0 > kDirs) return kErrBadf;
        f->dir[w0 - 1].used = 0;
        return 0;
    case 28: {   /* readdir(u64) -> {ino, name[255]} in 260 bytes, eof; files only, all this tree has where the DSP lists */
        if (!w0 || w0 > kDirs || !f->dir[w0 - 1].used) return kErrBadf;
        if (outs != 1 || out[0].n < 264) return AEE_EBADPARM;
        struct Dir *d = &f->dir[w0 - 1];
        const size_t len = strlen(d->path);
        memset(out[0].p, 0, 264);
        for (; d->next < f->nodes; ++d->next) {
            const char *p = f->node[d->next].path;
            if (!p || strncmp(p, d->path, len) || p[len] != '/' || strchr(p + len + 1, '/')) continue;
            put32(out[0].p, d->next + 1);
            memcpy(out[0].p + 4, p + len + 1, strlen(p + len + 1));   /* below kPath - 1 = 255 */
            d->next++;
            return 0;
        }
        put32(out[0].p + 260, 1);
        return 0;
    }
    case 29: case 30:   /* mkdir, rmdir: directories are implied */
        return 0;
    case 31: {   /* stat(name) -> 96 bytes */
        const char *name = text(in, ins, 1, 1);
        if (!name || outs != 1 || out[0].n < 96) return AEE_EBADPARM;
        const int i = find(f, name), dir = i < 0 && isDir(f, name);
        if (i < 0 && !dir) return kErrNoent;
        memset(out[0].p, 0, 96);
        put64(out[0].p, 96);
        put64(out[0].p + 16, (uint64_t)(i + 2));
        put32(out[0].p + 24, dir ? 0040775u : 0100664u);
        put32(out[0].p + 28, 1);
        put64(out[0].p + 40, i >= 0 ? f->node[i].length : 4096);
        return 0;
    }
    case 32:   /* ftrunc(fd, length) */
        if (!(o = file(f, w0)) || !o->write) return kErrBadf;
        n = &f->node[o->node1 - 1];
        if (w1 > n->length) return kErrInval;
        if (!n->capacity && reserve(n, n->length)) return kErrNomem;
        n->length = w1;
        return 0;
    case 33: {   /* frename(old, new) */
        const char *from = text(in, ins, 1, 1), *to = text(in, ins, 2, 2);
        if (!from || !to) return AEE_EBADPARM;
        const int i = find(f, from), j = find(f, to);
        if (i < 0) return kErrNoent;
        count(5);
        if (i == j) return 0;
        if (setPath(&f->node[i], to)) return kErrNomem;   /* both names read: they point into the call, not into the nodes */
        if (j >= 0) removeNode(f, (uint32_t)j);
        return 0;
    }
    default:
        return AEE_EUNSUPPORTED;
    }
}

int32_t wuji_fr_dispatch(WujiFrFiles *f, uint32_t handle, uint32_t sc, const uint8_t *in, uint32_t in_length, uint8_t *out,
                         uint32_t out_capacity, uint32_t *out_length)
{
    if (wuji_fr_file_stats[0] < 40) FR_LOG("wuji fastrpc: call %d: handle 0x%x sc 0x%x, %u bytes\n", wuji_fr_file_stats[0], handle, sc, in_length);
    const unsigned method = sc >> 24 & 0x1f, ins = sc >> 16 & 0xff, outs = sc >> 8 & 0xff;
    struct Arg a[kArgs];
    struct Out o[kArgs];
    uint32_t at = 0, to = 0;
    *out_length = 0;
    count(0);
    if ((sc & 0xff) || ins > kArgs || outs > kArgs) goto bad;
    for (unsigned i = 0; i < ins; ++i) {
        if (in_length < at || in_length - at < 4) goto bad;
        a[i].n = get32(in + at);
        at += 4;
        a[i].p = in + at;
        if (!a[i].n) continue;
        at = (at + 7) & ~7u;
        if (at > in_length || a[i].n > in_length - at) goto bad;
        a[i].p = in + at;
        at += a[i].n;
    }
    for (unsigned i = 0; i < outs; ++i) {
        if (in_length < at || in_length - at < 4) goto bad;
        o[i].n = get32(in + at);
        at += 4;
        if (out_capacity - to < 12) goto bad;   /* to never passes out_capacity */
        put32(out + to, o[i].n);
        to += 4;
        o[i].p = out + to;
        if (!o[i].n) continue;
        to = (to + 7) & ~7u;
        if (o[i].n > out_capacity - to) goto bad;
        o[i].p = out + to;
        memset(o[i].p, 0, o[i].n);
        to += o[i].n;
    }
    {
        const int32_t r = handle == kHandleRemotectl ? remotectl(method, a, ins, o, outs) :
                          handle == kHandleStd ? std(f, method, a, ins, o, outs) : AEE_EUNSUPPORTED;
        if (r == AEE_EUNSUPPORTED || r == AEE_EBADPARM) {
            count(6);
            if (wuji_fr_file_stats[6] <= 8) FR_LOG("wuji fastrpc: call refused: handle 0x%x sc 0x%x result 0x%x\n", handle, sc, (uint32_t)r);
        }
        if (!r) *out_length = to;
        return r;
    }
bad:
    count(6);
    if (wuji_fr_file_stats[6] <= 8) FR_LOG("wuji fastrpc: malformed call: handle 0x%x sc 0x%x, %u bytes\n", handle, sc, in_length);
    return AEE_EBADPARM;
}
