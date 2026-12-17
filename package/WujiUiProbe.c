/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * wuji: read-only census for the two userspace UI bugs (scratchpad feat-ui-fixes.md). Gated on wuji-f bit WUJI_F_UIPROBE;
 * with the bit clear only the "/" device id check (uip_root_fsids, a few lines at 150 s) runs.
 *
 * DockFolderViewService dies in +[FILocalStorageNode sharedNodeWithDomain:] (DesktopServicesPriv+0x2e3dc, far 0x10) because
 * LocalStorageURL() -> FPCopyLocalStorageDirectoryLocation() returned nil. In 24A446 that function asks containermanagerd for
 * the class-7 (app group) container "group.com.apple.FileProvider.LocalStorage" of persona CONTAINER_PERSONA_PRIMARY with
 * create flags 0x900000001, needs a sandbox token for it, creates "<container>/File Provider Storage", and otherwise falls back
 * to FPCopyLocalStorageDirectoryLocationFromDaemon (fileproviderd). This probe answers, from the kernel and without touching
 * anything: does that group container exist on Data (containermanagerd's metadata plist names it), does its
 * "File Provider Storage" exist, which personas the kernel has (the query is persona-scoped; usermanagerd's persona INFO
 * fails with ESRCH in apfs-99's strace), and whether the migration marker / MobileGestalt cache are present.
 *
 * apfs-107 answered that census (group container CA20DF22-..., its "File Provider Storage" present, personas 99/100 system,
 * 1000 default, 199/200 proxy), and the crash site says the URL is not the problem: +[FILocalStorageNode sharedNodeWithDomain:]
 * only reaches fiNodeFromURL: with a non-nil URL, and TNode::GetNodeFromPath (DesktopServicesPriv+0x2e3dc,
 * `ldp x25, x23, [x23, #0x10]` after TNodeFromFINode) faults on its first node, TGlobalNodes::BootNode(), which is nil when
 * CFURLCreateFileReferenceURL("/") or TFSVolumeInfo::AddVolume of that URL (volume identifier, volume property flags,
 * statfs) failed. On wuji "/" is not the sealed root: the SystemCryptex volume is mounted over it with MNT_UNION
 * (kern_exec.c native owner cache, XNU_OWNER_UNION_SYSTEMOS; aston has the same layout and the same Files/Dock crash).
 * uip_volume() therefore logs, for "/", "/private/var" and the LocalStorage path, what DesktopServices builds the boot volume
 * from: the mount (type, on, from, flags, kernel flags, fsid, the covered mount), the object ID, the format capabilities and
 * the round trip a file reference URL takes (vnode_getfromid + build_path, i.e. fsgetpath).
 *
 * That census reads vfs_statfs(), the kernel's own fsid, and so missed what user space gets: native-union-statfs-fsid reports
 * the union on "/" with the root volume's fsid in statfs64 and getfsstat64, while stat gives "/" the union's device id, so no
 * getmntinfo entry had it and CoreServicesInternal (_MountInfoPrepare) could not find the volume of "/". 0065 lists every
 * mount under its own fsid in getfsstat64. uip_root_fsids() logs, on every boot, the mounts on "/" with the fsid getfsstat64
 * lists (mnt_vfsstat.f_fsid with 0065) and the one statfs64 reports (vfs_get_statfs64), and how many of each match the
 * device id stat gives "/" (va_fsid, vn_stat's st_dev). Healthy: "listed 1".
 *
 * Reuse: the file read is UniXNU-sheng's reader (package/WifiFirmware.c sheng_wifi_firmware_read: vnode_open + vn_rdwr with
 * IO_NOAUTH under vfs_context_kernel()); the directory walk is VNOP_READDIR as bsd/vfs/vfs_syscalls.c getdirentries_common
 * does it (uio over a kernel buffer, non-extended struct dirent); the persona census uses bsd/kern/kern_persona.c
 * persona_find_all/persona_get_id/persona_put. Formats go through WUJI_LOG (package/WujiLog.h), constant strings live in
 * __DATA_CONST, buffers come from IOMallocData (no static arrays), the worker keeps well under its 16 KiB stack.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/dirent.h>
#include <sys/persona.h>
#include <sys/mount_internal.h>
#include <sys/proc_internal.h>
#include <kern/thread.h>
#include <kern/task.h>
#include <kern/recount.h>
#include <kern/clock.h>
#include <mach/task.h>
#include <mach/task_info.h>
#include <vm/vm_map_xnu.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <kern/debug.h>
#include "WujiLog.h"

#define WUJI_F_UIPROBE 0x00008000u  /* proposed bit: the feature was assigned none; the lead confirms before use */

#define UIP_CONST __attribute__((section("__DATA_CONST,__const")))

/* Set to 4 by native_owner_data_prepare (kern_exec.c, 0031/0050) once the persistent Data volume is mounted. */
extern volatile int native_owner_data_stage;

static const char kArg[] UIP_CONST = "wuji-f";
static const char kGroup[] UIP_CONST = "group.com.apple.FileProvider.LocalStorage";
static const char kAppGroupDir[] UIP_CONST = "/private/var/mobile/Containers/Shared/AppGroup";
static const char kMetadata[] UIP_CONST = ".com.apple.mobile_container_manager.metadata.plist";
static const char kStorage[] UIP_CONST = "File Provider Storage";
static const char kPathFmt[] UIP_CONST = "%s/%s/%s";
/* Volumes whose file reference round trip is checked (uip_volume), NUL separated, empty string last. */
static const char kVolumes[] UIP_CONST = "/\0/private/var\0";
/* Paths whose presence answers a question of feat-ui-fixes.md, NUL separated, empty string last. */
static const char kPresence[] UIP_CONST =
    "/private/var/mobile/Library/Preferences/com.apple.migration.plist\0"
    "/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist\0"
    "/private/var/mobile/Containers/Shared/AppGroup\0"
    "/private/var/mobile/Containers/Data/PluginKitPlugin\0"
    "/private/var/containers/Data/System\0"
    "/private/var/mobile/Library/Application Support/FileProvider\0"
    "/private/var/staged_system_apps\0"
    "/Applications/Files.app/Info.plist\0"
    "/Applications/DockFolderViewService.app/Info.plist\0"
    "/private/var/db/com.apple.xpc.launchd/disabled.plist\0";

/* VNOP_READDIR with flags 0 fills the 32-bit-ino struct dirent (getdirentries_common); KERNEL selects that layout (sys/cdefs.h). */
_Static_assert(offsetof(struct dirent, d_name) == 8, "wuji-ui: expected the 32-bit-ino struct dirent");

#define UIP_PATH_MAX 1024u
#define UIP_DIRBUF 4096u
#define UIP_META_MAX 4096u

struct uip_scratch {
    struct vnode_attr va;
    struct vfs_attr fa;
    char out[UIP_PATH_MAX];
    char path[UIP_PATH_MAX];
    char dirbuf[UIP_DIRBUF];
    char meta[UIP_META_MAX];
    struct statfs64 sfs64;
};

static int uip_exists(const char *path, vfs_context_t ctx) {
    vnode_t vp = NULLVP;
    int error = vnode_lookup(path, 0, &vp, ctx);
    if (!error) vnode_put(vp);
    return error;
}

static int uip_contains(const char *buf, size_t len, const char *needle) {
    size_t n = strlen(needle);
    if (n == 0 || len < n) return 0;
    for (size_t i = 0; i + n <= len; i++)
        if (buf[i] == needle[0] && !memcmp(buf + i, needle, n)) return 1;
    return 0;
}

/* sheng_wifi_firmware_read's open/read, bounded to the first UIP_META_MAX bytes (a metadata plist is a few hundred). */
static int uip_read_head(const char *path, char *buf, size_t cap, size_t *got, vfs_context_t ctx) {
    vnode_t vp = NULLVP;
    *got = 0;
    int error = vnode_open(path, FREAD, 0, 0, &vp, ctx);
    if (error) return error;
    if (vnode_vtype(vp) != VREG) error = EINVAL;
    if (!error) {
        int resid = 0;
        error = vn_rdwr(UIO_READ, vp, (caddr_t)buf, (int)cap, 0, UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid,
            vfs_context_proc(ctx));
        if (!error && resid >= 0 && (size_t)resid <= cap) *got = cap - (size_t)resid;
    }
    vnode_close(vp, FREAD, ctx);
    return error;
}

/*
 * What TGlobalNodes::BootNode() needs from PATH: CFURLCreateFileReferenceURL takes the volume ID and object ID (getattrlist),
 * resolving it is fsgetpath (vnode_getfromid on f_fsid.val[0] + build_path), and TFSVolumeInfo reads the volume's flags,
 * capabilities and statfs. "same" says whether the ID lookup came back to the vnode the path names.
 */
static void uip_volume(const char *path, struct uip_scratch *s, vfs_context_t ctx) {
    vnode_t vp = NULLVP, idvp = NULLVP;
    int error = vnode_lookup(path, 0, &vp, ctx);
    if (error) {
        WUJI_LOG("wuji-ui: vol %s lookup %d\n", path, error);
        return;
    }
    mount_t mp = vnode_mount(vp);
    struct vfsstatfs *sfs = vfs_statfs(mp);
    VATTR_INIT(&s->va);
    VATTR_WANTED(&s->va, va_fileid);
    int aerr = vnode_getattr(vp, &s->va, ctx);
    if (!aerr && !VATTR_IS_SUPPORTED(&s->va, va_fileid)) aerr = ENOTSUP;
    uint64_t fileid = aerr ? 0 : s->va.va_fileid;
    VFSATTR_INIT(&s->fa);
    VFSATTR_WANTED(&s->fa, f_capabilities);
    uint32_t fmt = 0, fmt_valid = 0;
    if (!vfs_getattr(mp, &s->fa, ctx) && VFSATTR_IS_SUPPORTED(&s->fa, f_capabilities)) {
        fmt = s->fa.f_capabilities.capabilities[VOL_CAPABILITIES_FORMAT];
        fmt_valid = s->fa.f_capabilities.valid[VOL_CAPABILITIES_FORMAT];
    }
    int gerr = aerr ? aerr : vnode_getfromid(sfs->f_fsid.val[0], fileid, ctx, 0, &idvp);
    int perr = -1, len = 0, same = 0;
    s->out[0] = 0;
    if (!gerr) {
        same = idvp == vp;
        perr = build_path(idvp, s->out, (int)UIP_PATH_MAX, &len, 0, ctx);
        vnode_put(idvp);
    }
    WUJI_LOG("wuji-ui: vol %s: %s on %s from %s flags 0x%llx kflags 0x%x fsid 0x%x/0x%x vroot %d id %llu attr %d\n", path,
        sfs->f_fstypename, sfs->f_mntonname, sfs->f_mntfromname, (unsigned long long)sfs->f_flags, mp->mnt_kern_flag,
        sfs->f_fsid.val[0], sfs->f_fsid.val[1], vnode_isvroot(vp), fileid, aerr);
    WUJI_LOG("wuji-ui: vol %s: fmt 0x%x/0x%x getfromid %d same %d path %d %s\n", path, fmt, fmt_valid, gerr, same, perr, s->out);
    vnode_t covered = mp->mnt_vnodecovered;
    if (covered != NULLVP) {
        struct vfsstatfs *csfs = vfs_statfs(vnode_mount(covered));
        WUJI_LOG("wuji-ui: vol %s: covers %s on %s from %s flags 0x%llx fsid 0x%x\n", path, csfs->f_fstypename,
            csfs->f_mntonname, csfs->f_mntfromname, (unsigned long long)csfs->f_flags, csfs->f_fsid.val[0]);
    }
    vnode_put(vp);
}

/* Walk the AppGroup directory: count containers, report the one whose metadata names the LocalStorage group. */
static void uip_scan_app_groups(struct uip_scratch *s, vfs_context_t ctx) {
    vnode_t dvp = NULLVP;
    int error = vnode_open(kAppGroupDir, FREAD, 0, 0, &dvp, ctx);
    if (error) {
        WUJI_LOG("wuji-ui: AppGroup open %d\n", error);
        return;
    }
    /* A metadata read that fails (EPERM before first unlock, ENOENT, ...) must not look like "not the LocalStorage group": count it. */
    unsigned groups = 0, matched = 0, rounds = 0, unread = 0;
    int first_rerr = 0;
    off_t offset = 0;
    int eof = 0;
    while (!eof && rounds++ < 256) {
        uio_t auio = uio_create(1, offset, UIO_SYSSPACE, UIO_READ);
        if (!auio) { error = ENOMEM; break; }
        uio_addiov(auio, CAST_USER_ADDR_T(s->dirbuf), UIP_DIRBUF);
        int entries = 0;
        error = VNOP_READDIR(dvp, auio, 0, &eof, &entries, ctx);
        size_t bytes = UIP_DIRBUF - (size_t)uio_resid(auio);
        offset = uio_offset(auio);
        uio_free(auio);
        if (error || bytes == 0) break;
        for (size_t at = 0; at + offsetof(struct dirent, d_name) < bytes;) {
            struct dirent *d = (struct dirent *)(void *)(s->dirbuf + at);
            if (d->d_reclen == 0 || at + d->d_reclen > bytes) { at = bytes; break; }
            at += d->d_reclen;
            if (d->d_ino == 0 || d->d_type != DT_DIR || d->d_name[0] == '.') continue;
            char name[64];
            size_t nl = d->d_namlen < sizeof(name) - 1 ? d->d_namlen : sizeof(name) - 1;
            memcpy(name, d->d_name, nl);
            name[nl] = 0;
            groups++;
            size_t got = 0;
            snprintf(s->path, UIP_PATH_MAX, kPathFmt, kAppGroupDir, name, kMetadata);
            int rerr = uip_read_head(s->path, s->meta, UIP_META_MAX, &got, ctx);
            if (rerr) {
                if (!unread++) first_rerr = rerr;
                continue;
            }
            if (!uip_contains(s->meta, got, kGroup)) continue;
            matched++;
            snprintf(s->path, UIP_PATH_MAX, kPathFmt, kAppGroupDir, name, kStorage);
            WUJI_LOG("wuji-ui: LocalStorage group container %s, File Provider Storage %d\n", name, uip_exists(s->path, ctx));
            uip_volume(s->path, s, ctx);
        }
    }
    vnode_close(dvp, FREAD, ctx);
    WUJI_LOG("wuji-ui: AppGroup containers %u, LocalStorage matches %u, metadata unread %u (first errno %d), readdir %d\n",
        groups, matched, unread, first_rerr, error);
}

/* Kernel personas by type (1 guest .. 8 enterprise): containermanagerd resolves CONTAINER_PERSONA_PRIMARY through them. */
static void uip_personas(void) {
    for (int type = PERSONA_GUEST; type <= PERSONA_TYPE_MAX; type++) {
        struct persona *found[4] = {NULL, NULL, NULL, NULL};
        size_t len = 4;
        int error = persona_find_all(NULL, PERSONA_ID_NONE, (persona_type_t)type, found, &len);
        if (error && error != ESRCH) {
            WUJI_LOG("wuji-ui: persona type %d error %d\n", type, error);
            continue;
        }
        if (len == 0) continue;
        int ids[4] = {-1, -1, -1, -1};
        for (size_t i = 0; i < 4; i++)
            if (found[i]) { ids[i] = (int)persona_get_id(found[i]); persona_put(found[i]); }
        WUJI_LOG("wuji-ui: persona type %d count %u ids %d %d %d %d\n", type, (unsigned)len, ids[0], ids[1], ids[2], ids[3]);
    }
}

struct uip_fsid_walk {
    struct uip_scratch *s;
    int32_t dev;        /* device id stat gives "/" */
    unsigned listed;    /* mounts whose own fsid (getfsstat64 with 0065) is dev */
    unsigned statfs;    /* mounts whose statfs64 fsid (getfsstat64 before 0065) is dev */
};

static int uip_fsid_mount(mount_t mp, void *arg) {
    struct uip_fsid_walk *w = (struct uip_fsid_walk *)arg;
    struct vfsstatfs *sfs = vfs_statfs(mp);
    vfs_get_statfs64(mp, &w->s->sfs64);
    int32_t own = sfs->f_fsid.val[0], reported = w->s->sfs64.f_fsid.val[0];
    if (own == w->dev) w->listed++;
    if (reported == w->dev) w->statfs++;
    if (sfs->f_mntonname[0] == '/' && sfs->f_mntonname[1] == 0)
        WUJI_LOG("wuji-ui: fsid / from %s: getfsstat 0x%x statfs 0x%x union %d\n", sfs->f_mntfromname, own, reported,
            (mp->mnt_flag & MNT_UNION) != 0);
    return VFS_RETURNED;
}

/* The device id of "/" against the fsids user space sees for the mounts (see the header; CoreServices needs exactly one). */
static void uip_root_fsids(struct uip_scratch *s, vfs_context_t ctx) {
    vnode_t vp = NULLVP;
    int error = vnode_lookup(kVolumes, 0, &vp, ctx);   /* kVolumes' first entry is "/" */
    if (!error) {
        VATTR_INIT(&s->va);
        VATTR_WANTED(&s->va, va_fsid);
        error = vnode_getattr(vp, &s->va, ctx);
        if (!error && !VATTR_IS_SUPPORTED(&s->va, va_fsid)) error = ENOTSUP;
        vnode_put(vp);
    }
    if (error) {
        WUJI_LOG("wuji-ui: fsid / stat %d\n", error);
        return;
    }
    struct uip_fsid_walk w = { s, (int32_t)s->va.va_fsid, 0, 0 };
    vfs_iterate(0, uip_fsid_mount, &w);
    WUJI_LOG("wuji-ui: fsid / st_dev 0x%x: listed %u (statfs64 view %u)\n", w.dev, w.listed, w.statfs);
}

static void uip_census(unsigned seconds, int full) {
    struct uip_scratch *s = (struct uip_scratch *)IOMallocZeroData(sizeof(*s));
    if (!s) return;
    vfs_context_t ctx = vfs_context_kernel();
    uip_root_fsids(s, ctx);
    if (full) {
        WUJI_LOG("wuji-ui: census at %u s (data stage %d)\n", seconds, native_owner_data_stage);
        for (const char *p = kPresence; *p; p += strlen(p) + 1)
            WUJI_LOG("wuji-ui: %s -> %d\n", p, uip_exists(p, ctx));
        for (const char *p = kVolumes; *p; p += strlen(p) + 1)
            uip_volume(p, s, ctx);
        uip_scan_app_groups(s, ctx);
        uip_personas();
    }
    IOFreeData(s, sizeof(*s));
}

/* ARG is non-NULL for the full census (wuji-f WUJI_F_UIPROBE); otherwise only the "/" fsid check runs, once. */
static void uip_worker(void *arg, wait_result_t wr __unused) {
    int full = arg != NULL;
    unsigned seconds = 0;
    /* After the Data mount, then at 150 s (DockFolderViewService has crashed by ~83 s) and 900 s (a migration boot is done). */
    while (native_owner_data_stage < 4 && seconds < 600) { IOSleep(1000); seconds++; }
    if (native_owner_data_stage >= 4) {
        while (seconds < 150) { IOSleep(1000); seconds++; }
        uip_census(seconds, full);
        if (full) {
            while (seconds < 900) { IOSleep(1000); seconds++; }
            uip_census(seconds, full);
        }
    } else {
        WUJI_LOG("wuji-ui: Data not mounted after %u s, no census\n", seconds);
    }
    thread_terminate(current_thread());
}

/*
 * audiomxd growth curve (scratchpad amxd-root.md "exact next measurement" row 1; amxd-measure.md): with the audio bit (wuji-f 0x4),
 * every 10 s, one row per live audiomxd of the first two instances (pids) seen, at most 30 rows and 1200 s: phys_footprint, the
 * resident private pages of VM tag 2 (MALLOC_SMALL) and all anonymous ones (0067's vm_map_internal_by_tag walker, the same numbers
 * the memlimit-tags line gives at the kill), threads, task_events_info (faults, COW faults, Mach messages sent/received, Mach/Unix
 * syscalls, context switches) and user/system CPU. The values are cumulative since exec: a launchd activation storm shows as
 * messages and Mach syscalls rising by thousands a second, an internal loop as CPU with few messages. Read-only: proc_iterate keeps a
 * proc reference for the callout (the name filter runs under proc_list_lock, a mutex), the map walk takes a map reference
 * (get_task_map_reference: task lock, NULL once the task is inactive) and the shared range lock (as at the kill), task_info takes
 * the task lock, recount_task_times reads the per-CPU lifetime tracks lock-free (as TASK_ABSOLUTETIME_INFO); the only allocation is
 * proc_iterate's pid list per poll. Formats and the name live in __DATA_CONST (WUJI_LOG).
 */
#define WUJI_F_AUDIO 0x00000004u
#define AMX_PERIOD_S 10u
#define AMX_INSTANCES 4u
#define AMX_ROWS 800u
#define AMX_UNTIL_S 2400u
#define AMX_VISITS (256u * 1024u)   /* as 0067's MEMLIMIT_LEDGER_TAG_VISITS */

static const char kAmxName[] UIP_CONST = "audiomxd";
/* wuji: the two interface processes as well (v15-pm1-1: both stopped at the first touch while the kernel ran on). */
static const char kAmxBoard[] UIP_CONST = "SpringBoard";
static const char kAmxBack[] UIP_CONST = "backboardd";
/* After the KB values: the walk ran, hit its visit cap, or found no map (task ending). */
static const char kAmxWalk[3][2] UIP_CONST = {"", "+", "?"};

/* 0067's walker (osfmk/vm/vm_map.c), declared in vm_map_xnu.h's MACH_KERNEL_PRIVATE part, which BSD code does not see: the same
 * declarations, kept in step with patches/xnu-12377/0067-wuji-jetsam-footprint-ledger.patch. */
#ifndef VM_MAP_INTERNAL_TAGS
#define VM_MAP_INTERNAL_TAGS 256
struct vm_map_internal_by_tag {
    uint64_t anon;          /* internal top object shadowing nothing */
    uint64_t cow;           /* internal top object shadowing another object */
    uint64_t needs_copy;    /* of those, in needs_copy entries (still shared) */
    bool truncated;         /* page visit limit reached */
};
extern void vm_map_internal_by_tag(vm_map_t map, uint64_t max_visits, uint32_t *pages, struct vm_map_internal_by_tag *info);
#endif

struct amx_state {
    uint32_t tags[VM_MAP_INTERNAL_TAGS];   /* 1 KB: heap, not stack or __DATA */
    struct vm_map_internal_by_tag info;
    int pid[AMX_INSTANCES];
    uint32_t first[AMX_INSTANCES];         /* uptime (s) of the first row */
    uint32_t last[AMX_INSTANCES];          /* uptime (s) of the last row */
    uint8_t live[AMX_INSTANCES], seen[AMX_INSTANCES];
    uint32_t used, rows, now;
    int back, board;                       /* pids of backboardd and SpringBoard */
    int32_t csw, csw_before, touches;      /* backboardd's context switches now and a period ago; touch reports then */
    int32_t board_csw, board_before;       /* SpringBoard's */
    int shot;
};

/*
 * wuji: the interface stopped at a touch with the kernel running on (v15-pm1-1). When touches were reported in the last period and
 * backboardd hardly ran, the threads of backboardd and SpringBoard are written to the log once, as a hex kcdata stackshot (tools/
 * lldbmacros/kcdata.py reads it). With wuji-touch-swipe=1..., test boots, also once at 150 s, which shows that this works.
 */
extern volatile int32_t wuji_touch_frames[8];
static const char kAmxSwipe[] UIP_CONST = "wuji-touch-swipe";
#define AMX_SHOT_SIZE (2u * 1024u * 1024u)
#define AMX_SHOT_LOG (160u * 1024u)
static void amx_shot(int pid, const char *why) {
    uint8_t *buf = (uint8_t *)IOMallocData(AMX_SHOT_SIZE);
    if (!buf) return;
    unsigned bytes = 0;
    kern_return_t kr = stack_snapshot_from_kernel(pid, buf, AMX_SHOT_SIZE,
        STACKSHOT_KCDATA_FORMAT | STACKSHOT_SAVE_LOADINFO | STACKSHOT_THREAD_WAITINFO, 0, 0, &bytes);
    WUJI_LOG("wuji-shot: begin pid %d %s kr %d bytes %u\n", pid, why, kr, bytes);
    if (kr == KERN_SUCCESS) {
        char line[129];
        for (unsigned at = 0; at < bytes && at < AMX_SHOT_LOG; at += 64) {
            unsigned n = 0;
            for (; n < 64 && at + n < bytes; n++) {
                unsigned hi = buf[at + n] >> 4, lo = buf[at + n] & 15u;
                line[2 * n] = (char)(hi < 10 ? '0' + hi : 'a' + hi - 10);
                line[2 * n + 1] = (char)(lo < 10 ? '0' + lo : 'a' + lo - 10);
            }
            line[2 * n] = 0;
            WUJI_LOG("wuji-shot: %05x %s\n", at, line);
            if ((at & 0x3ffu) == 0) IOSleep(1);
        }
    }
    WUJI_LOG("wuji-shot: end pid %d\n", pid);
    IOFreeData(buf, AMX_SHOT_SIZE);
}

static int amx_filter(proc_t p, void *arg __unused) {
    /* called under proc_list_lock: no blocking, a name compare only */
    const char *name = proc_best_name(p);
    return strncmp(name, kAmxName, sizeof(kAmxName)) == 0 || strncmp(name, kAmxBoard, sizeof(kAmxBoard)) == 0 ||
        strncmp(name, kAmxBack, sizeof(kAmxBack)) == 0;
}

static int amx_row(proc_t p, void *arg) {
    struct amx_state *s = (struct amx_state *)arg;
    int pid = proc_pid(p);
    uint32_t i = 0;
    while (i < s->used && s->pid[i] != pid) i++;
    if (i == s->used) {
        if (s->used == AMX_INSTANCES) return PROC_RETURNED;   /* only the first four instances */
        s->pid[i] = pid;
        s->first[i] = s->now;
        s->live[i] = 1;
        s->used++;
    }
    s->seen[i] = 1;
    if (s->rows >= AMX_ROWS) return PROC_RETURNED;

    task_t task = proc_task(p);
    if (task == TASK_NULL) return PROC_RETURNED;
    struct timeval start = {0, 0}, wall = {0, 0};
    proc_starttime(p, &start);
    microtime(&wall);
    long age = wall.tv_sec - start.tv_sec;

    uint64_t fp = get_task_phys_footprint(task) >> 10;
    int threads = get_task_numacts(task);
    task_events_info_data_t ev;
    bzero(&ev, sizeof(ev));
    mach_msg_type_number_t count = TASK_EVENTS_INFO_COUNT;
    if (task_info(task, TASK_EVENTS_INFO, (task_info_t)&ev, &count) != KERN_SUCCESS) bzero(&ev, sizeof(ev));
    struct recount_times_mach times = recount_task_times(task);
    uint64_t user_ns = 0, sys_ns = 0;
    absolutetime_to_nanoseconds(times.rtm_user, &user_ns);
    absolutetime_to_nanoseconds(times.rtm_system, &sys_ns);

    uint64_t tag2 = 0, anon = 0;
    int walked = 2;
    vm_map_t map = get_task_map_reference(task);
    if (map != VM_MAP_NULL) {
        bzero(s->tags, sizeof(s->tags));
        vm_map_internal_by_tag(map, AMX_VISITS, s->tags, &s->info);
        vm_map_deallocate(map);
        tag2 = ptoa_64(s->tags[2]) >> 10;
        anon = ptoa_64(s->info.anon) >> 10;
        walked = s->info.truncated ? 1 : 0;
    }

    if (strncmp(proc_best_name(p), kAmxBack, sizeof(kAmxBack)) == 0) { s->back = pid; s->csw = ev.csw; }
    if (strncmp(proc_best_name(p), kAmxBoard, sizeof(kAmxBoard)) == 0) { s->board = pid; s->board_csw = ev.csw; }
    s->rows++;
    s->last[i] = s->now;
    WUJI_LOG("wuji-amxd: %s[%d] #%u r%u up %u age %ld fp %llu tag2 %llu anon %llu KB%s thr %d flt %d cow %d msg %d/%d"
        " sys %d/%d csw %d cpu %llu/%llu ms\n",
        proc_best_name(p), pid, i + 1, s->rows, s->now, age, fp, tag2, anon, kAmxWalk[walked], threads, ev.faults,
        ev.cow_faults, ev.messages_sent, ev.messages_received, ev.syscalls_mach, ev.syscalls_unix, ev.csw,
        user_ns / 1000000ull, sys_ns / 1000000ull);
    return PROC_RETURNED;
}

static void amx_worker(void *arg __unused, wait_result_t wr __unused) {
    struct amx_state *s = (struct amx_state *)IOMallocZeroData(sizeof(*s));
    if (!s) {
        WUJI_LOG("wuji-amxd: no state\n");
        thread_terminate(current_thread());
        return;
    }
    for (;;) {
        struct timeval up = {0, 0};
        microuptime(&up);
        s->now = (uint32_t)up.tv_sec;
        bzero(s->seen, sizeof(s->seen));
        proc_iterate(PROC_ALLPROCLIST, amx_row, s, amx_filter, NULL);
        uint32_t live = 0;
        for (uint32_t i = 0; i < s->used; i++) {
            if (s->live[i] && !s->seen[i]) {
                s->live[i] = 0;
                WUJI_LOG("wuji-amxd: audiomxd[%d] #%u gone by %u s (rows %u..%u s)\n", s->pid[i], i + 1, s->now, s->first[i],
                    s->last[i]);
            }
            live += s->live[i];
        }
        {
            const int32_t touches = wuji_touch_frames[5];
            unsigned test = 0;
            PE_parse_boot_argn(kAmxSwipe, &test, sizeof(test));
            const int stuck = s->csw_before && touches - s->touches >= 20 &&
                (s->csw - s->csw_before < 500 || (s->board_before && s->board_csw - s->board_before < 50));
            if (s->back && !s->shot && (stuck || (test && s->now >= 150))) {
                s->shot = 1;
                amx_shot(s->back, stuck ? "backboardd stopped" : "backboardd test");
                if (s->board) amx_shot(s->board, stuck ? "SpringBoard, backboardd stopped" : "SpringBoard test");
            }
            s->touches = touches;
            s->csw_before = s->csw;
            s->board_before = s->board_csw;
        }
        if (s->rows >= AMX_ROWS || s->now >= AMX_UNTIL_S || (s->used == AMX_INSTANCES && !live)) break;
        IOSleep(AMX_PERIOD_S * 1000u);
    }
    WUJI_LOG("wuji-amxd: done at %u s: %u rows, %u instances\n", s->now, s->rows, s->used);
    IOFreeData(s, sizeof(*s));
    thread_terminate(current_thread());
}

void wuji_ui_probe_start(void);
void wuji_ui_probe_start(void) {
    uint32_t flags = 0;
    int parsed = PE_parse_boot_argn(kArg, &flags, sizeof(flags));
    int full = parsed && (flags & WUJI_F_UIPROBE);
    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(uip_worker, full ? (void *)1 : NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else WUJI_LOG("wuji-ui: worker not started\n");
    if (parsed && (flags & WUJI_F_AUDIO)) {
        thread = THREAD_NULL;
        if (kernel_thread_start(amx_worker, NULL, &thread) == KERN_SUCCESS) thread_deallocate(thread);
        else WUJI_LOG("wuji-amxd: worker not started\n");
    }
}
