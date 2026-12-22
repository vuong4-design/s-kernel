# xnu/fork.sh: sourced by xnu/apply.sh and xnu/apply-series.sh (HERE set). The kernel tree comes from Scion-Project/xnu, a fork
# of Apple's repository, where Scion's changes are ordinary commits on Apple's tags (docs/xnu-fork.md): the profile names the
# fork, its branch and the commit a build takes (profiles/*.conf: xnu_fork, fork_branch, fork_commit). What may not be in git
# (the Kernel Debug Kit's headers) is staged at build time by the profile's fork_stage scripts.
#   XNU_FORK_URL               where to fetch the fork from (default the profile's xnu_fork; a clone that has the commit will do)
# A profile that names no fork_commit does not build.
_scion_profile_get() { OS_PROFILE_QUIET=1 python3 "$HERE/../tools/os-profile.py" get "$1" 2>/dev/null; }
FORK_COMMIT=$(_scion_profile_get fork_commit || true)
[ -n "$FORK_COMMIT" ] || { echo "fork: the profile $(OS_PROFILE_QUIET=1 python3 "$HERE/../tools/os-profile.py" name) names no fork_commit: the kernel tree is a commit of Scion-Project/xnu (docs/xnu-fork.md)" >&2; exit 1; }
# fork_checkout DIR: DIR is the fork at the profile's commit, on the branch "hakios", and the current directory
fork_checkout() {
	local url=${XNU_FORK_URL:-$(_scion_profile_get xnu_fork)} branch=$(_scion_profile_get fork_branch || true) s
	git init -q "$1"
	cd "$1"
	git remote add origin "$url"
	git fetch -q --depth 1 origin "$FORK_COMMIT"
	git checkout -q -b hakios FETCH_HEAD
	[ "$(git rev-parse HEAD)" = "$FORK_COMMIT" ] || { echo "fork: $url gave $(git rev-parse HEAD), expected $FORK_COMMIT" >&2; return 1; }
	echo 'BUILD/' >> .git/info/exclude
	for s in $(_scion_profile_get fork_stage || true); do
		MACHINE_CONFIG=$(_scion_profile_get machine) MACOS_VERSION=${MACOS_VERSION:-26.5} bash "$HERE/../$s" ||
			{ echo "fork: $s failed" >&2; return 1; }
		git ls-files --others --exclude-standard | sed 's|^|/|' >> .git/info/exclude   # staged, not the fork's: kept out of git status
	done
	# this repository's files the tree takes (fork_copy: "SOURCE TARGET" lines): shared drivers that live here, not in the fork
	s=$(_scion_profile_get fork_copy || true)
	if [ -n "$s" ]; then
		grep -v '^#' "$HERE/../$s" | while read -r src dst; do
			[ -n "$src" ] || continue
			mkdir -p "$(dirname "$dst")" && cp -p "$HERE/../$src" "$dst" || { echo "fork: copy $src $dst failed" >&2; exit 1; }
			echo "/$dst" >> .git/info/exclude
		done || return 1
	fi
	# Only the profile with the paired P12 CPU overlay owns these symbols.
	if [ "$s" = profiles/ios-16.5.copy ]; then
		python3 "$HERE/p124-gic-observer.py" osfmk/arm64/gic_v3_irq.c || return 1
		python3 "$HERE/p1241-timer-observer.py" osfmk/arm/arm_timer.c osfmk/arm/rtclock.c || return 1
		python3 "$HERE/p125-timer-observer.py" . || return 1
		python3 "$HERE/p1605-resume-trace.py" osfmk/arm64/start.s osfmk/arm/arm_init.c osfmk/arm64/gic_v3_irq.c || return 1
		if [ "$branch" = s9/p1271462-sleep-guard ]; then
			grep -Fq 'hakios_p1271462_xnu_api(void){return 1462;}' iokit/Kernel/MiniIOMobileFramebuffer.cpp || return 1
			grep -Fq 'P1462PresentLease lease;' iokit/Kernel/MiniIOMobileFramebuffer.cpp || return 1
		fi
		node "$HERE/p12714-vsync.mjs" iokit/Kernel/MiniIOMobileFramebuffer.cpp || return 1
		if [ "$branch" = s9/p1271462-sleep-guard ]; then
			node "$HERE/p127149-present.mjs" iokit/Kernel/MiniIOMobileFramebuffer.cpp || return 1
			node "$HERE/p1523-apfs-cursor.mjs" . || return 1
			node "$HERE/p1529-apfs-qual.mjs" . || return 1
			node "$HERE/p1534-apfs-lease.mjs" . || return 1
			node "$HERE/p15371-apfs-roots.mjs" . || return 1
			node "$HERE/p1545-surface-provenance.mjs" iokit/Kernel/MiniIOSurface.cpp || return 1
			node "$HERE/p1562-poster-fault.mjs" osfmk/arm64/sleh.c || return 1
			node "$HERE/p1563-poster-exception.mjs" osfmk/arm64/user_exception_trace.c || return 1
			node "$HERE/p1566-scheduler.mjs" osfmk/kern/sched_prim.c || return 1
			node "$HERE/p1582-iobmd.mjs" iokit/Kernel/IOBufferMemoryDescriptor.cpp || return 1
			node "$HERE/p1583-iomd.mjs" iokit/Kernel/IOMemoryDescriptor.cpp || return 1
			node "$HERE/p1584-named-entry.mjs" iokit/Kernel/IOMemoryDescriptor.cpp || return 1
			node "$HERE/p1584-vm-entry.mjs" osfmk/vm/vm_user.c || return 1
			node "$HERE/p1585-pmap.mjs" osfmk/arm/pmap/pmap.c || return 1
			node "$HERE/p1588-profiler.mjs" bsd/dev/arm/systemcalls.c osfmk/arm64/sleh.c osfmk/ipc/mach_msg.c bsd/vfs/vfs_lookup.c || return 1
		fi
	fi
	echo "fork: $1: $url ${branch:-?} at ${FORK_COMMIT:0:12}"
}
