/* SPDX-License-Identifier: MIT */
/* See run-host-tests.sh: the functions under test come from AppleAneMcdm.c.
 * They run against a model of the Windows scheduler, which refuses what Windows
 * answers with bug check 0x119: a fence that it did not wait for. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRUE 1
#define FALSE 0
#define CONST const
#define VOID void
#define _In_
#define _In_opt_
#define _Out_
#define _Inout_
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_WAIT_1 1
#define STATUS_UNSUCCESSFUL (-1)
#define STATUS_INVALID_PARAMETER (-2)
#define IO_NO_INCREMENT 0
#define ANE_MCDM_WORK_RING_SIZE 64u
#define ANE_SUBMIT_MAGIC 0x414e4553u
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define InterlockedExchange(p, v) (*(p) = (v))
#define InterlockedIncrement(p) (++*(p))
#define InterlockedCompareExchange(p, n, o) (*(p))
#define KeSetEvent(e, i, w) ((void)(e))
#define PsTerminateSystemThread(s) ((void)(s))
#define KeWaitForMultipleObjects(n, o, ...) ((void)(o), wait_worker())
typedef int32_t NTSTATUS, LONG;
typedef uint32_t UINT, ULONG;
typedef unsigned char BOOLEAN;
typedef int KIRQL, KSPIN_LOCK, KEVENT;
typedef void *PVOID, *HANDLE, *ANE_HW_HANDLE;
typedef struct { UINT Magic, ProgramHandle, ProcedureId, RepeatCount; } ANE_SUBMIT_EXEC_REQ;
typedef struct { UINT NodeOrdinal, FenceId; BOOLEAN HasExecReq; ANE_SUBMIT_EXEC_REQ ExecReq; } ANE_MCDM_WORK_ITEM;
enum { DXGK_INTERRUPT_DMA_COMPLETED = 1, DXGK_INTERRUPT_DMA_PREEMPTED };
typedef struct {
    int InterruptType;
    struct { UINT SubmissionFenceId, NodeOrdinal, EngineOrdinal; } DmaCompleted;
    struct { UINT PreemptionFenceId, NodeOrdinal, EngineOrdinal, LastCompletedFenceId; } DmaPreempted;
} DXGKARGCB_NOTIFY_INTERRUPT_DATA;
typedef struct {
    HANDLE DeviceHandle;
    void (*DxgkCbNotifyInterrupt)(HANDLE, DXGKARGCB_NOTIFY_INTERRUPT_DATA *);
    BOOLEAN (*DxgkCbQueueDpc)(HANDLE);
    NTSTATUS (*DxgkCbSynchronizeExecution)(HANDLE, BOOLEAN (*)(PVOID), PVOID, ULONG, BOOLEAN *);
} DXGKRNL_INTERFACE;
typedef struct {
    DXGKRNL_INTERFACE DxgkInterface;
    BOOLEAN Started, Stopping, HasInterrupt;
    ANE_HW_HANDLE Hw;
    LONG FencesSubmitted, FencesCompleted, LastSubmittedFence, LastCompletedFence;
    KSPIN_LOCK WorkLock, NotifyLock;
    KEVENT WorkEvent, StopEvent;
    ANE_MCDM_WORK_ITEM WorkRing[ANE_MCDM_WORK_RING_SIZE];
    ULONG WorkHead, WorkTail;
    BOOLEAN WorkRunning, WorkAborted, PreemptPending;
    UINT PreemptFenceId, PreemptNode;
} ANE_MCDM_ADAPTER;
typedef struct { ANE_MCDM_ADAPTER *Adapter; DXGKARGCB_NOTIFY_INTERRUPT_DATA Data; } ANE_SYNC_NOTIFY_CTX;
typedef struct { UINT PreemptionFenceId, NodeOrdinal; } DXGKARG_PREEMPTCOMMAND;
typedef struct { UINT LastAbortedFenceId; } DXGKARG_RESETENGINE;

static ANE_MCDM_ADAPTER A;
static const char *Case;
static int Failed;
static void fail(const char *what, UINT id)
{
    printf("FAIL %s: %s (fence %u)\n", Case, what, id);
    Failed = 1;
}
static void KeAcquireSpinLock(KSPIN_LOCK *l, KIRQL *old)
{
    if (*l) { printf("FAIL %s: a lock is taken twice\n", Case); exit(1); }
    *l = 1; *old = 0;
}
static void KeReleaseSpinLock(KSPIN_LOCK *l, KIRQL old) { (void)old; *l = 0; }

/* The scheduler: fences it waits for, in order, and one preemption. */
static UINT Wait[64], NWait, NextFence, Preempt, LastDone, Completed, Preempted, Ran;
static int WorkerTurns;
static void (*During)(UINT run);

