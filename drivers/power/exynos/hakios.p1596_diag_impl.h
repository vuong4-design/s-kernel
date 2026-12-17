/* Read-only P1596-DIAG recorder: imported after _kern_hakios declaration.
 * Policy-neutral. The only ring producer is the serialized Bus transition/
 * governor; interrupt wake producers touch atomic masks ONLY. */
#ifndef HAKIOS_P1596_DIAG_IMPL_H
#define HAKIOS_P1596_DIAG_IMPL_H
#define P96D_RING_N 512u
#define P96D_TRACE_PAGES 171u
#define P96D_CLOCK_N 32u
struct p96d_trace {
 uint64_t seq, ticks, dt;
 uint32_t ep, src, block, from, to, aux;
 int32_t rc;
 uint16_t ev, stage;
};
struct p96d_clock_rec {
 uint64_t seq, ticks;
 uint32_t ep, phase, quality, pll_a, pll_b, mux_a, mux_b, pll_khz, ddr_khz;
};
static struct p96d_trace p96d_ring[P96D_RING_N];
static struct p96d_clock_rec p96d_clock_ring[P96D_CLOCK_N];
static uint64_t p96d_head, p96d_clock_head;
static uint32_t p96d_episode, p96d_pending_src, p96d_first_src, p96d_pending_low, p96d_pending_post;
static uint32_t p96d_unattributed, p96d_irq_deferred, p96d_restore_failed;
static uint32_t p96d_block_mask;
static uint64_t p96d_block_since, p96d_block_ticks[11];
static uint32_t p96d_clock_episodes = 4u; /* First four complete episodes only. */

