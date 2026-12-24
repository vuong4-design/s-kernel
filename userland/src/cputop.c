/*
 * Which processes take the processors: every few seconds, the processor time each process was given since the
 * last look (user and system together), the most first, as one line for the run's log:
 *
 *   cputop: 25 s: 412% in all: backboardd[13] 96% SpringBoard[41] 88% WeatherWidget[131] 40% ...
 *
 * (100% is one core's whole time.) tools/frames.py says when the cores were all busy ("cores busy") while the
 * window server's frames came late; this says with whom it shared them. A process born since the last look counts
 * with all the time it has had.
 *
 *   usage: cputop [SECONDS [LOOKS]]     every SECONDS (default 5), LOOKS times (default: until the run ends)
 */
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <errno.h>
#include "p1274_user.h"
#include "p127542_audio.h"
#include "metalvk/p1564_init.h"
#include "s9_p1609_audio_opt.h"

/* libproc's, which the iPhoneOS SDK does not declare (XNU's bsd/sys/proc_info.h, libsyscall/wrappers/libproc) */
#define PROC_ALL_PIDS           1
#define PROC_PIDTASKINFO        4
struct proc_taskinfo {
	uint64_t pti_virtual_size;
	uint64_t pti_resident_size;
	uint64_t pti_total_user;        /* in mach_absolute_time's units */
	uint64_t pti_total_system;
	uint64_t pti_threads_user;
	uint64_t pti_threads_system;
	int32_t pti_policy;
	int32_t pti_faults;
	int32_t pti_pageins;
	int32_t pti_cow_faults;
	int32_t pti_messages_sent;
	int32_t pti_messages_received;
	int32_t pti_syscalls_mach;
	int32_t pti_syscalls_unix;
	int32_t pti_csw;
	int32_t pti_threadnum;
	int32_t pti_numrunning;
	int32_t pti_priority;
};
int proc_listpids(uint32_t type, uint32_t typeinfo, void *buffer, int buffersize);
int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int buffersize);
int proc_name(int pid, void *buffer, uint32_t buffersize);

/* The same libproc ABI already used by poster_cost. No new timer,
 * task_for_pid, thread suspension, stacks or register reads. Only an
 * already due cputop sample may collect eight bounded idle observations. */
#define P1552_TIDS 64
struct p1552_threadinfo {uint64_t user,system;int32_t cpu_usage,policy,run_state,flags,sleep_time,curpri,priority,maxpriority;char name[64];};
struct p1552_thread_row {uint64_t tid,user,system;};
static struct p1552_thread_row p1552_prev[P1552_TIDS],p1552_cur[P1552_TIDS];
static unsigned p1552_prev_n,p1552_looks,p1552_next_look=30;
static uint64_t p1552_prev_at;
static int p1552_prev_pid;
static bool p1553_thread_ids,p1553_prev_unique,p1557_pair_on,p1560_cpu_on,p1561_cpu_on,p1562_cpu_on,p1563_cpu_on,p1565_cpu_on,p1566_cpu_on,p1567_cpu_on,p1571_cpu_on;
static unsigned p1557_prev_look,p1557_retry_looks;
static bool p1557_pair_fresh(int pid,uint64_t at,unsigned look,uint32_t numer,uint32_t denom){
    return p1553_prev_unique && p1552_prev_n && p1552_prev_at &&
        pid==p1552_prev_pid && at>p1552_prev_at && look>=p1557_prev_look &&
        look-p1557_prev_look<=3u && numer && denom &&
        (double)(at-p1552_prev_at)*numer/denom<=15000000000.0;
}
static bool p1552_boot(void){
    char args[4096]={0};size_t n=sizeof(args)-1;
    if(sysctlbyname("kern.bootargs",args,&n,NULL,0)!=0 || n>=sizeof(args))return false;
    args[n]=0;
    for(const char *p=args;*p;p++)if((p==args || p[-1]==' ') && (!strncmp(p,"c52=1",5) || !strncmp(p,"c53=1",5) || !strncmp(p,"c54=1",5) || !strncmp(p,"c55=1",5) || !strncmp(p,"c56=1",5) || !strncmp(p,"c57=1",5) || !strncmp(p,"c58=1",5) || !strncmp(p,"c59=1",5) || !strncmp(p,"c60=1",5) || !strncmp(p,"c61=1",5) || !strncmp(p,"c62=1",5) || !strncmp(p,"c63=1",5) || !strncmp(p,"c64=1",5) || !strncmp(p,"c65=1",5) || !strncmp(p,"c66=1",5) || (!strncmp(p,"c67=1",5) || !strncmp(p,"c68=1",5))) && (!p[5] || p[5]==' ')){p1560_cpu_on=p[1]=='6';p1561_cpu_on=p[1]=='6' && p[2]!='0';p1567_cpu_on=p[1]=='6' && (p[2]=='7' || p[2]=='8');p1571_cpu_on=p[1]=='6' && p[2]=='8';p1566_cpu_on=p[1]=='6' && (p[2]=='6' || (p[2]=='7' || p[2]=='8'));p1565_cpu_on=p[1]=='6' && (p[2]=='5' || p[2]=='6' || (p[2]=='7' || p[2]=='8'));p1563_cpu_on=p[1]=='6' && (p[2]=='3' || p[2]=='4' || p[2]=='5' || p[2]=='6' || (p[2]=='7' || p[2]=='8'));p1562_cpu_on=p[1]=='6' && (p[2]=='2' || p[2]=='3' || p[2]=='4' || p[2]=='5' || p[2]=='6' || (p[2]=='7' || p[2]=='8'));p1553_thread_ids=p[2]=='3' || p[2]=='4' || p[2]=='5' || p[2]=='6' || (p[2]=='7' || p[2]=='8') || p[2]=='8' || p[2]=='9' || p[1]=='6';p1557_pair_on=(p[2]=='7' || p[2]=='8') || p[2]=='8' || p[2]=='9' || p[1]=='6';if(p[2]=='4')p1552_next_look=12;else if(p[2]=='5' || p[2]=='6' || (p[2]=='7' || p[2]=='8') || p[2]=='8' || p[2]=='9' || p[1]=='6')p1552_next_look=12;return true;}
    return false;
}
static void p1552_threads(int pid,uint64_t at){
    if(p1552_looks>=8u)return;
    p1552_looks++;
    uint64_t ids[P1552_TIDS]={0};
    bool unique=p1553_thread_ids;
    int bytes=proc_pidinfo(pid,unique?28:6,0,ids,sizeof(ids));
    if(unique && bytes<=0){unique=false;bytes=proc_pidinfo(pid,6,0,ids,sizeof(ids));}
    if(unique!=p1553_prev_unique){p1552_prev_n=0;p1552_prev_at=0;}
    unsigned count=bytes>0 && bytes<=(int)sizeof(ids) && bytes%(int)sizeof(ids[0])==0?(unsigned)bytes/sizeof(ids[0]):0;
    unsigned read=0,missing=0,matched=0;
    struct {uint64_t tid,du,ds;char name[65];int32_t run;} top[3]={{0}};
    for(unsigned i=0;i<count;i++){
        struct p1552_threadinfo t={0};
        if(!ids[i] || proc_pidinfo(pid,unique?15:5,ids[i],&t,sizeof(t))!=(int)sizeof(t)){missing++;continue;}
        p1552_cur[read++]=(struct p1552_thread_row){ids[i],t.user,t.system};
        if(pid!=p1552_prev_pid || at<=p1552_prev_at)continue;
        for(unsigned j=0;j<p1552_prev_n;j++){
            const struct p1552_thread_row *old=&p1552_prev[j];
            if(old->tid!=ids[i] || t.user<old->user || t.system<old->system)continue;
            uint64_t du=t.user-old->user,ds=t.system-old->system;
            matched++;
            for(unsigned k=0;k<3;k++)if(du+ds>top[k].du+top[k].ds){
                for(unsigned l=2;l>k;l--)top[l]=top[l-1];
                top[k].tid=ids[i];top[k].du=du;top[k].ds=ds;top[k].run=t.run_state;
                memcpy(top[k].name,t.name,64);top[k].name[64]=0;
                for(unsigned l=0;l<64 && top[k].name[l];l++){
                    unsigned char c=(unsigned char)top[k].name[l];if(c<=32 || c>=127 || c=='=')top[k].name[l]='_';
                }
                break;
            }
            break;
        }
    }
    uint64_t span=p1552_prev_at && pid==p1552_prev_pid && at>p1552_prev_at?at-p1552_prev_at:0;
    printf("p1552-idle: at=%llu pid=%d look=%u listed=%u read=%u matched=%u missing=%u truncated=%u span_ticks=%llu scope=libproc_raw_deltas_not_wakeups\n",
        (unsigned long long)at,pid,p1552_looks,count,read,matched,missing,bytes>=(int)sizeof(ids),(unsigned long long)span);
    for(unsigned k=0;k<3 && top[k].tid;k++)printf("p1552-idle-thread: at=%llu pid=%d tid=%llu user_raw=%llu sys_raw=%llu run=%d name=%s\n",
        (unsigned long long)at,pid,(unsigned long long)top[k].tid,(unsigned long long)top[k].du,(unsigned long long)top[k].ds,top[k].run,top[k].name[0]?top[k].name:"?");
    if(p1553_thread_ids)printf("p1553-idle-id: at=%llu pid=%d unique=%u scope=libproc_id_kind\n",(unsigned long long)at,pid,unique);
    p1553_prev_unique=unique;
    memcpy(p1552_prev,p1552_cur,read*sizeof(p1552_cur[0]));p1552_prev_n=read;p1552_prev_at=at;p1552_prev_pid=pid;
}

