#pragma once
// A sampling profiler for the threads that run guest code, in two forms that
// share the sampler:
//
// PES17_TESTING_GUEST_CPU=1 (the pause panel's Testing tab, off by default):
// the main thread and every guest thread are sampled 250 times a second and
// the hot functions are logged every ten seconds as `guest-cpu` lines --
// leaf and inclusive, with percentages, as module+offset for
// tools/profile_report.py to name. The guest's own instruction pointer is
// not reachable (each recompiled call keeps its PPCContext as a local), but
// a recompiled guest function is an ordinary host function named
// sub_XXXXXXXX, so the host pc and return addresses are the guest call
// stack. Off, nothing here runs: no sampler thread, no signal handler, no
// ring -- Note() checks the switch as a thread registers and that is all.
//
// PES17_PROFILE=<names>: the threads whose registered names contain one of
// the comma-separated substrings ("main thread,gpu ring,recorder,routine
// 83863380"), sampled about five hundred times a second; touching
// files/profile_dump writes what it has to the log, as module+offset lines
// to be turned into function names on the host (tools/profile_report.py),
// and starts again from nothing.
//
// simpleperf and perf_event_open are refused on some phones (the POCO X7
// Pro's: neither cpu-cycles nor cpu-clock is supported), so this samples
// from inside: a thread of its own signals each chosen thread, and the
// handler writes down where the thread is (its pc and a few return
// addresses) into a ring. Wall-clock samples, not CPU ones: a thread asleep
// in a wait shows as the wait.
namespace profiler
{
    // Called with every thread's registered name, from the thread itself.
    void Note(const char* name);
    // Called as a thread unregisters, from the thread itself: its slot is
    // freed for a later thread and the sampler stops signalling it.
    void Forget();
}
