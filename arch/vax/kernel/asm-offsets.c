// SPDX-License-Identifier: GPL-2.0
#define COMPILE_OFFSETS

#include <linux/kbuild.h>
#include <linux/sched.h>
#include <asm/ptrace.h>
#include "../mm/hwpt.h"

int main(void)
{
	OFFSET(TASK_THREAD_FP, task_struct, thread.fp);
	DEFINE(PT_REGS_SIZE, sizeof(struct pt_regs));
	DEFINE(INIT_SP_OFFSET, THREAD_SIZE - sizeof(struct pt_regs));
	OFFSET(PCB_KSP, pcb, ksp);
	OFFSET(PCB_FP, pcb, fp);
	OFFSET(PCB_PC, pcb, pc);
	OFFSET(PCB_PSL, pcb, psl);
	return 0;
}
