// SPDX-License-Identifier: BSD-2-Clause-Patent
// One writer, the DPU worker. Times are measured on confirmed latches.
// Repeats include compositor pacing. A repeated refresh is not proof of an app drop.
#pragma once
#include <stdint.h>
struct WujiFrameStats {
    uint64_t lastNs, elapsedNs;
    uint32_t lastTransfer, n, intervalsUs[128], repeats, late, idle, untracked;
    uint32_t slowFence, postCommitLate, longFrames;
    void resetInterval() { lastNs = 0; }
    bool latch(uint64_t ns, uint32_t transfer, uint32_t sinceOffer, uint32_t sinceCommit = 0, uint64_t fenceNs = 0) {
        const uint64_t dt = ns - lastNs;
        const uint32_t distance = transfer - lastTransfer;
        const bool first = !lastNs;
        lastNs = ns;
        lastTransfer = transfer;
        if (first) return false;
        if (dt > 100000000ull) {
            ++idle;
            return false;
        }
        // A swap may start near the end of a transfer, and counters wrap.
        if (distance && distance <= 16) repeats += distance - 1;
        else ++untracked;
        if (sinceOffer > 1 && sinceOffer <= 16) late += sinceOffer - 1;
        if (sinceCommit > 1 && sinceCommit <= sinceOffer && sinceOffer <= 16)
            postCommitLate += sinceCommit - 1;
        if (fenceNs >= 8333333ull) ++slowFence;
        if (dt >= 20000000ull) ++longFrames;
        elapsedNs += dt;
        uint32_t us = (uint32_t)(dt / 1000);
        unsigned i = n++;
        while (i && intervalsUs[i-1] > us) {
            intervalsUs[i] = intervalsUs[i-1];
            --i;
        }
        intervalsUs[i] = us;
        return elapsedNs >= 1000000000ull || n == 128;
    }
    uint32_t percentile(unsigned pct) const { return intervalsUs[(n * pct + 99) / 100 - 1]; }
    uint32_t fps10() const { return (uint32_t)((n * 10000000000ull + elapsedNs/2) / elapsedNs); }
    void nextWindow() {
        elapsedNs = 0;
        slowFence = postCommitLate = longFrames = 0;
        n = repeats = late = idle = untracked = 0;
    }
};