/* Bounded effective-priority snapshots in the already scheduled
 * process sampling window. Raw libproc cumulative time, not QoS class
 * or proof of the priority throughout an interval. */
static void p1566_priority_snapshot(int pid,uint64_t at,unsigned which){
    static unsigned looks[4];
    if(which>3 || pid<=0 || looks[which]>=(which>=2?1u:2u))return;
    looks[which]++;
    uint64_t ids[16]={0};int bytes=proc_pidinfo(pid,28,0,ids,sizeof(ids));
    unsigned count=bytes>0 && bytes<=(int)sizeof(ids) && bytes%(int)sizeof(ids[0])==0?(unsigned)bytes/sizeof(ids[0]):0;
    unsigned read=0,low=0,mid=0,high=0;
    for(unsigned i=0;i<count;i++){
        struct p1552_threadinfo t={0};
        if(!ids[i] || proc_pidinfo(pid,15,ids[i],&t,sizeof(t))!=(int)sizeof(t))continue;
        read++;if(t.curpri<=4)low++;else if(t.curpri<31)mid++;else high++;
        printf("p1566-priority: at=%llu pid=%d tid=%llu current=%d base=%d run=%d user_raw=%llu sys_raw=%llu scope=point_priority\n",
            (unsigned long long)at,pid,(unsigned long long)ids[i],t.curpri,t.priority,t.run_state,(unsigned long long)t.user,(unsigned long long)t.system);
    }
    printf("p1566-priority-summary: at=%llu pid=%d look=%u read=%u low=%u mid=%u high=%u truncated=%u scope=thread_counts_not_cpu_share\n",
        (unsigned long long)at,pid,looks[which],read,low,mid,high,bytes>=(int)sizeof(ids));
}
/* P1584: bounded pre-Metal thread deltas for exact PosterBoard. Use
 * unique IDs only, no stacks, IPC contents, suspend or new timer.
 * Sample begin/end are actual timestamps, not the older process look. */
static struct p1552_thread_row prior84[32];
static unsigned prior_count84,base_budget84=16,event_budget84=2;
static int prior_pid84;
static uint64_t prior_end84,next_boot84=320;
static void p1584_poster_threads(int pid,bool event,uint64_t boot_s,uint32_t numer,uint32_t denom){
    if(pid<=0 || !numer || !denom || (event?!event_budget84:(!base_budget84 || boot_s<next_boot84)))return;
    char name[64]={0};
    if(proc_name(pid,name,sizeof(name))<=0 || strcmp(name,"PosterBoard")){prior_count84=0;prior_end84=0;return;}
    if(event)event_budget84--;else {base_budget84--;next_boot84=boot_s+5;}
    uint64_t start=mach_absolute_time(),ids[32]={0};
    int bytes=proc_pidinfo(pid,28,0,ids,sizeof(ids));
    unsigned listed=bytes>0 && bytes<=(int)sizeof(ids) && bytes%(int)sizeof(ids[0])==0?(unsigned)bytes/sizeof(ids[0]):0;
    struct p1552_thread_row cur[32];
    struct {uint64_t tid,du,ds;int32_t run,pri;char name[65];} top[4]={{0}};
    bool fresh=prior_pid84==pid && prior_end84 && start>prior_end84 &&
        (double)(start-prior_end84)*numer/denom<=8000000000.0;
    unsigned read=0,matched=0;
    for(unsigned i=0;i<listed;i++){
        struct p1552_threadinfo t={0};
        if(!ids[i] || proc_pidinfo(pid,15,ids[i],&t,sizeof(t))!=(int)sizeof(t))continue;
        cur[read++]=(struct p1552_thread_row){ids[i],t.user,t.system};
        if(!fresh)continue;
        for(unsigned j=0;j<prior_count84;j++){
            const struct p1552_thread_row *old=&prior84[j];
            if(old->tid!=ids[i] || t.user<old->user || t.system<old->system)continue;
            uint64_t du=t.user-old->user,ds=t.system-old->system;matched++;
            for(unsigned k=0;k<4;k++)if(du+ds>top[k].du+top[k].ds){
                for(unsigned l=3;l>k;l--)top[l]=top[l-1];
                top[k].tid=ids[i];top[k].du=du;top[k].ds=ds;top[k].run=t.run_state;top[k].pri=t.curpri;
                memcpy(top[k].name,t.name,64);top[k].name[64]=0;
                for(unsigned l=0;l<64 && top[k].name[l];l++){unsigned char c=(unsigned char)top[k].name[l];if(c<=32 || c>=127 || c=='=')top[k].name[l]='_';}
                break;
            }
            break;
        }
    }
    uint64_t end=mach_absolute_time();
    printf("p1584-poster-thread-sample: pid=%d event=%u begin=%llu end=%llu prior_end=%llu fresh=%u listed=%u read=%u matched=%u truncated=%u scope=unique_thread_delta_not_callback\n",
      pid,(unsigned)event,(unsigned long long)start,(unsigned long long)end,(unsigned long long)(fresh?prior_end84:0),(unsigned)fresh,listed,read,matched,bytes>=(int)sizeof(ids));
    if(event)for(unsigned k=0;k<4 && top[k].tid;k++)printf("p1584-poster-thread: pid=%d at=%llu tid=%llu user_ns=%llu system_ns=%llu run=%d pri=%d name=%s\n",
      pid,(unsigned long long)end,(unsigned long long)top[k].tid,(unsigned long long)top[k].du,(unsigned long long)top[k].ds,top[k].run,top[k].pri,top[k].name[0]?top[k].name:"?");
    if(event)for(unsigned i=0;i<read;i++){
        bool matched85=false;
        if(fresh)for(unsigned j=0;j<prior_count84;j++)if(cur[i].tid==prior84[j].tid && cur[i].user>=prior84[j].user && cur[i].system>=prior84[j].system){matched85=true;break;}
        if(!matched85)printf("p1585-poster-unmatched: pid=%d at=%llu tid=%llu user_total_ns=%llu system_total_ns=%llu scope=cumulative_not_delta_or_birth\n",pid,(unsigned long long)end,(unsigned long long)cur[i].tid,(unsigned long long)cur[i].user,(unsigned long long)cur[i].system);
    }
    memcpy(prior84,cur,read*sizeof(cur[0]));prior_count84=read;prior_pid84=pid;prior_end84=end;
}
#define MAX_PROCS       2048
#define SHOWN           10

