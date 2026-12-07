#include <kubridge.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <cstdarg>
#include <cstdio>

#include "hw/sh4/dyna/blockmanager.h"

#include "oslib/host_context.h"

#include "hw/sh4/dyna/ngen.h"
#include "rend/TexCache.h"
#include "hw/mem/addrspace.h"
#include "hw/mem/mem_watch.h"

volatile u32 vitaRttState[4];	// last render-to-texture format/size, in-rtt flag, rtt frames, frames

static KuKernelAbortHandler nextHandler;
static __thread int threadInFault = 0;

void context_to_segfault(host_context_t *hostctx, void *segfault_ctx)
{
	KuKernelAbortContext *abortContext = reinterpret_cast<KuKernelAbortContext *>(segfault_ctx);
	for (int i = 0; i < 15; i++)
		(&abortContext->r0)[i] = hostctx->reg[i];

	abortContext->pc = hostctx->pc;
}
void context_from_segfault(host_context_t *hostctx, void *segfault_ctx)
{
	KuKernelAbortContext *abortContext = reinterpret_cast<KuKernelAbortContext *>(segfault_ctx);
	for (int i = 0; i < 15; i++)
		hostctx->reg[i] = (&abortContext->r0)[i];

	hostctx->pc = abortContext->pc;
}


// The abort handler runs on the faulting thread, which may hold the log or newlib locks at that moment:
// logging from here can deadlock. Notes go straight to their own file with the kernel calls instead.
static void faultNote(const char *fmt, ...)
{
	char buf[256];
	va_list args;
	va_start(args, fmt);
	int len = vsnprintf(buf, sizeof(buf) - 1, fmt, args);
	va_end(args);
	if (len < 0)
		return;
	if (len > (int)sizeof(buf) - 2)
		len = sizeof(buf) - 2;
	buf[len++] = 10;
	SceUID fd = sceIoOpen("ux0:data/flycast/data/fault.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
	if (fd >= 0)
	{
		sceIoWrite(fd, buf, len);
		sceIoClose(fd);
	}
}

void abortHandler(KuKernelAbortContext *abortContext)
{
	// Ram watcher for net rollback
	if (memwatch::writeAccess((u8 *)abortContext->FAR))
		return;
	// code protection in RAM
	if (bm_RamWriteAccess((u8*)abortContext->FAR)) {
		return;
	}
	// texture protection in VRAM
	if (VramLockedWrite((u8*)abortContext->FAR)) {
		return;
	}
	// FPCB jump table protection
	if (addrspace::bm_lockedWrite((u8*)abortContext->FAR)) {
		return;
	}

#if FEAT_SHREC == DYNAREC_JIT
	// fast mem access rewriting
	host_context_t ctx;
	context_from_segfault(&ctx, abortContext);
	if (sh4Dynarec->rewrite(ctx, (void *)abortContext->FAR))
	{
		context_to_segfault(&ctx, abortContext);
		return;
	}
#endif
	// The pages being remapped can stay unreachable for hundreds of milliseconds at start, and the fault
	// can hit this handler's own callees: wait and retry instead of giving up at the first nested fault.
	// A fault that comes back at the same place for three seconds is not a remap in progress but a real
	// invalid access: report it and stop instead of retrying for ever.
	static uintptr_t lastFar, lastPc;
	static int sameFault;
	if ((uintptr_t)abortContext->FAR == lastFar && (uintptr_t)abortContext->pc == lastPc)
		sameFault++;
	else {
		lastFar = (uintptr_t)abortContext->FAR;
		lastPc = (uintptr_t)abortContext->pc;
		sameFault = 0;
	}
	if (threadInFault < 50 && sameFault < 300)
	{
		threadInFault++;
		if (threadInFault == 1 && sameFault < 3)
			faultNote("Memory remap race condition detected for address %p (pc %p lr %p thread %x). Waiting 10 ms...", (void *)abortContext->FAR,
					(void *)abortContext->pc, (void *)abortContext->lr, sceKernelGetThreadId());
		sceKernelDelayThread(10 * 1000);
		threadInFault--;

		return;
	}

	faultNote("SIGSEGV pc %p lr %p invalid access to %p", (void *)abortContext->pc, (void *)abortContext->lr, (void *)abortContext->FAR);
	ERROR_LOG(COMMON, "SIGSEGV @ %p (lr %p) invalid access to %p", (void*)ctx.pc, (void *)abortContext->lr, (void *)abortContext->FAR);
	{
		// Return addresses still on the stack: the nearest thing to a backtrace available here
		char trace[640];
		int len = snprintf(trace, sizeof(trace), "r0 %x r1 %x r2 %x r3 %x stack:", (u32)abortContext->r0, (u32)abortContext->r1,
				(u32)abortContext->r2, (u32)abortContext->r3);
		const u32 *sp = (const u32 *)abortContext->sp;
		SceKernelThreadInfo info{};
		info.size = sizeof(info);
		int words = 0;
		if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) >= 0 && (uintptr_t)sp >= (uintptr_t)info.stack
				&& (uintptr_t)sp < (uintptr_t)info.stack + info.stackSize)
			words = ((uintptr_t)info.stack + info.stackSize - (uintptr_t)sp) / 4;
		for (int i = 0, n = 0; i < words && i < 2000 && n < 40 && len < (int)sizeof(trace) - 12; i++)
			if (sp[i] >= 0x81000000 && sp[i] < 0x82f20000) {
				len += snprintf(trace + len, sizeof(trace) - len, " %x", sp[i]);
				n++;
			}
		faultNote("%s", trace);
		ERROR_LOG(COMMON, "%s", trace);
		ERROR_LOG(COMMON, "render state: rtt %u key %x rtt frames %u frames %u", vitaRttState[1], vitaRttState[0], vitaRttState[2], vitaRttState[3]);
	}
	if (nextHandler != nullptr)
		nextHandler(abortContext);
	else
		die("segfault");
}

void os_InstallFaultHandler()
{
	DEBUG_LOG(VMEM, "In the abort handler");
	verify(kuKernelRegisterAbortHandler(abortHandler, &nextHandler, NULL) == 0);
}

void os_UninstallFaultHandler()
{
	kuKernelRegisterAbortHandler(nextHandler, NULL, NULL);
}