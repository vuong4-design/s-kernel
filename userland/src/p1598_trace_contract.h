#ifndef P1598_TRACE_CONTRACT_H
#define P1598_TRACE_CONTRACT_H

#include <stdbool.h>
#include <stdint.h>

#define P1598_TRACE_CONTRACT 2u
#define P1598_BURST_CAP           128u
#define P1598_GLOBAL_CAP          1024u
#define P1598_QUIET_GAP_NS        5000000000ULL

enum p1598_rank {
    P1598_ROUTINE,
    P1598_CAUSAL,
    P1598_SNAPSHOT_TERMINAL,
    P1598_BOUNDARY,
};

struct p1598_budget {
    uint64_t last_ns;
    uint32_t burst_id, burst_used, total_used, burst_dropped, global_dropped;
};

static inline bool
p1598_budget_step(struct p1598_budget *b, uint64_t now_ns, enum p1598_rank rank)
{
    static const uint32_t burst_caps[] = {80u, 104u, 120u, P1598_BURST_CAP};
    static const uint32_t total_caps[] = {768u, 896u, 992u, P1598_GLOBAL_CAP};
    if ((unsigned)rank > P1598_BOUNDARY) return false;
    if (b->burst_id == 0 ||
        (now_ns >= b->last_ns && now_ns - b->last_ns >= P1598_QUIET_GAP_NS)) {
        b->burst_id++;
        b->burst_used = 0;
    }
    /* Out-of-order emitters must not backdate the next quiet reset. */
    if (now_ns > b->last_ns) b->last_ns = now_ns;
    if (b->total_used >= total_caps[rank]) {
        if (b->global_dropped < UINT32_MAX) b->global_dropped++;
        return false;
    }
    if (b->burst_used >= burst_caps[rank]) {
        if (b->burst_dropped < UINT32_MAX) b->burst_dropped++;
        return false;
    }
    b->burst_used++;
    b->total_used++;
    return true;
}

struct p1598_lineage { uint32_t req_seq, ds_seq, srv_seq; };
enum p1598_snapshot_assoc { P1598_SNAP_UNKNOWN, P1598_SNAP_BUILDER, P1598_SNAP_CONFLICT };
struct p1598_snapshot_binding {
    struct p1598_lineage ids;
    enum p1598_snapshot_assoc assoc;
};

static inline void
p1598_snapshot_bind(struct p1598_snapshot_binding *binding, struct p1598_lineage claim)
{
    if (!claim.req_seq || binding->assoc == P1598_SNAP_CONFLICT) return;
    if (binding->assoc == P1598_SNAP_UNKNOWN) {
        binding->ids = claim;
        binding->assoc = P1598_SNAP_BUILDER;
        return;
    }
    if (binding->ids.req_seq != claim.req_seq || binding->ids.ds_seq != claim.ds_seq ||
        binding->ids.srv_seq != claim.srv_seq) {
        binding->ids = (struct p1598_lineage){0};
        binding->assoc = P1598_SNAP_CONFLICT;
    }
}

#endif
