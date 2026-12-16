#include "../WujiFrameStats.h"
#include <cassert>

int main() {
    WujiFrameStats f{};
    uint64_t t = 1000000000;
    uint32_t count = 0xfffffff0U;
    assert(!f.latch(t, count, 0));
    for (int i=1;i<=120;++i)
        assert(f.latch(t+=8333334, ++count, 1) == (i==120));
    assert(f.fps10()==1200 && f.percentile(95)==8333 && !f.repeats && !f.untracked);
    f.nextWindow();
    for (int i=1;i<=60;++i)
        assert(f.latch(t+=16666667, count+=2, i%2==0 ? 2 : 1) == (i==60));
    assert(f.fps10()==600 && f.percentile(50)==16666 && f.repeats==60 && f.late==30);
    f.nextWindow();
    assert(!f.latch(t+=500000000, count+=60, 1) && f.idle==1 && !f.n);
    for (int i=1;i<=128;++i)
        assert(f.latch(t+=1000000, count, 0) == (i==128));
    assert(f.untracked==128 && f.percentile(99)==1000);
    f.nextWindow();
    f.resetInterval();
    assert(!f.latch(t+=22000000, count+=3, 1) && !f.n);
    assert(!f.latch(t+=25000000, count+=3, 3));
    assert(!f.latch(t+=8000000, ++count, 1));
    assert(f.longFrames == 1 && f.postCommitLate == 0);
    assert(f.percentile(50)==8000 && f.percentile(95)==25000 && f.repeats==2);
    f.nextWindow();
    assert(!f.latch(t+=25000000, count+=3, 3, 2, 8500000));
    assert(f.slowFence==1 && f.postCommitLate==1 && f.longFrames==1 && f.late==2);
    assert(!f.latch(t+=8333333, ++count, 1, 0xffffffff, 1000));
    assert(f.slowFence==1 && f.postCommitLate==1 && f.longFrames==1);
    f.nextWindow();
    assert(!f.slowFence && !f.postCommitLate && !f.longFrames);
}
