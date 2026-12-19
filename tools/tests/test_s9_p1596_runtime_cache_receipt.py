#!/usr/bin/env python3
"""Rust cache-gate fixture using the exact helper from the applied runtime patch.

Usage: python3 test_s9_p1596_runtime_cache_receipt.py <patched runtime src dir>
Set RUSTC when the sequence does not use rustc from PATH. No real Vulkan device.
"""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile

directory = Path(sys.argv[1])
host = (directory/"host_sync.rs").read_text()
submit = (directory/"command_buffer/submit.rs").read_text()
finish = (directory/"command_buffer/mod.rs").read_text()
own = (directory/"command_buffer/own.rs").read_text()
match = re.search(r'^pub\(super\) fn after_sync<T>\(.*?^\}',host,re.M|re.S)
assert match, "the runtime must contain the checked action used by both paths"
assert re.search(r'let cache_sync = \{.+?sync_checked\(device, &spans, true\).+?let submitted = crate::host_sync::after_sync\(.+?raw.queue_submit',submit,re.S)
assert re.search(r'let result = result.and_then\(\|\(\)\| \{.+?sync_checked\(&self.device, &spans, false\).+?after_sync\(sync, "invalidate".+?copy_out\(&buffers\).+?match result \{\s+Ok\(\(\)\) => \{\s+state.status = CommandBufferStatus::Completed;',finish,re.S)

tests = r'''
#[cfg(test)]
mod tests {
    use super::{error::DeadlockCause, own, receipt::after_sync, vk};
    #[test]
    fn cache_return_does_not_open_callback_wait_gate() {
        let q=own::Context {device:1,queue:7};
        let active=own::Marker {context:q,buffer:1,step:own::Step::ScheduledHandlers};
        let target=own::Target {context:q,buffer:2};
        let other=own::Target {context:own::Context {device:1,queue:8},buffer:3};
        let _marker=own::Running::enter(active);
        let mut description=None;
        assert!(after_sync(Ok(()),"invalidate",&mut description, || Ok(())).is_ok());
        assert_eq!(own::completed_wait(own::running(),target,false),own::Answer::Refuse(DeadlockCause::OwnQueue));
        assert_eq!(own::completed_wait(own::running(),other,false),own::Answer::Block(q));
        assert_eq!(own::completed_wait(own::running(),target,true),own::Answer::Wait);
    }
    #[test]
    fn failed_flush_cannot_reach_queue() {
        let mut description=None;
        let mut submits=0;
        let fail=vk::Result(-13);
        let outcome=after_sync(Err(fail),"flush",&mut description, || {
            submits+=1;
            Ok(())
        });
        assert_eq!(outcome, Err(fail));
        assert_eq!(submits,0);
        assert_eq!(description.as_deref(),Some("host cache flush failed: VkResult -13"));
    }
    #[test]
    fn invalidation_error_does_not_copy_and_success_copies_only_the_requested_bytes() {
        let before=[0xa5u8;32];
        let mut host=before;
        let mut mapped=before;
        mapped[9..15].copy_from_slice(b"render");
        let mut description=None;
        let fail=vk::Result(-4);
        let outcome=after_sync(Err(fail),"invalidate",&mut description, || {
            host[9..15].copy_from_slice(&mapped[9..15]);
            Ok(())
        });
        assert_eq!(outcome,Err(fail));
        assert_eq!(host,before);
        assert_eq!(description.as_deref(),Some("host cache invalidate failed: VkResult -4"));

        let mut description=None;
        let outcome=after_sync(Ok(()),"invalidate",&mut description, || {
            host[9..15].copy_from_slice(&mapped[9..15]);
            Ok(())
        });
        assert_eq!(outcome,Ok(()));
        assert_eq!(&host[9..15],b"render");
        assert_eq!(host[8],0xa5);
        assert_eq!(host[15],0xa5);
        assert_eq!(description,None);
    }
    #[test]
    fn submission_error_after_successful_flush_is_not_relabeled() {
        let mut description=None;
        let fail=vk::Result(-2);
        let outcome=after_sync(Ok(()),"flush",&mut description, || Err::<(),_>(fail));
        assert_eq!(outcome,Err(fail));
        assert!(description.is_none());
    }
}
'''
stub = 'mod vk { #[derive(Clone, Copy, Debug, Eq, PartialEq)] pub struct Result(pub i32); impl Result { pub fn as_raw(self) -> i32 { self.0 } } }'
with tempfile.TemporaryDirectory(prefix="p1596-runtime-") as d:
    file=Path(d)/"cache.rs"
    exe=Path(d)/"cache"
    error = 'mod error { #[derive(Clone, Copy, Debug, Eq, PartialEq)] pub enum DeadlockCause { OwnQueue, SubmissionHandler } }'
    file.write_text(stub+"\n"+error+"\n#[allow(dead_code)] mod own {\n"+own+"\n}\nmod receipt { use crate::vk;\n"+match.group(0)+"\n}\n"+tests)
    subprocess.run([os.environ.get("RUSTC","rustc"),"--edition=2024","--test","-D","warnings",str(file),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