struct sample {
	int pid;
	uint64_t time;                  /* user + system, mach_absolute_time's units */
    uint64_t user,sys,resident,virt;
    int32_t faults,pageins,csw,threads,running,cow,sent,received,mach_calls,unix_calls;
    uint64_t identity85;unsigned target85;
};

static struct sample last[MAX_PROCS], now[MAX_PROCS];
static int last_count;
/* P1585: exact names, existing taskinfo snapshots. Extra metadata only:
 * proc_name up to 256 per look, unique-ID flavor17 only for selected names.
 * No new task CPU sample, timer, launchd hook or job configuration change. */
static const char *const p1585_names[]={"SpringBoard","launchd.darwin","launchd","mediaserverd","suggestd","healthd","Spotlight","duetexpertd","mDNSResponder","apsd","configd","sharingd","imagent","carkitd","UserEventAgent","wifid","dmd","remotemanagementd","locationd","backboardd","PosterBoard","runningboardd","dasd","contextstored","aggregated","syncdefaultsd","contactsdonatio","CloudKeychainPr","identityservice","amsengagementd","routined","chronod","cfprefsd","searchd","mobileassetd","containermanager","identityservices","assetsd","coreduetd","remindd","lsd","securityd","bluetoothd","passd"};
struct p1585_unique {uint8_t uuid[16];uint64_t unique,parent;int32_t version;uint32_t reserved;uint64_t spare[2];};
_Static_assert(sizeof(struct p1585_unique)==56,"PROC_PIDUNIQIDENTIFIERINFO ABI");
static unsigned p1585_target(const char *name){
    for(unsigned i=0;i<sizeof(p1585_names)/sizeof(*p1585_names);i++)
        if(!strcmp(name,p1585_names[i]))return i+1;
    return 0;
}
static bool p1585_delta_valid(const struct sample *a,const struct sample *b){
    return b && a->pid==b->pid && a->target85 && a->target85==b->target85 &&
        a->identity85 && a->identity85==b->identity85 && a->user>=b->user && a->sys>=b->sys;
}
static int p141_read_int(const char *name){int v=-1;size_t n=sizeof(v);return sysctlbyname(name,&v,&n,NULL,0)==0 && n==sizeof(v)?v:-1;}
static bool p141_focus(const char *n){
    return !strncmp(n,"CoreLocationVanilla",19) || !strncmp(n,"com.apple.WebKit.",17) ||
        !strcmp(n,"mediaserverd") || !strcmp(n,"backboardd") || !strcmp(n,"MobileSafari") ||
        !strcmp(n,"geod") || !strcmp(n,"locationd") || !strcmp(n,"trustd") || !strcmp(n,"amsengagementd") ||
        !strcmp(n,"mobileassetd") || !strcmp(n,"UserEventAgent") || !strcmp(n,"RemoteManagementAgent") || !strcmp(n,"remotemanagementd") || !strcmp(n,"bluetoothd") || strstr(n,"Poster")!=NULL;
}
/* P1607-v3: read-only per-thread CPU attribution for mediaserverd, backboardd,
 * WebKit.GPU, and WebKit.WebContent during active load. Uses the existing 5 s
 * cputop tick and libproc unique-ID ABI; zero extra wakeups. */