static void
p96d_record(uint16_t ev, uint16_t stage, uint32_t src, uint32_t block,
 uint32_t from, uint32_t to, int32_t rc, uint32_t aux, uint64_t dt)
{
 if (!p1596_on) return;
 uint64_t seq = __atomic_load_n(&p96d_head, __ATOMIC_RELAXED) + 1ull;
 struct p96d_trace *p = &p96d_ring[(seq - 1ull) % P96D_RING_N];
 __atomic_store_n(&p->seq, 0ull, __ATOMIC_RELAXED);
 __atomic_store_n(&p->ticks, mach_absolute_time(), __ATOMIC_RELAXED);
 __atomic_store_n(&p->dt, dt, __ATOMIC_RELAXED);
 __atomic_store_n(&p->ep, p96d_episode, __ATOMIC_RELAXED);
 __atomic_store_n(&p->src, src, __ATOMIC_RELAXED);
 __atomic_store_n(&p->block, block, __ATOMIC_RELAXED);
 __atomic_store_n(&p->from, from, __ATOMIC_RELAXED);
 __atomic_store_n(&p->to, to, __ATOMIC_RELAXED);
 __atomic_store_n(&p->aux, aux, __ATOMIC_RELAXED);
 __atomic_store_n(&p->rc, rc, __ATOMIC_RELAXED);
 __atomic_store_n(&p->ev, ev, __ATOMIC_RELAXED);
 __atomic_store_n(&p->stage, stage, __ATOMIC_RELAXED);
 __atomic_store_n(&p->seq, seq, __ATOMIC_RELEASE);
 __atomic_store_n(&p96d_head, seq, __ATOMIC_RELEASE);
}
static void
p96d_note_wake(uint32_t src)
{
 if (!p1596_on) return;
 if (__atomic_load_n(&p1594_bus_active, __ATOMIC_ACQUIRE)) {
  uint32_t expected=0u;
  (void)__atomic_compare_exchange_n(&p96d_first_src,&expected,src,false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
  __atomic_fetch_or(&p96d_pending_src, src, __ATOMIC_RELEASE);
 } else {
  __atomic_fetch_add(&p96d_unattributed, 1u, __ATOMIC_RELAXED);
 }
}
/* Must be called only in governor with bus mutex held. Logs changes, not
 * every 40ms tick. Per-bit counters intentionally OVERLAP. */
static void
p96d_block_update(uint32_t mask, uint32_t aux)
{
 if (!p1596_on) return;
 uint64_t now = mach_absolute_time();
 if (p96d_block_since && now > p96d_block_since) {
  uint64_t dt = now - p96d_block_since;
  for (unsigned i = 0; i < 11u; i++) {
   if (p96d_block_mask & (1u << i))
    __atomic_fetch_add(&p96d_block_ticks[i],dt,__ATOMIC_RELAXED);
  }
 }
 if (mask != p96d_block_mask)
  p96d_record(P96D_E_BLOCK, 0, 0, mask, p96d_block_mask, mask, 0, aux, 0);
 __atomic_store_n(&p96d_block_mask,mask,__ATOMIC_RELAXED);
 __atomic_store_n(&p96d_block_since,now,__ATOMIC_RELAXED);
}
static void
p96d_clock_capture(uint32_t phase)
{
 if (!p1596_on || p96d_episode == 0u || p96d_episode > p96d_clock_episodes)
  return;
 struct p96d_clock c = { 0 };
 bool mapped = hakios_p1596_diag_clock_read(&c);
 if (!mapped) c.quality |= P96D_CLOCK_MAP_FAIL;
 uint64_t seq = __atomic_load_n(&p96d_clock_head, __ATOMIC_RELAXED) + 1ull;
 struct p96d_clock_rec *p = &p96d_clock_ring[(seq - 1ull) % P96D_CLOCK_N];
 __atomic_store_n(&p->seq, 0ull, __ATOMIC_RELAXED);
 __atomic_store_n(&p->ticks, mach_absolute_time(), __ATOMIC_RELAXED);
 __atomic_store_n(&p->ep, p96d_episode, __ATOMIC_RELAXED);
 __atomic_store_n(&p->phase, phase, __ATOMIC_RELAXED);
 __atomic_store_n(&p->quality, c.quality, __ATOMIC_RELAXED);
 __atomic_store_n(&p->pll_a, c.pll_a, __ATOMIC_RELAXED);
 __atomic_store_n(&p->pll_b, c.pll_b, __ATOMIC_RELAXED);
 __atomic_store_n(&p->mux_a, c.mux_a, __ATOMIC_RELAXED);
 __atomic_store_n(&p->mux_b, c.mux_b, __ATOMIC_RELAXED);
 __atomic_store_n(&p->pll_khz, c.pll_khz, __ATOMIC_RELAXED);
 __atomic_store_n(&p->ddr_khz, c.ddrphy2x_khz, __ATOMIC_RELAXED);
 __atomic_store_n(&p->seq, seq, __ATOMIC_RELEASE);
 __atomic_store_n(&p96d_clock_head, seq, __ATOMIC_RELEASE);
 p96d_record(P96D_E_CLOCK, (uint16_t)phase, 0, c.quality,
             c.pll_khz, c.ddrphy2x_khz, 0, (uint32_t)seq, 0);
}
static void
p96d_clock_tick(void)
{
 if (!p1596_on) return;
 if (p96d_pending_low) {
  if (__atomic_load_n(&p1594_bus_scaled, __ATOMIC_ACQUIRE) != 0u)
   p96d_clock_capture(P96D_CLOCK_LOW);
  else
   p96d_record(P96D_E_NO_SETTLED, P96D_CLOCK_LOW, 0, 0, 0, 0, 0, 0, 0);
  p96d_pending_low = 0u;
 }
 if (p96d_pending_post && !__atomic_load_n(&p1594_bus_active, __ATOMIC_ACQUIRE)) {
  p96d_clock_capture(P96D_CLOCK_POST);
  p96d_pending_post = 0u;
 }
}
static int
p96d_info_sysctl(__unused struct sysctl_oid *o, __unused void *a,
 __unused int b, struct sysctl_req *req)
{
 if (req->newptr) return EPERM;
 char out[256];
 uint64_t head = __atomic_load_n(&p96d_head, __ATOMIC_ACQUIRE);
 uint64_t c = __atomic_load_n(&p96d_clock_head, __ATOMIC_ACQUIRE);
 (void)snprintf(out,sizeof(out),
  "v=1 on=%u capacity=512 page_rows=3 pages=171 oldest=%llu next=%llu overwritten=%llu clock_capacity=32 clock_next=%llu unattrib=%u irq_deferred=%u restore_failed=%u ticks_per_sec=26000000",
  (unsigned)p1596_on,
  (unsigned long long)(head > P96D_RING_N ? head - P96D_RING_N + 1ull : (head ? 1ull : 0ull)),
  (unsigned long long)(head + 1ull),
  (unsigned long long)(head > P96D_RING_N ? head-P96D_RING_N : 0ull),
  (unsigned long long)(c + 1ull),
  __atomic_load_n(&p96d_unattributed, __ATOMIC_RELAXED),
  __atomic_load_n(&p96d_irq_deferred, __ATOMIC_RELAXED),
  __atomic_load_n(&p96d_restore_failed, __ATOMIC_RELAXED));
 return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_trace_info,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p96d_info_sysctl,"A","P1596-DIAG immutable trace ring header");
static int
p96d_page_sysctl(__unused struct sysctl_oid *o, __unused void *a,
 int b, struct sysctl_req *req)
{
 if (req->newptr) return EPERM;
 if (b < 0 || b >= (int)P96D_TRACE_PAGES) return EINVAL;
 char out[396];
 uint64_t h = __atomic_load_n(&p96d_head, __ATOMIC_ACQUIRE);
 int used = snprintf(out,sizeof(out),"v=1 head=%llu page=%d rows=",
                    (unsigned long long)h,b);
 if (used < 0 || used >= (int)sizeof(out)) return EOVERFLOW;
 for (unsigned i=0;i<3u;i++) {
  uint64_t offset=(uint64_t)b*3ull+i;
  if (offset >= h || offset >= P96D_RING_N) break;
  uint64_t seq=h-offset;
  struct p96d_trace *p=&p96d_ring[(seq-1ull)%P96D_RING_N];
  if (__atomic_load_n(&p->seq,__ATOMIC_ACQUIRE)!=seq) continue;
  uint64_t ticks=__atomic_load_n(&p->ticks,__ATOMIC_RELAXED);
  uint64_t dt=__atomic_load_n(&p->dt,__ATOMIC_RELAXED);
  uint32_t ep=__atomic_load_n(&p->ep,__ATOMIC_RELAXED);
  unsigned ev=__atomic_load_n(&p->ev,__ATOMIC_RELAXED);
  unsigned stage=__atomic_load_n(&p->stage,__ATOMIC_RELAXED);
  uint32_t src=__atomic_load_n(&p->src,__ATOMIC_RELAXED);
  uint32_t block=__atomic_load_n(&p->block,__ATOMIC_RELAXED);
  uint32_t from=__atomic_load_n(&p->from,__ATOMIC_RELAXED);
  uint32_t to=__atomic_load_n(&p->to,__ATOMIC_RELAXED);
  int rc=__atomic_load_n(&p->rc,__ATOMIC_RELAXED);
  uint32_t aux=__atomic_load_n(&p->aux,__ATOMIC_RELAXED);
  if (__atomic_load_n(&p->seq,__ATOMIC_ACQUIRE)!=seq) continue;
  int n=snprintf(out+used,sizeof(out)-(unsigned)used,
   "%s%llu:%llu:%u:%u:%u:%x:%x:%u:%u:%d:%u:%llu",
   used && out[used-1]!='=' ? "," : "",
   (unsigned long long)seq,(unsigned long long)ticks,ep,ev,stage,
   src,block,from,to,rc,aux,(unsigned long long)dt);
  if (n < 0 || n >= (int)(sizeof(out)-(unsigned)used)) return EOVERFLOW;
  used += n;
 }
 if(out[used-1]=='=') {out[used++]='-';out[used]=0;}
 return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P96D_TRACE_PAGE(N) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_trace_page##N,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,N,p96d_page_sysctl,"A","P1596-DIAG reverse sequence page")
P96D_TRACE_PAGE(0);
P96D_TRACE_PAGE(1);
P96D_TRACE_PAGE(2);
P96D_TRACE_PAGE(3);
P96D_TRACE_PAGE(4);
P96D_TRACE_PAGE(5);
P96D_TRACE_PAGE(6);
P96D_TRACE_PAGE(7);
P96D_TRACE_PAGE(8);
P96D_TRACE_PAGE(9);
P96D_TRACE_PAGE(10);
P96D_TRACE_PAGE(11);
P96D_TRACE_PAGE(12);
P96D_TRACE_PAGE(13);
P96D_TRACE_PAGE(14);
P96D_TRACE_PAGE(15);
P96D_TRACE_PAGE(16);
P96D_TRACE_PAGE(17);
P96D_TRACE_PAGE(18);
P96D_TRACE_PAGE(19);
P96D_TRACE_PAGE(20);
P96D_TRACE_PAGE(21);
P96D_TRACE_PAGE(22);
P96D_TRACE_PAGE(23);
P96D_TRACE_PAGE(24);
P96D_TRACE_PAGE(25);
P96D_TRACE_PAGE(26);
P96D_TRACE_PAGE(27);
P96D_TRACE_PAGE(28);
P96D_TRACE_PAGE(29);
P96D_TRACE_PAGE(30);
P96D_TRACE_PAGE(31);
P96D_TRACE_PAGE(32);
P96D_TRACE_PAGE(33);
P96D_TRACE_PAGE(34);
P96D_TRACE_PAGE(35);
P96D_TRACE_PAGE(36);
P96D_TRACE_PAGE(37);
P96D_TRACE_PAGE(38);
P96D_TRACE_PAGE(39);
P96D_TRACE_PAGE(40);
P96D_TRACE_PAGE(41);
P96D_TRACE_PAGE(42);
P96D_TRACE_PAGE(43);
P96D_TRACE_PAGE(44);
P96D_TRACE_PAGE(45);
P96D_TRACE_PAGE(46);
P96D_TRACE_PAGE(47);
P96D_TRACE_PAGE(48);
P96D_TRACE_PAGE(49);
P96D_TRACE_PAGE(50);
P96D_TRACE_PAGE(51);
P96D_TRACE_PAGE(52);
P96D_TRACE_PAGE(53);
P96D_TRACE_PAGE(54);
P96D_TRACE_PAGE(55);
P96D_TRACE_PAGE(56);
P96D_TRACE_PAGE(57);
P96D_TRACE_PAGE(58);
P96D_TRACE_PAGE(59);
P96D_TRACE_PAGE(60);
P96D_TRACE_PAGE(61);
P96D_TRACE_PAGE(62);
P96D_TRACE_PAGE(63);
P96D_TRACE_PAGE(64);
P96D_TRACE_PAGE(65);
P96D_TRACE_PAGE(66);
P96D_TRACE_PAGE(67);
P96D_TRACE_PAGE(68);
P96D_TRACE_PAGE(69);
P96D_TRACE_PAGE(70);
P96D_TRACE_PAGE(71);
P96D_TRACE_PAGE(72);
P96D_TRACE_PAGE(73);
P96D_TRACE_PAGE(74);
P96D_TRACE_PAGE(75);
P96D_TRACE_PAGE(76);
P96D_TRACE_PAGE(77);
P96D_TRACE_PAGE(78);
P96D_TRACE_PAGE(79);
P96D_TRACE_PAGE(80);
P96D_TRACE_PAGE(81);
P96D_TRACE_PAGE(82);
P96D_TRACE_PAGE(83);
P96D_TRACE_PAGE(84);
P96D_TRACE_PAGE(85);
P96D_TRACE_PAGE(86);
P96D_TRACE_PAGE(87);
P96D_TRACE_PAGE(88);
P96D_TRACE_PAGE(89);
P96D_TRACE_PAGE(90);
P96D_TRACE_PAGE(91);
P96D_TRACE_PAGE(92);
P96D_TRACE_PAGE(93);
P96D_TRACE_PAGE(94);
P96D_TRACE_PAGE(95);
P96D_TRACE_PAGE(96);
P96D_TRACE_PAGE(97);
P96D_TRACE_PAGE(98);
P96D_TRACE_PAGE(99);
P96D_TRACE_PAGE(100);
P96D_TRACE_PAGE(101);
P96D_TRACE_PAGE(102);
P96D_TRACE_PAGE(103);
P96D_TRACE_PAGE(104);
P96D_TRACE_PAGE(105);
P96D_TRACE_PAGE(106);
P96D_TRACE_PAGE(107);
P96D_TRACE_PAGE(108);
P96D_TRACE_PAGE(109);
P96D_TRACE_PAGE(110);
P96D_TRACE_PAGE(111);
P96D_TRACE_PAGE(112);
P96D_TRACE_PAGE(113);
P96D_TRACE_PAGE(114);
P96D_TRACE_PAGE(115);
P96D_TRACE_PAGE(116);
P96D_TRACE_PAGE(117);
P96D_TRACE_PAGE(118);
P96D_TRACE_PAGE(119);
P96D_TRACE_PAGE(120);
P96D_TRACE_PAGE(121);
P96D_TRACE_PAGE(122);
P96D_TRACE_PAGE(123);
P96D_TRACE_PAGE(124);
P96D_TRACE_PAGE(125);
P96D_TRACE_PAGE(126);
P96D_TRACE_PAGE(127);
P96D_TRACE_PAGE(128);
P96D_TRACE_PAGE(129);
P96D_TRACE_PAGE(130);
P96D_TRACE_PAGE(131);
P96D_TRACE_PAGE(132);
P96D_TRACE_PAGE(133);
P96D_TRACE_PAGE(134);
P96D_TRACE_PAGE(135);
P96D_TRACE_PAGE(136);
P96D_TRACE_PAGE(137);
P96D_TRACE_PAGE(138);
P96D_TRACE_PAGE(139);
P96D_TRACE_PAGE(140);
P96D_TRACE_PAGE(141);
P96D_TRACE_PAGE(142);
P96D_TRACE_PAGE(143);
P96D_TRACE_PAGE(144);
P96D_TRACE_PAGE(145);
P96D_TRACE_PAGE(146);
P96D_TRACE_PAGE(147);
P96D_TRACE_PAGE(148);
P96D_TRACE_PAGE(149);
P96D_TRACE_PAGE(150);
P96D_TRACE_PAGE(151);
P96D_TRACE_PAGE(152);
P96D_TRACE_PAGE(153);
P96D_TRACE_PAGE(154);
P96D_TRACE_PAGE(155);
P96D_TRACE_PAGE(156);
P96D_TRACE_PAGE(157);
P96D_TRACE_PAGE(158);
P96D_TRACE_PAGE(159);
P96D_TRACE_PAGE(160);
P96D_TRACE_PAGE(161);
P96D_TRACE_PAGE(162);
P96D_TRACE_PAGE(163);
P96D_TRACE_PAGE(164);
P96D_TRACE_PAGE(165);
P96D_TRACE_PAGE(166);
P96D_TRACE_PAGE(167);
P96D_TRACE_PAGE(168);
P96D_TRACE_PAGE(169);
P96D_TRACE_PAGE(170);
#undef P96D_TRACE_PAGE
static int
p96d_clock_page_sysctl(__unused struct sysctl_oid *o, __unused void *a,
 int b, struct sysctl_req *req)
{
 if (req->newptr) return EPERM;
 if (b < 0 || b >= 16) return EINVAL;
 char out[396];
 uint64_t h=__atomic_load_n(&p96d_clock_head,__ATOMIC_ACQUIRE);
 int used=snprintf(out,sizeof(out),"v=1 head=%llu page=%d rows=",(unsigned long long)h,b);
 if (used < 0 || used >= (int)sizeof(out)) return EOVERFLOW;
 for (unsigned i=0;i<2u;i++) {
  uint64_t offset=(uint64_t)b*2ull+i;
  if (offset>=h || offset>=P96D_CLOCK_N) break;
  uint64_t seq=h-offset;
  struct p96d_clock_rec *p=&p96d_clock_ring[(seq-1ull)%P96D_CLOCK_N];
  if (__atomic_load_n(&p->seq,__ATOMIC_ACQUIRE)!=seq) continue;
  uint64_t ticks=__atomic_load_n(&p->ticks,__ATOMIC_RELAXED);
  uint32_t ep=__atomic_load_n(&p->ep,__ATOMIC_RELAXED);
  uint32_t phase=__atomic_load_n(&p->phase,__ATOMIC_RELAXED);
  uint32_t q=__atomic_load_n(&p->quality,__ATOMIC_RELAXED);
  uint32_t a=__atomic_load_n(&p->pll_a,__ATOMIC_RELAXED);
  uint32_t b0=__atomic_load_n(&p->pll_b,__ATOMIC_RELAXED);
  uint32_t m=__atomic_load_n(&p->mux_a,__ATOMIC_RELAXED);
  uint32_t m0=__atomic_load_n(&p->mux_b,__ATOMIC_RELAXED);
  uint32_t pll=__atomic_load_n(&p->pll_khz,__ATOMIC_RELAXED);
  uint32_t ddr=__atomic_load_n(&p->ddr_khz,__ATOMIC_RELAXED);
  if (__atomic_load_n(&p->seq,__ATOMIC_ACQUIRE)!=seq) continue;
  int n=snprintf(out+used,sizeof(out)-(unsigned)used,
   "%s%llu:%llu:%u:%u:%x:%08x:%08x:%08x:%08x:%u:%u",
   used && out[used-1]!='=' ? "," : "",
   (unsigned long long)seq,(unsigned long long)ticks,ep,phase,q,
   a,b0,m,m0,pll,ddr);
  if (n < 0 || n >= (int)(sizeof(out)-(unsigned)used)) return EOVERFLOW;
  used += n;
 }
 if(out[used-1]=='=') {out[used++]='-';out[used]=0;}
 return SYSCTL_OUT(req,out,strlen(out)+1);
}
#define P96D_CLOCK_PAGE(N) SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_clock_page##N,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,N,p96d_clock_page_sysctl,"A","P1596-DIAG raw clock snapshots")
P96D_CLOCK_PAGE(0);
P96D_CLOCK_PAGE(1);
P96D_CLOCK_PAGE(2);
P96D_CLOCK_PAGE(3);
P96D_CLOCK_PAGE(4);
P96D_CLOCK_PAGE(5);
P96D_CLOCK_PAGE(6);
P96D_CLOCK_PAGE(7);
P96D_CLOCK_PAGE(8);
P96D_CLOCK_PAGE(9);
P96D_CLOCK_PAGE(10);
P96D_CLOCK_PAGE(11);
P96D_CLOCK_PAGE(12);
P96D_CLOCK_PAGE(13);
P96D_CLOCK_PAGE(14);
P96D_CLOCK_PAGE(15);
#undef P96D_CLOCK_PAGE
static int
p96d_block_sysctl(__unused struct sysctl_oid *o, __unused void *a,
 int b,struct sysctl_req *req)
{
 if (req->newptr) return EPERM;
 if (b < 0 || b > 1) return EINVAL;
 char out[320];
 int used=snprintf(out,sizeof(out),"v=1 page=%d mask=%x since=%llu ticks=",
  b,__atomic_load_n(&p96d_block_mask,__ATOMIC_RELAXED),
  (unsigned long long)__atomic_load_n(&p96d_block_since,__ATOMIC_RELAXED));
 for(int i=b*6;i<(b+1)*6 && i<11;i++) {
  int n=snprintf(out+used,sizeof(out)-(unsigned)used,
    "%s%d:%llu", i==b*6?"":",",i,
    (unsigned long long)__atomic_load_n(&p96d_block_ticks[i],__ATOMIC_RELAXED));
  if (n < 0 || n >= (int)(sizeof(out)-(unsigned)used)) return EOVERFLOW;
  used+=n;
 }
 return SYSCTL_OUT(req,out,strlen(out)+1);
}
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_trace_block0,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,0,p96d_block_sysctl,"A","P1596-DIAG overlapping blocker ticks page 0");
SYSCTL_PROC(_kern_hakios,OID_AUTO,p1596_trace_block1,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_KERN,NULL,1,p96d_block_sysctl,"A","P1596-DIAG overlapping blocker ticks page 1");
#endif