static void notify(HANDLE h, DXGKARGCB_NOTIFY_INTERRUPT_DATA *d)
{
    (void)h;
    if (d->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
        UINT id = d->DmaCompleted.SubmissionFenceId;
        if (!NWait || Wait[0] != id) { fail("invalid fence ID, Windows stops with 0x119", id); return; }
        memmove(Wait, Wait + 1, --NWait * sizeof(Wait[0]));
        LastDone = id; ++Completed;
    } else {
        if (!Preempt || d->DmaPreempted.PreemptionFenceId != Preempt)
            fail("a preemption nobody waits for", d->DmaPreempted.PreemptionFenceId);
        if (d->DmaPreempted.LastCompletedFenceId != LastDone)
            fail("wrong last completed fence", d->DmaPreempted.LastCompletedFenceId);
        Preempt = 0; NWait = 0; ++Preempted;
    }
}
static BOOLEAN queue_dpc(HANDLE h) { (void)h; return TRUE; }
static NTSTATUS sync_exec(HANDLE h, BOOLEAN (*fn)(PVOID), PVOID ctx, ULONG m, BOOLEAN *ret)
{
    (void)h; (void)m; *ret = fn(ctx); return STATUS_SUCCESS;
}
static NTSTATUS wait_worker(void) { return WorkerTurns-- > 0 ? STATUS_SUCCESS : STATUS_WAIT_1; }
static NTSTATUS AneHwExecuteExisting(ANE_HW_HANDLE hw, UINT p, UINT q, UINT n)
{
    (void)hw; (void)p; (void)q; (void)n;
    if (A.WorkLock) fail("the engine runs under WorkLock", 0);
    ++Ran;
    if (During) During(Ran);
    return STATUS_SUCCESS;
}

#include "fence.inc"

static UINT submit(void)
{
    ANE_SUBMIT_EXEC_REQ r = { ANE_SUBMIT_MAGIC, 1, 0, 256 };
    UINT id = ++NextFence;
    Wait[NWait++] = id;
    AneMcdmQueueWork(&A, 0, id, &r);
    return id;
}
static void preempt(void)
{
    DXGKARG_PREEMPTCOMMAND c = { ++NextFence, 0 };
    Preempt = c.PreemptionFenceId;
    (void)AneDdiPreemptCommand(&A, &c);
}
static void reset_engine(void)
{
    DXGKARG_RESETENGINE r = { 0 };
    UINT last = (UINT)A.LastSubmittedFence;
    (void)AneDdiResetEngine(&A, &r);
    if (r.LastAbortedFenceId != last) fail("wrong last aborted fence", r.LastAbortedFenceId);
    NWait = 0; Preempt = 0;
}
static void worker(void) { WorkerTurns = 1; AneMcdmWorkerThread(&A); }
static void begin(const char *name, int irq)
{
    memset(&A, 0, sizeof(A));
    A.Started = TRUE; A.HasInterrupt = (BOOLEAN)irq; A.Hw = &A;
    A.DxgkInterface = (DXGKRNL_INTERFACE){ &A, notify, queue_dpc, irq ? sync_exec : NULL };
    NWait = NextFence = Preempt = LastDone = Completed = Preempted = Ran = 0;
    During = NULL; Case = name;
}
static void end(UINT completed, UINT preempted, UINT ran)
{
    if (Completed != completed || Preempted != preempted || Ran != ran || NWait || Preempt) {
        printf("FAIL %s: completed %u/%u, preempted %u/%u, ran %u/%u, still waiting %u%s\n", Case, Completed,
               completed, Preempted, preempted, Ran, ran, NWait, Preempt ? ", preemption without an answer" : "");
        Failed = 1;
    }
    if (A.WorkRunning || A.WorkAborted || A.PreemptPending || A.WorkLock || A.NotifyLock)
        fail("state left behind", 0);
}

static void at1_preempt(UINT n) { if (n == 1) preempt(); }
static void at1_reset(UINT n) { if (n == 1) reset_engine(); }
static void at1_reset_submit(UINT n) { if (n == 1) { reset_engine(); submit(); } }
static void at1_preempt_reset(UINT n) { if (n == 1) { preempt(); reset_engine(); } }
static void at1_reset_preempt(UINT n) { if (n == 1) { reset_engine(); submit(); preempt(); } }
static void at1_timeout(UINT n) { if (n == 1) { (void)AneDdiResetFromTimeout(&A); NWait = 0; } }
static void at1_stop(UINT n) { if (n == 1) { preempt(); A.Stopping = TRUE; A.Started = FALSE; NWait = Preempt = 0; } }

int main(void)
{
    for (int irq = 0; irq < 2; ++irq) {
        begin("three jobs", irq); submit(); submit(); submit(); worker(); end(3, 0, 3);
        begin("preemption while idle", irq); submit(); worker(); preempt(); end(1, 1, 1);
        begin("preemption before the first job runs", irq); submit(); submit(); preempt(); worker(); end(0, 1, 0);
        /* The live update of 2027-01-01: Windows takes the engine back in the middle of a burst. */
        begin("preemption in a running job", irq); submit(); submit(); During = at1_preempt; worker();
        submit(); submit(); worker(); end(3, 1, 3);
        begin("engine reset in a running job", irq); submit(); submit(); During = at1_reset; worker(); end(0, 0, 1);
        begin("new job right after a reset", irq); submit(); During = at1_reset_submit; worker(); end(1, 0, 2);
        begin("reset instead of a preemption", irq); submit(); During = at1_preempt_reset; worker(); submit(); worker(); end(1, 0, 2);
        begin("preemption after a reset", irq); submit(); During = at1_reset_preempt; worker(); end(0, 1, 1);
        begin("adapter reset in a running job", irq); submit(); During = at1_timeout; worker(); end(0, 0, 1);
        begin("stop in a running job", irq); submit(); submit(); During = at1_stop; worker(); end(0, 0, 1);
    }
    puts(Failed ? "AppleAne fences: FAILED" : "AppleAne fences: all tests passed");
    return Failed;
}