#define P1607_TOP_MAX 10u
struct p1607_thr_state {
    struct p1552_thread_row prev[P1552_TIDS];
    unsigned prev_n;
    int prev_pid;
    uint64_t prev_at;
};
static struct p1607_thr_state p1607_st_media, p1607_st_bb, p1607_st_wkgpu, p1607_st_wkweb;
static void p1607_proc_threads(struct p1607_thr_state *st, const char *tag, int pid, unsigned top_k, uint64_t at, uint32_t numer, uint32_t denom){
    if(pid<=0 || !numer || !denom){st->prev_n=0;st->prev_at=0;st->prev_pid=0;return;}
    if(top_k>P1607_TOP_MAX)top_k=P1607_TOP_MAX;
    uint64_t ids[P1552_TIDS]={0};
    int bytes=proc_pidinfo(pid,28,0,ids,sizeof(ids));
    unsigned listed=bytes>0 && bytes<=(int)sizeof(ids) && bytes%(int)sizeof(ids[0])==0?(unsigned)bytes/sizeof(ids[0]):0;
    struct p1552_thread_row cur[P1552_TIDS];
    struct {uint64_t tid,du,ds;int32_t pri;char name[65];} top[P1607_TOP_MAX]={{0}};
    uint64_t span_ns=(st->prev_pid==pid && st->prev_at && at>st->prev_at)?
        (uint64_t)((double)(at-st->prev_at)*numer/denom):0;
    bool fresh=span_ns>0 && span_ns<=15000000000ull;
    unsigned read=0,matched=0,new_n=0;
    uint64_t sum_du=0,sum_ds=0,new_tot_ns=0;
    for(unsigned i=0;i<listed;i++){
        struct p1552_threadinfo t={0};
        if(!ids[i] || proc_pidinfo(pid,15,ids[i],&t,sizeof(t))!=(int)sizeof(t))continue;
        cur[read++]=(struct p1552_thread_row){ids[i],t.user,t.system};
        if(!fresh)continue;
        bool hit=false;
        for(unsigned j=0;j<st->prev_n;j++){
            const struct p1552_thread_row *old=&st->prev[j];
            if(old->tid!=ids[i] || t.user<old->user || t.system<old->system)continue;
            uint64_t du=t.user-old->user,ds=t.system-old->system;
            hit=true;matched++;sum_du+=du;sum_ds+=ds;
            for(unsigned k=0;k<top_k;k++)if(du+ds>top[k].du+top[k].ds){
                for(unsigned l=top_k-1u;l>k;l--)top[l]=top[l-1u];
                top[k].tid=ids[i];top[k].du=du;top[k].ds=ds;top[k].pri=t.curpri;
                memcpy(top[k].name,t.name,64);top[k].name[64]=0;
                for(unsigned l=0;l<64 && top[k].name[l];l++){
                    unsigned char c=(unsigned char)top[k].name[l];
                    if(c<=32 || c>=127 || c=='=' || c==',' || c=='(' || c==')')top[k].name[l]='_';
                }
                break;
            }
            break;
        }
        if(!hit){new_n++;new_tot_ns+=t.user+t.system;}
    }
    if(fresh && matched){
        printf("%s pid=%d span_ms=%llu listed=%u read=%u matched=%u new_n=%u new_ms=%llu trunc=%u sum_u_ms=%llu sum_s_ms=%llu top=",
            tag,pid,(unsigned long long)(span_ns/1000000ull),listed,read,matched,new_n,
            (unsigned long long)(new_tot_ns/1000000ull),(unsigned)(bytes>=(int)sizeof(ids)),
            (unsigned long long)(sum_du/1000000ull),(unsigned long long)(sum_ds/1000000ull));
        for(unsigned k=0;k<top_k && top[k].tid;k++){
            if(k)printf(",");
            printf("%llu(%.36s,p%d,u%llu,s%llu)",(unsigned long long)top[k].tid,top[k].name[0]?top[k].name:"?",
                top[k].pri,(unsigned long long)(top[k].du/1000000ull),(unsigned long long)(top[k].ds/1000000ull));
        }
        printf("\n");
    }
    memcpy(st->prev,cur,read*sizeof(cur[0]));
    st->prev_n=read;st->prev_pid=pid;st->prev_at=at;
}
static void p1607_media_threads(int pid, uint64_t at, uint32_t numer, uint32_t denom){
    p1607_proc_threads(&p1607_st_media,"p1607-media-thr:",pid,10u,at,numer,denom);
}
/* Only metadata, never open, repair or delete the management database. */
static void p141_db_meta(void){
    const char *parents[]={"/var","/private/var","/private/var/mobile","/private/var/mobile/Library","/private/var/mobile/Library/Application Support","/private/var/mobile/Library/Application Support/com.apple.remotemanagementd"};
    for(unsigned i=0;i<sizeof(parents)/sizeof(parents[0]);i++){
        struct stat st;int e=lstat(parents[i],&st);
        if(e)printf("p127142-db-parent: item=%u errno=%d uid_self=%u\n",i,errno,(unsigned)geteuid());
        else printf("p127142-db-parent: item=%u mode=%o uid=%u gid=%u dev=%llu ino=%llu\n",i,(unsigned)st.st_mode,(unsigned)st.st_uid,(unsigned)st.st_gid,(unsigned long long)st.st_dev,(unsigned long long)st.st_ino);
        if(i==0 && !e && S_ISLNK(st.st_mode)){char link[128];ssize_t n=readlink(parents[i],link,sizeof(link)-1);if(n>=0){link[n]=0;printf("p127142-db-parent: var_link=%s\n",link);}}
    }
    const char *base="/var/mobile/Library/Application Support/com.apple.remotemanagementd";
    const char *suffix[]={"","/RMAdminStore-Local.sqlite","/RMAdminStore-Local.sqlite-wal","/RMAdminStore-Local.sqlite-shm"};
    for(unsigned i=0;i<4;i++){char path[256];struct stat st;snprintf(path,sizeof(path),"%s%s",base,suffix[i]);
        int e=lstat(path,&st);if(e)printf("p127141-db: item=%u errno=%d\n",i,errno);
        else printf("p127141-db: item=%u mode=%o uid=%u gid=%u size=%llu\n",i,(unsigned)st.st_mode,(unsigned)st.st_uid,(unsigned)st.st_gid,(unsigned long long)st.st_size);
    }
}
/* Poll-observed lifetime, not a launchd/DAS decision or exact spawn hook.
 * Names are mapped to stable scalar categories, never sent as free text. */
static unsigned p1274_process_code(const char *name)
{
    const char *names[]={"PosterBoard","CollectionsPoster","EmojiPosterExtension","WeatherPoster",
        "PridePosterExtension","GradientPosterExtension","PhotosPosterProvider","UnityPosterExtension",
        "ExtragalacticPoster","healthappd","DayStreamProces","HistoricalAnaly","dasd","runningboardd",
        "backboardd","SpringBoard","launchd","healthd","filecoordinationd","chronod","wifid","locationd"};
    if(!strcmp(name,"mediaserverd"))return 24u;
    for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++)
        if(!strcmp(name,names[i]) || ((i==10 || i==11 || i==16) && !strncmp(name,names[i],strlen(names[i]))))return i+1;
    return strstr(name,"Poster")?23u:0u;
}

struct share {
	int pid;
	uint64_t time;
};

static int
by_time(const void *a, const void *b)
{
	const struct share *x = a, *y = b;

	return x->time < y->time ? 1 : x->time > y->time ? -1 : 0;
}

static uint64_t
time_before(int pid, int *found,const struct sample **prior)
{
	for (int i = 0; i < last_count; i++) {
		if (last[i].pid == pid) {
			*found = 1;*prior=&last[i];
			return last[i].time;
		}
	}
	*found = 0;*prior=NULL;
	return 0;
}

/* Explicit USB request, persisted on the already running 5s sampler.
 * No boot mode is changed live. Atomic rename in a trusted root-owned dir. */
