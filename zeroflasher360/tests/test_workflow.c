/* SPDX-License-Identifier: GPL-2.0-only */
#include "../zf_workflow.h"
#include <assert.h>
#include <stdio.h>

typedef struct {
    ZfWorkflowStep calls[3];
    unsigned count, fail_on;
} Trace;

static bool step(void* context, ZfWorkflowStep phase) {
    Trace* trace = context;
    assert(trace->count < 3);
    trace->calls[trace->count++] = phase;
    return trace->count != trace->fail_on;
}

int main(void) {
    Trace trace = {0};
    assert(!zf_workflow_run(&trace, ZfSetupStopped, step));
    assert(!zf_workflow_run(&trace, (ZfWorkflowMode)99, step));
    assert(!trace.count);
    assert(zf_workflow_run(&trace, ZfSetupRead, step));
    assert(trace.count == 1 && trace.calls[0] == ZfWorkflowReadSession);
    trace = (Trace){.fail_on = 1};
    assert(!zf_workflow_run(&trace, ZfSetupRead, step));
    assert(trace.count == 1 && trace.calls[0] == ZfWorkflowReadSession);
    for(unsigned stop = 0; stop <= 3; ++stop) {
        trace = (Trace){.fail_on = stop};
        bool ok = zf_workflow_run(&trace, ZfSetupWrite, step);
        assert(ok == (stop == 0));
        assert(trace.count == (stop ? stop : 3));
        assert(trace.calls[0] == ZfWorkflowBackup);
        if(trace.count > 1) assert(trace.calls[1] == ZfWorkflowConsent);
        if(trace.count > 2) assert(trace.calls[2] == ZfWorkflowWriteSession);
    }
    puts("Guided setup: stopped/invalid modes stay offline, reads skip backup and never grant writes, writes require backup and consent");
    return 0;
}
