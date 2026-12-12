#include "../headless/cpu_interval.h"
#include <cassert>
#include <cstdio>

int main() {
    ctdiag::CpuInterval interval;
    assert(!interval.Take({14,1000,100,10,2,true}).valid);
    auto d=interval.Take({14,2000,600,70,2,true});
    assert(d.valid && d.wall==1000 && d.cpu==500 && d.frames==60);
    // Zero CPU is valid for an idle thread; zero frames or time cannot divide.
    d=interval.Take({14,3000,600,130,2,true});
    assert(d.valid && d.cpu==0);
    assert(!interval.Take({14,3000,600,130,2,true}).valid);
    assert(!interval.Take({14,4000,900,130,2,true}).valid);
    // Failure resets the baseline, rather than charging missing time to a frame.
    assert(!interval.Take({14,4500,1000,140,2,false}).valid);
    assert(!interval.Take({14,5000,1100,150,2,true}).valid);
    assert(interval.Take({14,6000,1600,210,2,true}).valid);
    // Replaced handle, reset CPU counter, backward clock and frame reset.
    assert(!interval.Take({15,7000,2000,270,2,true}).valid);
    assert(!interval.Take({15,8000,10,330,2,true}).valid);
    assert(interval.Take({15,9000,510,390,2,true}).valid);
    assert(!interval.Take({15,8500,520,400,2,true}).valid);
    assert(!interval.Take({15,9500,530,0,2,true}).valid);
    assert(interval.Take({15,10500,1030,60,2,true}).valid);
    // Impossible CPU time is rejected; query-latency uncertainty is respected.
    assert(!interval.Take({15,11500,4000,120,2,true}).valid);
    assert(interval.Take({15,12500,5003,180,2,true}).valid);
    assert(!interval.Take({15,13500,6010,240,2,true}).valid);
    std::puts("PASS: paired CPU intervals, idle threads, query failures, handle/counter resets and uncertainty bounds");
}
