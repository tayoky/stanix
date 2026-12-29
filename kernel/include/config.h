#ifndef KERNEL_CONFIG_H
#define KERNEL_CONFIG_H

// kernel compile time config

// enable poison
// poison with 0xaa for allocate non initialized regions
// poison with 0xdd for freed regions
#define ENABLE_POISON

// enable kernel assertion checks
#define ENABLE_KASSERT

// enable deadlock debugger
// work only with no SMP
#define ENABLE_SPINLOCK_DEBUG

// enable the preemption disable leak detector
#define ENABLE_PREEMPT_LEAK_DETECTOR

// enable runtime lock (mutex and rwsem) leak detector
#define ENABLE_LOCK_LEAK_DETECTOR

// enable the printing of debug info on userspace segfault
// this is unsafe and introduce a security vulnerability
//#define ENABLE_USER_SEGFAULT_DEBUG

// currently core dump cannot be configured at runtime
// so this option enable core dump
#define ENABLE_CORE_DUMP

// enable the hhdm (higher half direct mapping)
// cannot work on 32 bits systems
#define ENABLE_HHDM

#endif
