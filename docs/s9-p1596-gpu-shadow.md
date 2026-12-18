# P1596 retrospective G3D 5-second shadow

The shadow does not change power policy. Under c68=1 it records at most 24
actual successful OFF endpoints in the active adaptive lease. It observes the
already sampled job/frame ages, last wake and first completed wake ticket
under the existing lock; the new line is printed in the GPU worker after that
lock is released. There are no additional register reads, USB requests, timers,
power operations, or changes to grace, cooldown, limit, thermal, fault, queue
or owner checks.

`p1596-gpu-shadow:` v1 records `at` in boot ticks and all `*_age` /
`delayed_activity` fields in milliseconds. Timing zero in an `unknown_timing`
row must not be interpreted as an age of zero. A missing row (including other
modes, lease ended, no confirmed OFF, no matching ticket, or capture loss) is
UNKNOWN, not a successful shadow decision.

The calculation compares the two idealized timing deadlines, retaining the
actual minimum interval after a wake in both. Moving the grace alone does not
move this minimum. Eg a 15s post-wake floor and first job ending 7 ms after
wake normally leave at most 7 ms improvement, not 10 seconds. The helper
withholds a projection if the most recent observed activity is more than
250 ms after the first completed job (the v4-B tiny upload before a burst is
one example). Even a positive `timing_only_unqualified` result is a timing
projection, not proof the earlier real gate was safe, a classifier for a
small frame, or evidence of GPU/MIF residency or lower temperature. Match
the row/ticket to the correct boot, serial, and independent workload evidence.