static void p12751_persist_next(void){
    if(p12751_boot_mode()<4 || geteuid()!=0)return;
    int next=-1,ack=-1;size_t n=sizeof(next);
    if(sysctlbyname("kern.hakios.p12751_next",&next,&n,NULL,0)!=0 || n!=sizeof(next) || next<0 || next>3)return;
    n=sizeof(ack);if(sysctlbyname("kern.hakios.p12751_ack",&ack,&n,NULL,0)!=0 || n!=sizeof(ack) || ack==next)return;
    const char *dir="/private/var/db";
    struct stat st;
    if(lstat(dir,&st)!=0 || !S_ISDIR(st.st_mode) || st.st_uid!=0 || (st.st_mode&0022))return;
    char path[]="/private/var/db/HakiosMetal.nextboot.XXXXXX";
    int fd=mkstemp(path);if(fd<0)return;
    char v[2]={(char)('0'+next),'\n'};
    bool ok=fchmod(fd,0600)==0 && write(fd,v,2)==2 && fsync(fd)==0;
    if(close(fd)!=0)ok=false;
    if(ok)ok=rename(path,"/private/var/db/HakiosMetal.nextboot")==0;
    if(!ok){unlink(path);return;}
    // Flush the containing directory if supported. File content was fsynced.
    int d=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(d>=0){(void)fsync(d);close(d);}
    if(sysctlbyname("kern.hakios.p12751_ack",NULL,NULL,&next,sizeof(next))==0)
        printf("P12751 nextboot persisted=%d (current mode unchanged)\n",next);
}
int
main(int argc, char **argv)
{
	unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 5, looks = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
	static int pids[MAX_PROCS];
	static struct share shares[MAX_PROCS];
	mach_timebase_info_data_t timebase;
	uint64_t start = mach_absolute_time(), before = start;

	if (seconds == 0) {
		seconds = 5;
	}
	mach_timebase_info(&timebase);
	setvbuf(stdout, NULL, _IOLBF, 0);
	/* The actual S9 image already runs this 5s sampler; thermald may exit
	 * when thermal_pressure is absent. No additional periodic idle wake. */
	bool p141=p141_read_int("kern.hakios.p127141_revision")==141;
    const bool p1552=looks==0 && seconds==5 && p1552_boot();
    unsigned p141_db_reports=0;
    unsigned p1560_fast_left=0;bool p1560_fast_used=false,p1563_window_used=false;
    unsigned p1576_birth_budget=32;
    unsigned p1585_looks_left=10;bool p1585_prev=false;
    unsigned p1577_prev_top=0,p1577_event_budget[3]={6,6,6};
    int poster84=0;bool poster_search84=false;
    // Reuse names/time from the existing top list, not additional libproc reads.
    const char *context82[6]={"runningboardd","dasd","SpringBoard","UserEventAgent","contextstored","backboardd"};
    struct {int pid;uint64_t ticks;} prior82[6]={{0}},current82[6]={{0}};
    uint64_t context_span82=0;
    // Four earlier top-list windows, only emitted on existing main entry.
    struct {uint64_t at,span;int pid[6];uint64_t ticks[6];} history83[4]={{0}};
    unsigned history_next83=0,history_count83=0;
    unsigned p1574_budget[3]={50,50,50},p1575_event_budget[3]={8,8,8};uint64_t p1575_last_second=UINT64_MAX;bool p1571_watch=false;
    bool audio_enabled=looks==0 && seconds<=5 && geteuid()==0 && audio_read("kern.hakios.p12754_revision")>=3;
	for (unsigned look = 0; looks == 0 || look <= looks; look++) {
		if(audio_enabled)audio_tick();
        p1571_watch=false;
		p12751_persist_next();
		uint64_t sample_begin=mach_absolute_time();
		int bytes = proc_listpids(PROC_ALL_PIDS, 0, pids, sizeof(pids)), count = 0, shown = 0;
		uint64_t at = mach_absolute_time(), all = 0;
        // Include a baseline before 14s and the next existing look after 45s.
        // No extra cadence. Wall clock is bracketed in monotonic ticks.
        double boot85=timebase.denom?(double)at*timebase.numer/timebase.denom/1e9:0;
        bool boot85_on=p1571_cpu_on && p1585_looks_left && boot85>=8 && boot85<51;
        unsigned names85=0,miss85=0,targets85=0;
        struct timeval wall85={0};struct tm local85={0};
        uint64_t clock_begin85=0,clock_end85=0;
        bool clock_ok85=false;
        if(boot85_on){
            p1585_looks_left--;
            clock_begin85=mach_absolute_time();
            int rc85=gettimeofday(&wall85,NULL);
            clock_end85=mach_absolute_time();
            clock_ok85=rc85==0 && localtime_r(&wall85.tv_sec,&local85)!=NULL &&
                wall85.tv_sec>0 && wall85.tv_usec>=0 && wall85.tv_usec<1000000;
        }
		for (int i = 0; i < bytes / (int)sizeof(int) && count < MAX_PROCS; i++) {
			struct proc_taskinfo info;

			if (pids[i] <= 0 || proc_pidinfo(pids[i], PROC_PIDTASKINFO, 0, &info, sizeof(info)) != sizeof(info)) {
				continue;
			}
			now[count].pid = pids[i];
			now[count].time = info.pti_total_user + info.pti_total_system;
            now[count].user=info.pti_total_user;now[count].sys=info.pti_total_system;
            now[count].faults=info.pti_faults;now[count].pageins=info.pti_pageins;now[count].csw=info.pti_csw;
            now[count].threads=info.pti_threadnum;now[count].running=info.pti_numrunning;
            now[count].resident=info.pti_resident_size;now[count].virt=info.pti_virtual_size;
            now[count].cow=info.pti_cow_faults;now[count].sent=info.pti_messages_sent;now[count].received=info.pti_messages_received;
            now[count].mach_calls=info.pti_syscalls_mach;now[count].unix_calls=info.pti_syscalls_unix;
            now[count].target85=0;now[count].identity85=0;
            if(boot85_on && names85<256){
                names85++;
                char name85[64]={0};
                if(proc_name(now[count].pid,name85,sizeof(name85))>0){
                    unsigned t85=p1585_target(name85);now[count].target85=t85;
                    if(t85){
                        targets85++;
                        struct p1585_unique id85={0};
                        if(proc_pidinfo(now[count].pid,17,0,&id85,sizeof(id85))==(int)sizeof(id85))
                            now[count].identity85=id85.unique;
                    }
                }else miss85++;
            }
			count++;
		}
        if(boot85_on){
            uint64_t cpu_end85=mach_absolute_time();
            printf("p1585-xpc-clock: at=%llu before=%llu clock_begin=%llu clock_end=%llu wall_sec=%llu wall_usec=%u offset_sec=%ld valid=%u numer=%u denom=%u sample_end=%llu processes=%d names=%u name_miss=%u targets=%u truncated=%u scope=existing_cpu_look\n",
              (unsigned long long)at,(unsigned long long)before,(unsigned long long)clock_begin85,(unsigned long long)clock_end85,(unsigned long long)(clock_ok85?wall85.tv_sec:0),(unsigned)(clock_ok85?wall85.tv_usec:0),clock_ok85?(long)local85.tm_gmtoff:0L,(unsigned)clock_ok85,timebase.numer,timebase.denom,(unsigned long long)cpu_end85,count,names85,miss85,targets85,(unsigned)(bytes>=(int)sizeof(pids)||names85<(unsigned)count));
            for(int i85=0;i85<count;i85++){
                const struct sample *a=&now[i85],*b=NULL;int found85=0;
                if(!a->target85)continue;
                (void)time_before(a->pid,&found85,&b);
                bool valid85=p1585_prev && p1585_delta_valid(a,b);
                bool msg85=valid85 && b->sent>=0 && b->received>=0 && a->sent>=b->sent && a->received>=b->received;
                bool work87=valid85 && b->faults>=0 && b->pageins>=0 && b->cow>=0 && b->csw>=0 && b->mach_calls>=0 && b->unix_calls>=0 &&
                    a->faults>=b->faults && a->pageins>=b->pageins && a->cow>=b->cow && a->csw>=b->csw && a->mach_calls>=b->mach_calls && a->unix_calls>=b->unix_calls;
                printf("p1585-xpc-cpu: at=%llu before=%llu pid=%d proc=%s identity=%llu valid=%u user_ticks=%llu sys_ticks=%llu msg_valid=%u sent=%d recv=%d work_valid=%u faults=%d pageins=%d cow=%d csw=%d mach_calls=%d unix_calls=%d scope=taskinfo_delta_not_xpc_count\n",
                  (unsigned long long)at,(unsigned long long)before,a->pid,p1585_names[a->target85-1],(unsigned long long)a->identity85,(unsigned)valid85,(unsigned long long)(valid85?a->user-b->user:0),(unsigned long long)(valid85?a->sys-b->sys:0),(unsigned)msg85,msg85?a->sent-b->sent:0,msg85?a->received-b->received:0,
                  (unsigned)work87,work87?a->faults-b->faults:0,work87?a->pageins-b->pageins:0,work87?a->cow-b->cow:0,work87?a->csw-b->csw:0,work87?a->mach_calls-b->mach_calls:0,work87?a->unix_calls-b->unix_calls:0);
            }
        }
        p1585_prev=boot85_on;
		if (look > 0) {
			int n = 0;
			const bool p1274_observe=p1274_user_observing();
            const bool p12751_observe=p12751_boot_mode()>=0;
            unsigned detailed=0,p141_detailed=0;

			for (int i = 0; i < count; i++) {
				int found;
				const struct sample *prior=NULL;
				uint64_t then = time_before(now[i].pid, &found,&prior);
                if(p1571_cpu_on && !found && p1576_birth_budget &&
                   at>=before && (double)at*timebase.numer/timebase.denom>=300000000000.0 &&
                   (double)at*timebase.numer/timebase.denom<450000000000.0){
                    char name76[64]={};
                    if(proc_name(now[i].pid,name76,sizeof(name76))>0 && p1565_poster_rank(name76)){
                        p1576_birth_budget--;
                        printf("p1576-poster-seen: at=%llu prior_at=%llu pid=%d proc=%s cpu_ticks=%llu scope=new_to_sampler_not_launch_time\n",
                          (unsigned long long)at,(unsigned long long)before,now[i].pid,name76,(unsigned long long)now[i].time);
                    }
                }
				if((p1274_observe || p12751_observe) && (!found || now[i].time>then)){
					char name[64]={0};
					if(proc_name(now[i].pid,name,sizeof(name))>0){
                        if(p1571_cpu_on && !strcmp(name,"PosterBoard"))poster84=now[i].pid;
						unsigned code=p1274_process_code(name);
						if(p12751_observe && detailed<12 && (code<=9 || code==13 || code==14 || code==23 || code==24) && code &&
                            now[i].time>then && now[i].time-then>(at-before)/20){
                            bool valid=prior && now[i].user>=prior->user && now[i].sys>=prior->sys &&
                              prior->faults>=0 && prior->pageins>=0 && prior->csw>=0 &&
                              now[i].faults>=prior->faults && now[i].pageins>=prior->pageins && now[i].csw>=prior->csw;
                            printf("P12751 cpu at=%llu pid=%d code=%u user=%llu sys=%llu faults=%d pageins=%d csw=%d threads=%d running=%d valid=%u\n",
                              (unsigned long long)at,now[i].pid,code,
                              (unsigned long long)(valid?now[i].user-prior->user:0),
                              (unsigned long long)(valid?now[i].sys-prior->sys:0),
                              valid?now[i].faults-prior->faults:0,valid?now[i].pageins-prior->pageins:0,valid?now[i].csw-prior->csw:0,
                              now[i].threads,now[i].running,valid?1:0);
                            printf("P12752 mem at=%llu pid=%d code=%u rss=%llu vsize=%llu cow_total=%d sent_total=%d recv_total=%d\n",
                                (unsigned long long)at,now[i].pid,code,(unsigned long long)now[i].resident,
                                (unsigned long long)now[i].virt,now[i].cow,now[i].sent,now[i].received);
                            detailed++;
                        }
                        if(p1274_observe && code && (!found || now[i].time>then))
							(void)p1274_emit(4,code,(uint64_t)now[i].pid,
							    now[i].time>=then?now[i].time-then:0,now[i].time,
							    found?0:1,at-before,at);
					}
				}

				if(p141 && p141_detailed<12 && now[i].time>then && now[i].time-then>(at-before)/20){
                    char pname[80]={0};
                    if(proc_name(now[i].pid,pname,sizeof(pname))>0 && p141_focus(pname)){
                        bool valid=prior && now[i].user>=prior->user && now[i].sys>=prior->sys &&
                           now[i].sent>=prior->sent && now[i].received>=prior->received && now[i].csw>=prior->csw && now[i].pageins>=prior->pageins;
                        printf("p127141-cpu: ticks=%llu pid=%d proc=%s user_ticks=%llu sys_ticks=%llu sent=%d recv=%d csw=%d pageins=%d threads=%d running=%d valid=%u\n",
                           (unsigned long long)at,now[i].pid,pname,(unsigned long long)(valid?now[i].user-prior->user:0),
                           (unsigned long long)(valid?now[i].sys-prior->sys:0),valid?now[i].sent-prior->sent:0,
                           valid?now[i].received-prior->received:0,valid?now[i].csw-prior->csw:0,
                           valid?now[i].pageins-prior->pageins:0,now[i].threads,now[i].running,valid?1:0);
                        if(valid && s9_p1609_sys_focus(pname) &&
                           now[i].mach_calls>=prior->mach_calls && now[i].unix_calls>=prior->unix_calls &&
                           now[i].faults>=prior->faults && now[i].cow>=prior->cow){
                            uint64_t sys_us=timebase.denom?(uint64_t)((double)(now[i].sys-prior->sys)*timebase.numer/timebase.denom/1000.0):0ull;
                            printf("p1609-sys: pid=%d proc=%s mach=%d unix=%d faults=%d cow=%d sent=%d recv=%d csw=%d sys_us=%llu\n",
                                now[i].pid,pname,now[i].mach_calls-prior->mach_calls,now[i].unix_calls-prior->unix_calls,
                                now[i].faults-prior->faults,now[i].cow-prior->cow,
                                now[i].sent-prior->sent,now[i].received-prior->received,
                                now[i].csw-prior->csw,(unsigned long long)sys_us);
                        }
                        p141_detailed++;
                    }
                }
                if (now[i].time > then) {
					shares[n].pid = now[i].pid;
					shares[n].time = now[i].time - then;
					all += shares[n].time;
					n++;
				}
			}
			qsort(shares, (size_t)n, sizeof(shares[0]), by_time);
			/* the shares as percent of one core over the time between the looks (both in mach_absolute_time's units) */
			double span = (double)(at - before);
			printf("cputop: %llu s: %.0f%% in all:", (unsigned long long)((at - start) * timebase.numer / timebase.denom / 1000000000ull),
			    span > 0 ? 100.0 * (double)all / span : 0);
            int p1552_backboard=0,p1566_poster=0,p1566_running=0,p1607_media_pid=0,p1607_bb_pid=0,p1607_wkgpu_pid=0,p1607_wkweb_pid=0;double p1562_poster_percent=0;
            unsigned p1577_top=0;int p1577_pid[8]={0};
            memset(current82,0,sizeof(current82));
			for (int i = 0; i < n && shown < SHOWN; i++) {
				char name[64] = "?";
				double percent = span > 0 ? 100.0 * (double)shares[i].time / span : 0;

				if (percent < 1) {
					break;
				}
				proc_name(shares[i].pid, name, sizeof(name));
                if(p1571_cpu_on && !strcmp(name,"PosterBoard"))poster84=shares[i].pid;
                if(p1562_cpu_on && (strstr(name,"Poster") || !strcmp(name,"PosterBoard")))p1562_poster_percent+=percent;
                if(p1571_cpu_on)for(unsigned c82=0;c82<6;c82++)
                    if(!strcmp(name,context82[c82])){current82[c82].pid=shares[i].pid;current82[c82].ticks=shares[i].time;break;}
                if(p1571_cpu_on && percent>=5.0){
                    unsigned rank77=p1565_poster_rank(name);
                    if(rank77){p1577_top|=1u<<(rank77-1);p1577_pid[rank77-1]=shares[i].pid;}
                }
                if(p1552 && !strcmp(name,"backboardd"))p1552_backboard=shares[i].pid;
                if(!p1607_media_pid && percent>=10.0 && !strcmp(name,"mediaserverd"))p1607_media_pid=shares[i].pid;
                if(!p1607_bb_pid && percent>=8.0 && !strcmp(name,"backboardd"))p1607_bb_pid=shares[i].pid;
                if(!p1607_wkgpu_pid && percent>=8.0 && !strcmp(name,"com.apple.WebKit.GPU"))p1607_wkgpu_pid=shares[i].pid;
                if(!p1607_wkweb_pid && percent>=8.0 && !strcmp(name,"com.apple.WebKit.WebContent"))p1607_wkweb_pid=shares[i].pid;
                if(p1566_cpu_on && percent>=10.0){if(!strcmp(name,"PosterBoard"))p1566_poster=shares[i].pid;else if(!strcmp(name,"runningboardd"))p1566_running=shares[i].pid;}
				printf(" %s[%d] %.0f%%", name, shares[i].pid, percent);
				shown++;
			}
			printf("\n");
            p1607_media_threads(p1607_media_pid,at,timebase.numer,timebase.denom);
            p1607_proc_threads(&p1607_st_bb,"p1607-bb-thr:",p1607_bb_pid,8u,at,timebase.numer,timebase.denom);
            p1607_proc_threads(&p1607_st_wkgpu,"p1607-wkgpu-thr:",p1607_wkgpu_pid,8u,at,timebase.numer,timebase.denom);
            p1607_proc_threads(&p1607_st_wkweb,"p1607-wkweb-thr:",p1607_wkweb_pid,8u,at,timebase.numer,timebase.denom);
            /* c63 reserves a boot-age window even if an idle pair is
             * incomplete; discard that baseline before fast sampling. */
            if(p1560_cpu_on && (p1563_cpu_on || p1552_looks>=8u || (p1561_cpu_on && !(p1552_looks%2u))) && span>0){
                uint64_t age_s=(at-start)*timebase.numer/timebase.denom/1000000000ull;
                uint64_t boot_s=at*timebase.numer/timebase.denom/1000000000ull;
                if(p1563_cpu_on && !p1563_window_used && boot_s>=320 && boot_s<350){
                    int mc=p141_read_int("kern.hakios.thermal_max_mc");
                    if(mc>=1000 && mc<67000){p1563_window_used=true;p1560_fast_left=(unsigned)(350-boot_s);p1560_fast_used=true;
                        if(p1565_cpu_on)p1560_fast_left=40u; /* still bounded by boot350s and thermal guard */
                        p1552_prev_n=0;p1552_prev_at=0;p1557_retry_looks=0;
                        printf("p1563-poster-window: at=%llu boot_s=%llu left=%u scope=scheduled_process_sampling\n",(unsigned long long)at,(unsigned long long)boot_s,p1560_fast_left);}
                }
                if(!p1563_cpu_on && !p1560_fast_used && age_s>=(p1561_cpu_on?240u:300u) && age_s<=480 && (p1562_cpu_on?p1562_poster_percent>=18.0:(double)all/span>=0.18)){
                    int mc=p141_read_int("kern.hakios.thermal_max_mc");
                    if(mc>=1000 && mc<67000){p1560_fast_used=true;p1560_fast_left=20;
                        if(p1562_cpu_on)printf("p1562-poster-burst: at=%llu poster_percent=%.1f scope=top_processes_one_core\n",(unsigned long long)at,p1562_poster_percent);}
                }
                if(p1560_fast_left){
                    int mc=p141_read_int("kern.hakios.thermal_max_mc");
                    if(mc<1000 || mc>=67000 || (p1563_cpu_on && boot_s>=350))p1560_fast_left=0;
                    else printf("p1560-burst: at=%llu span_ticks=%llu total_ticks=%llu left=%u hottest=%d scope=process_cpu_not_wakeups\n",
                        (unsigned long long)at,(unsigned long long)(at-before),(unsigned long long)all,p1560_fast_left,mc);
                }
            }
            /* Separate bounded late reserve: P1570's first trace expired
             * at 346s, before its 378s burst. No extra work when hot. */
            if(p1571_cpu_on && span>0){
                uint64_t boot_s=at*timebase.numer/timebase.denom/1000000000ull;
                if(boot_s>=300 && boot_s<450){
                    unsigned slot74=(unsigned)((boot_s-300)/50);
                    int mc=p141_read_int("kern.hakios.thermal_max_mc");
                    if(mc>=1000 && mc<67000){
                        p1571_watch=true;
                        /* Reuse the already collected proc_taskinfo samples.
                         * A new bit is a top-list share crossing, NOT a spawn
                         * or proof of a specific IPC request. No new thread
                         * reads, syscalls, sampling cadence or scheduler policy. */
                        unsigned entered77=p1577_top & ~p1577_prev_top;
                        if(entered77 && p1577_event_budget[slot74]){
                            p1577_event_budget[slot74]--;
                            if(entered77&1u){
                                printf("p1582-context: at=%llu prior_at=%llu prior_span=%llu span=%llu scope=top_list_pid_ticks_prior_current_not_ipc",(unsigned long long)at,(unsigned long long)before,(unsigned long long)context_span82,(unsigned long long)(at-before));
                                for(unsigned c82=0;c82<6;c82++)
                                    printf(" %s=%d/%llu/%d/%llu",context82[c82],prior82[c82].pid,(unsigned long long)prior82[c82].ticks,current82[c82].pid,(unsigned long long)current82[c82].ticks);
                                printf("\n");
                                for(unsigned h83=0;h83<history_count83;h83++){
                                    unsigned k83=(history_next83+4-history_count83+h83)%4;
                                    printf("p1583-context-history: at=%llu event_at=%llu span=%llu scope=prior_top_list_not_ipc",(unsigned long long)history83[k83].at,(unsigned long long)at,(unsigned long long)history83[k83].span);
                                    for(unsigned c83=0;c83<6;c83++)
                                        printf(" %s=%d/%llu",context82[c83],history83[k83].pid[c83],(unsigned long long)history83[k83].ticks[c83]);
                                    printf("\n");
                                }
                            }
                            printf("p1577-reactivation: at=%llu prior_at=%llu mask=%02x entered=%02x left=%u hottest=%d scope=top_share_crossing_not_callback\n",
                              (unsigned long long)at,(unsigned long long)before,p1577_top,entered77,p1577_event_budget[slot74],mc);
                            for(unsigned r77=0;r77<8;r77++)if(p1577_pid[r77]){
                                int found77=0;const struct sample *prev77=NULL;
                                (void)time_before(p1577_pid[r77],&found77,&prev77);
                                for(int i77=0;i77<count;i77++)if(now[i77].pid==p1577_pid[r77]){
                                    const struct sample *q77=&now[i77];
                                    bool valid77=found77 && prev77 && q77->user>=prev77->user && q77->sys>=prev77->sys &&
                                      prev77->sent>=0 && prev77->received>=0 && prev77->faults>=0 && prev77->csw>=0 &&
                                      q77->sent>=prev77->sent && q77->received>=prev77->received &&
                                      q77->faults>=prev77->faults && q77->csw>=prev77->csw;
                                    printf("p1577-reactivation-pid: at=%llu rank=%u pid=%d prior_pid_seen=%u valid=%u user_ticks=%llu sys_ticks=%llu sent=%d recv=%d faults=%d csw=%d threads=%d running=%d scope=proc_taskinfo_delta\n",
                                      (unsigned long long)at,r77+1,p1577_pid[r77],(unsigned)found77,(unsigned)valid77,
                                      (unsigned long long)(valid77?q77->user-prev77->user:0),(unsigned long long)(valid77?q77->sys-prev77->sys:0),
                                      valid77?q77->sent-prev77->sent:0,valid77?q77->received-prev77->received:0,
                                      valid77?q77->faults-prev77->faults:0,valid77?q77->csw-prev77->csw:0,q77->threads,q77->running);
                                    break;
                                }
                            }
                        }
                        bool regular75=p1575_last_second!=boot_s && p1574_budget[slot74];
                        bool event75=!regular75 && p1575_event_budget[slot74] && p1562_poster_percent>=18.0;
                        if(regular75 || event75){
                            if(regular75){p1575_last_second=boot_s;p1574_budget[slot74]--;}
                            else p1575_event_budget[slot74]--;
                            printf("p1575-burst: at=%llu boot_s=%llu span_ticks=%llu total_ticks=%llu poster_pct=%.1f left=%u event_left=%u event=%u hottest=%d scope=per_second_plus_event_reserve\n",
                                (unsigned long long)at,(unsigned long long)boot_s,(unsigned long long)(at-before),(unsigned long long)all,p1562_poster_percent,p1574_budget[slot74],p1575_event_budget[slot74],(unsigned)event75,mc);
                        }
                    }
                }
            }
            // Same scheduled process look; cool window only. One bounded name
            // discovery if the already observed process names have no main PID.
            if(p1571_watch && span>0){
                uint64_t boot84=at*timebase.numer/timebase.denom/1000000000ull;
                bool event84=(p1577_top&1u) && !(p1577_prev_top&1u);
                if(boot84>=320 && boot84<400 && ((event84 && event_budget84) || (!event84 && base_budget84 && boot84>=next_boot84))){
                    int mc84=p141_read_int("kern.hakios.thermal_max_mc");
                    if(event84 && !(mc84>=1000 && mc84<64000))
                        printf("p1586-poster-guard: at=%llu pid=%d hottest=%d scope=existing_process_event_thread_sample_refused\n",(unsigned long long)at,p1577_pid[0],mc84);
                    if(mc84>=1000 && mc84<64000){
                        if(event84 && p1577_pid[0])poster84=p1577_pid[0];
                        if(!poster84 && !poster_search84){
                            poster_search84=true;
                            for(int i84=0;i84<count && i84<256;i84++){char n84[64]={0};
                                if(proc_name(now[i84].pid,n84,sizeof(n84))>0 && !strcmp(n84,"PosterBoard")){poster84=now[i84].pid;break;}}
                        }
                        p1584_poster_threads(poster84,event84,boot84,timebase.numer,timebase.denom);
                    }
                    if(!event84)next_boot84=boot84+5;
                }
            }
            p1577_prev_top=p1577_top;
            memcpy(prior82,current82,sizeof(prior82));context_span82=at-before;
            if(p1571_cpu_on && span>0){
                history83[history_next83].at=at;history83[history_next83].span=at-before;
                for(unsigned c83=0;c83<6;c83++){
                    history83[history_next83].pid[c83]=current82[c83].pid;
                    history83[history_next83].ticks[c83]=current82[c83].ticks;
                }
                history_next83=(history_next83+1)%4;
                if(history_count83<4)history_count83++;
            }
            if(p1566_cpu_on && (p1566_poster || p1566_running) && span>0){
                uint64_t boot_s=at*timebase.numer/timebase.denom/1000000000ull;
                bool late=(p1560_fast_left && boot_s>=330 && boot_s<345) || (p1571_watch && p1562_poster_percent>=18.0);
                bool early=p1567_cpu_on && boot_s>=100 && boot_s<240;
                if(late || early){int mc=p141_read_int("kern.hakios.thermal_max_mc");if(mc>=1000 && mc<64000){p1566_priority_snapshot(p1566_poster,at,late?0u:2u);p1566_priority_snapshot(p1566_running,at,late?1u:3u);}}
            }
            bool p1552_sampled=false;
            if(p1552 && !p1560_fast_left && p1552_looks<8u && look>=p1552_next_look && p1552_backboard && span>0 && (double)all/span<=0.30 &&
               p141_read_int("kern.hakios.p1552_profile")==1 && p141_read_int("kern.hakios.hi_display_requested")==1){
                int mc=p141_read_int("kern.hakios.thermal_max_mc");
                if(mc>=1000 && mc<67000){
                    if(p1557_pair_on && !p1557_pair_fresh(p1552_backboard,at,look,timebase.numer,timebase.denom)){
                        p1552_prev_n=0;p1552_prev_at=0;
                    }
                    p1552_threads(p1552_backboard,at);p1552_sampled=true;
                    p1552_next_look=look+(p1552_looks%2u?1u:12u);
                    p1557_prev_look=look;p1557_retry_looks=0; }
            }
            if(!p1552_sampled){
                /* A transient thermal/quiet gate can skip one or two 5s
                 * looks. Preserve only a unique-ID, same-pid baseline
                 * for <=15s; never use stale or legacy thread handles. */
                bool keep=p1557_pair_on && p1557_pair_fresh(p1552_backboard,at,look,timebase.numer,timebase.denom) &&
                    look-p1557_prev_look<=2u &&
                    p1552_looks%2u && p1557_retry_looks<2u;
                if(keep){p1557_retry_looks++;p1552_next_look=look+1u;}
                else {p1552_prev_n=0;p1552_prev_at=0;p1557_retry_looks=0;}
            }
			printf("cputop-meta: ticks=%llu sample_ticks=%llu processes=%d truncated=%u\n",
			    (unsigned long long)at,(unsigned long long)(mach_absolute_time()-sample_begin),count,bytes>=(int)sizeof(pids)?1u:0u);
		}
        if(p141 && p141_db_reports<2 && look>= (p141_db_reports?24u:6u)){
            int mc=p141_read_int("kern.hakios.thermal_max_mc");
            if(mc>=1000 && mc<74000){p141_db_meta();p141_db_reports++;}
        }
		memcpy(last, now, sizeof(now[0]) * (size_t)count);
		last_count = count;
		before = at;
		if (looks != 0 && look == looks) {
			break;
		}
		/* Only a live, explicitly requested child adds 1s watchdog ticks.
		 * Keep the ordinary cputop sampling cadence unchanged. */
		unsigned left=seconds;
        uint64_t p1565_boot_s=at*timebase.numer/timebase.denom/1000000000ull;
        if(p1565_cpu_on && p1560_fast_left && p1565_boot_s>=330 && p1565_boot_s<345 && !(audio_enabled && audio_child)){
            p1560_fast_left--;usleep(500000);continue;
        }
        if(p1560_fast_left){left=1;p1560_fast_left--;}
        if(p1571_watch)left=1;
		while(audio_enabled && audio_child && left){sleep(1);left--;audio_tick();}
		if(left)sleep(left);
	}
	return 0;
}
