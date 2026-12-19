// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of keys.c: debounce, held-at-start keys, the PON APID choice, a failing SPMI channel, the protocol's queue.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#undef NULL
#include "keys.c"

static UINT32 core[2], map[64], owner[64], obs[0x8000], gpio[2];
static EFI_TPL EFIAPI raise(EFI_TPL t) { return t; }
static VOID EFIAPI restore(EFI_TPL t) { (void)t; }
static unsigned signals;
static EFI_STATUS EFIAPI sig(EFI_EVENT e) { (void)e; ++signals; return EFI_SUCCESS; }
static void rt(UINT8 value, UINT32 status) { obs[(0x20 * 5 + BR_STATUS) / 4] = status; obs[(0x20 * 5 + BR_RDATA0) / 4] = value; }
static void tick(unsigned n) { while (n--) keys_poll(NULL, NULL); }
static UINT16 next_key(void) {
    EFI_INPUT_KEY k = {0};
    return EFI_ERROR(keys_read_stroke(&text_in, &k)) ? 0 : k.ScanCode;
}

static EFI_STATUS EFIAPI event_new(UINT32 type, EFI_TPL tpl, EFI_EVENT_NOTIFY fn, VOID *ctx, EFI_EVENT *e) {
    *e = &keys;
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI timer_set(EFI_EVENT e, EFI_TIMER_DELAY delay, UINT64 interval) {
    assert(e && delay == TimerPeriodic && interval == KEY_POLL_MS * 10000);
    return EFI_SUCCESS;
}
static EFI_STATUS EFIAPI install(EFI_HANDLE *handle, ...) {
    *handle = &keys;
    return EFI_SUCCESS;
}
static int crc_fail;
static EFI_STATUS EFIAPI crc(VOID *data, UINTN size, UINT32 *result) {
    EFI_SYSTEM_TABLE *st = data;
    assert(st->Hdr.CRC32 == 0 && size == sizeof(*st) && st->ConIn == &text_in);
    *result = 77;
    return crc_fail ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}
static void test_console(EFI_BOOT_SERVICES *b) {
    b->CreateEvent = event_new;
    b->SetTimer = timer_set;
    b->InstallMultipleProtocolInterfaces = install;
    b->CalculateCrc32 = crc;
    EFI_SIMPLE_TEXT_INPUT_PROTOCOL prior = {0};
    EFI_SYSTEM_TABLE st = {.BootServices = b, .ConIn = &prior, .ConsoleInHandle = &prior};
    st.Hdr.HeaderSize = sizeof(st);
    st.Hdr.CRC32 = 13;
    crc_fail = 1;
    assert(KeysMain(NULL, &st) == EFI_SUCCESS);
    assert(st.ConIn == &prior && st.ConsoleInHandle == &prior && st.Hdr.CRC32 == 13);
    crc_fail = 0;
    assert(KeysMain(NULL, &st) == EFI_SUCCESS);
    assert(st.ConIn == &text_in && st.ConsoleInHandle == &keys && st.Hdr.CRC32 == 77);
    assert(st.ConIn->WaitForKey && st.ConIn->ReadKeyStroke == keys_read_stroke);
    puts("PASS: direct console binding, CRC rollback, long press confirmation");
}

int main(void) {
    EFI_BOOT_SERVICES b = {.RaiseTPL = raise, .RestoreTPL = restore, .SignalEvent = sig};
    bs = &b;
    hw_core = core; hw_map = map; hw_owner = owner; hw_obs = obs; hw_gpio = gpio;
    // PON at APIDs 3 (owner EE 2) and 5 (owner EE 0): 5 is chosen; an old arbiter is refused.
    core[0] = 0x80010000; core[1] = 64;
    map[3] = PON_PPID; owner[3] = 2; map[5] = PON_PPID | 0x10000; owner[5] = 0; map[9] = 0x071;
    assert(keys_find_pon() == 5);
    core[0] = 0x70000000; assert(keys_find_pon() == -1); core[0] = 0x80010000;
    keys.pon = 5; keys.volume_up = TRUE; keys.candidate = ~0u;
    // Volume up held at start (pin low) and power down: ignored until all are released.
    gpio[1] = 0; rt(PON_POWER, BR_STATUS_DONE);
    tick(5); assert(!next_key());
    gpio[1] = 1; rt(0, BR_STATUS_DONE); tick(2); assert(keys.armed && !next_key());
    // A one-sample glitch is not a key; two samples are.
    gpio[1] = 0; tick(1); gpio[1] = 1; tick(3); assert(!next_key());
    gpio[1] = 0; tick(2); assert(!next_key());
    tick(20); assert(!next_key());                       // held: one key only
    gpio[1] = 1; tick(2);
    assert(next_key() == SCAN_UP && !next_key());
    gpio[1] = 0; tick(120); assert(!next_key());
    gpio[1] = 1; tick(2); assert(next_key() == SCAN_SUSPEND && !next_key());
    rt(PON_RESIN, BR_STATUS_DONE); tick(2); assert(next_key() == SCAN_DOWN);
    rt(PON_RESIN | PON_POWER, BR_STATUS_DONE); tick(2); assert(next_key() == SCAN_SUSPEND && !next_key());
    rt(0, BR_STATUS_DONE); tick(2);
    // The wait event is signalled only with a key queued.
    signals = 0; keys_wait(NULL, NULL); assert(!signals);
    gpio[1] = 0; tick(2); gpio[1] = 1; tick(2); keys_wait(NULL, NULL); assert(signals == 1);
    keys_reset(&text_in, FALSE); assert(!next_key());
    gpio[1] = 1; tick(2);
    // A queue that is never read stops at its size.
    for (unsigned i = 0; i < 40; ++i) { gpio[1] = 0; tick(2); gpio[1] = 1; tick(2); }
    unsigned n = 0; while (next_key()) ++n; assert(n == KEY_QUEUE);
    // An SPMI channel that reports errors three times in a row is dropped; volume up still works.
    rt(0, BR_STATUS_DONE | 2); tick(3); assert(keys.pon == -1);
    gpio[1] = 0; tick(2); gpio[1] = 1; tick(2); assert(next_key() == SCAN_UP);
    test_console(&b);
    puts("PASS: keys debounce, held at start, PON APID, queue limit, failing channel");
    return 0;
}
