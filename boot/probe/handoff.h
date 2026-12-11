#ifndef A1260_HANDOFF_H
#define A1260_HANDOFF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HANDOFF_VIRT_BASE 0x81000000u
#define HANDOFF_LK_OFFSET 0x8000u
#define HANDOFF_LINK_BASE (HANDOFF_VIRT_BASE + HANDOFF_LK_OFFSET)
#define HANDOFF_MEM_SIZE 0x100000u
#define HANDOFF_TEXT_OFFSET 0x4000u
#define HANDOFF_BSS_OFFSET 0x5000u
#define HANDOFF_ARGS_OFFSET 0x6000u
#define HANDOFF_ADT_OFFSET 0x6200u
#define HANDOFF_L1_OFFSET 0x8000u
#define HANDOFF_ADT_CAPACITY 0x400u
#define HANDOFF_BOOT_LINE "a1260-handoff"

#define XNU_VIRT_BASE 0x80000000u
#ifdef PROBE_EMMC_ROOT
#define XNU_PHYS_BASE 0xa0000000u
#else
#define XNU_PHYS_BASE 0x88000000u
#endif
#define XNU_MEM_SIZE 0x01000000u
#define XNU_ARGS_OFFSET 0x00e00000u
#define XNU_MMU_WITNESS_OFFSET 0x800u /* Relative to boot_args. */
#define XNU_ENTRY_MARKER 0x584e5531u
#define XNU_MMU_MARKER 0x584e5532u
#define XNU_ARM_INIT_MARKER 0x584e5533u
#define XNU_ARM_INIT_WITNESS_OFFSET 0x810u /* Relative to boot_args. */
#define XNU_ARM_INIT_ADT_OK 3u
#define XNU_HARDWARE_MARKER 0x584e5534u
#define XNU_HARDWARE_WITNESS_OFFSET 0x830u /* Relative to boot_args. */
#define XNU_ARM_INIT_HW_SAMPLED 4u
#define XNU_GPT_IRQ_MARKER 0x584e5535u
#define XNU_CPU_IRQ_MARKER 0x584e5536u
#define XNU_CPU_IRQ_OFFSET 0x8d0u
#define XNU_PLATFORM_CLOCK_MARKER 0x584e5537u
#define XNU_PLATFORM_CLOCK_OFFSET 0x9a0u
#define XNU_VM_MARKER 0x584e5538u
#define XNU_VM_ARGS_OFFSET 0x00800000u
#define XNU_VM_WITNESS_OFFSET 0xa20u
#define XNU_MACH_VM_MARKER 0x584e5539u
#define XNU_MACH_VM_OFFSET 0x1280u
#define XNU_SCHED_MARKER 0x584e553au
#define XNU_SCHED_OFFSET 0x12c0u
#define XNU_TIMED_WAIT_MARKER 0x584e553bu
#define XNU_TIMED_WAIT_OFFSET 0x1300u
#define XNU_IOKIT_MARKER 0x584e553cu
#define XNU_IOKIT_OFFSET 0x1360u
#define XNU_BSD_ROOT_MARKER 0x584e553du
#define XNU_PID1_MARKER 0x584e553eu
#define XNU_BSD_ROOT_OFFSET 0x13a0u
#define XNU_RAMDISK_OFFSET 0x00700000u
#define XNU_TRANSPORT_RAMDISK_PA 0xa0000000u
#define XNU_ROOT_LZ4_MAGIC 0x344c5241u
#define XNU_GPT_IRQ_WITNESS_OFFSET 0x878u /* Relative to boot_args. */
#define XNU_SGI_COMPLETE 5u
#define XNU_SCRATCH (XNU_PHYS_BASE + XNU_MEM_SIZE)
#ifdef PROBE_EMMC_ROOT
#define XNU_END (XNU_PHYS_BASE + 0x18000000u)
#else
#define XNU_END (XNU_SCRATCH + XNU_MEM_SIZE)
#endif

struct darwin_video {
    uint32_t base;
    uint32_t display;
    uint32_t row_bytes;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
};

/* ARM32 XNU boot_args revision 1, version 2. Target pointers are u32. */
struct darwin_boot_args {
    uint16_t revision;
    uint16_t version;
    uint32_t virt_base;
    uint32_t phys_base;
    uint32_t mem_size;
    uint32_t top_of_kernel_data;
    struct darwin_video video;
    uint32_t machine_type;
    uint32_t adt;
    uint32_t adt_length;
    char command_line[256];
};

struct xnu_mmu_witness {
    uint32_t ttbr0;
    uint32_t adt_va;
    uint32_t virtual_pc;
    uint32_t sctlr;
};

struct a1260_platform {
    uint32_t timer_hz;
    uint32_t gic_distributor;
    uint32_t gic_cpu_interface;
};

struct xnu_arm_init_witness {
    uint32_t phase;
    uint32_t stack_va;
    struct a1260_platform platform;
};

struct xnu_hardware_witness {
    uint32_t timer_fault;
    uint32_t cntfrq;
    uint32_t first_lo;
    uint32_t first_hi;
    uint32_t last_lo;
    uint32_t last_hi;
    uint32_t cntp_ctl;
    uint32_t gic_fault;
    uint32_t gicd_ctlr;
    uint32_t gicd_typer;
    uint32_t gicd_iidr;
    uint32_t gicd_group0;
    uint32_t gicd_enable0;
    uint32_t gicd_active0;
    uint32_t gicc_ctlr;
    uint32_t gicc_pmr;
    uint32_t gicc_hppir;
    uint32_t gicc_iidr;
};

struct xnu_gpt_irq_witness {
    uint32_t gpt4_ctl;
    uint32_t gpt4_clk;
    uint32_t gpt4_first;
    uint32_t gpt6_ctl;
    uint32_t gpt6_clk;
    uint32_t gpt6_first;
    uint32_t gpt4_last;
    uint32_t gpt6_last;
    uint32_t gpt_fault;
    uint32_t sgi_stage;
    uint32_t sgi_command;
    uint32_t sgi_pending;
    uint32_t sgi_iar;
    uint32_t sgi_active;
    uint32_t sgi_active_after;
    uint32_t sgi_pending_after;
    uint32_t sgi_target;
    uint32_t sgi_priority;
    uint32_t sgi_pending_before;
};

struct xnu_irq_context {
    uint32_t expected;
    uint32_t cpu;
    uint32_t gpt_ack;
    uint32_t gpt_bit;
    uint32_t cpsr;
    uint32_t spsr;
    uint32_t resume_pc;
    uint32_t pending;
    uint32_t iar;
    uint32_t source_status;
};

struct xnu_cpu_irq_witness {
    struct xnu_irq_context sgi;
    struct xnu_irq_context gpt;
    uint32_t gpt_stage;
    uint32_t gpt_status;
    uint32_t gpt_pending;
    uint32_t gpt_active;
    uint32_t restored;
    uint32_t reject;
    uint32_t old_irqen;
    uint32_t old_high;
    uint32_t pre_pending;
    uint32_t armed_status;
    uint32_t route_check;
    uint32_t old_polarity;
    uint32_t readback_mask;
    struct xnu_irq_context arch_timer;
    uint32_t arch_stage;
    uint32_t arch_rate_delta;
    uint32_t arch_pending;
    uint32_t arch_restored;
};

struct xnu_platform_clock_witness {
    uint32_t stage;
    uint32_t callbacks;
    uint32_t ticks;
    uint32_t frequency;
    uint32_t restored;
    struct xnu_irq_context events[2];
};

struct xnu_vm_witness {
    uint32_t saved_sp;
    uint32_t fault;
    uint32_t fault_lr;
    uint32_t fault_spsr;
    uint32_t fault_status;
    uint32_t fault_address;
    uint32_t phase;
    uint32_t ttbr0;
    uint32_t ttbr1;
    uint32_t ttbcr;
    uint32_t first_avail;
    uint32_t avail_end;
    uint32_t free_before;
    uint32_t free_after;
    uint32_t page_pa;
    uint32_t page_va;
    uint32_t page_extract;
    uint32_t page_word;
    uint32_t gpt_va;
    uint32_t gpt_control;
    uint32_t log_length;
    char log[2048];
};

struct xnu_mach_vm_witness {
    uint32_t phase;
    uint32_t alloc_status;
    uint32_t address;
    uint32_t page_pa[2];
    uint32_t word[2];
    uint32_t after_free[2];
    uint32_t free_before;
    uint32_t free_allocated;
    uint32_t free_released;
};

struct xnu_sched_witness {
    uint32_t phase;
    uint32_t thread;
    uint32_t stack;
    uint32_t stack_pointer;
    uint32_t processor;
    uint32_t processor_state;
    uint32_t elapsed_ns;
    uint32_t clock_hz;
    uint32_t restored;
    uint32_t panic_caller;
    uint32_t maintenance_thread;
    uint32_t resumed;
};

struct xnu_timed_wait_sample {
    uint32_t requested_ns;
    uint32_t elapsed_ns;
    uint32_t result;
    uint32_t interrupts;
    uint32_t iar;
    uint32_t irq_pc;
    uint32_t irq_cpsr;
    uint32_t irq_thread;
};

struct xnu_timed_wait_witness {
    uint32_t phase;
    uint32_t watchdog;
    uint32_t timeout;
    uint32_t gic_restored;
    struct xnu_timed_wait_sample samples[2];
};

struct xnu_iokit_witness {
    uint32_t phase;
    uint32_t registry_root;
    uint32_t service_root;
    uint32_t platform;
    uint32_t timer;
    uint32_t interrupt_controller;
    uint32_t timer_hz;
    uint32_t gic_distributor;
    uint32_t gic_cpu_interface;
    uint32_t gic_restored;
};

struct xnu_bsd_root_witness {
    uint32_t phase;
    uint32_t root_device;
    uint32_t mount_flags;
    uint32_t mount_error;
    uint32_t lookup_error;
    uint32_t read_error;
    uint32_t bytes;
    uint32_t content_hash;
    uint32_t pid1_phase;
    uint32_t exec_error;
    uint32_t pid;
    uint32_t exit_value;
    uint32_t user_pc;
    uint32_t user_cpsr;
};

struct darwin_handoff {
    struct darwin_boot_args *args;
    uint32_t (*entry)(const struct darwin_boot_args *);
#ifdef PROBE_XNU_ENTRY
    volatile struct xnu_mmu_witness *mmu;
    volatile struct xnu_arm_init_witness *arm_init;
    volatile struct xnu_hardware_witness *hardware;
    volatile struct xnu_gpt_irq_witness *gpt_irq;
    volatile struct xnu_cpu_irq_witness *cpu_irq;
    volatile struct xnu_platform_clock_witness *platform_clock;
    volatile struct xnu_vm_witness *vm;
    volatile struct xnu_mach_vm_witness *mach_vm;
    volatile struct xnu_sched_witness *scheduler;
    volatile struct xnu_timed_wait_witness *timed_wait;
    volatile struct xnu_iokit_witness *iokit;
    volatile struct xnu_bsd_root_witness *bsd_root;
    bool verify_pid1;
#endif
};

_Static_assert(sizeof(struct darwin_video) == 24, "ARM32 video ABI");
_Static_assert(sizeof(struct darwin_boot_args) == 312, "ARM32 boot_args ABI");
_Static_assert(offsetof(struct darwin_boot_args, top_of_kernel_data) == 16, "topOfKernelData ABI");
_Static_assert(offsetof(struct darwin_boot_args, video) == 20, "Video ABI");
_Static_assert(offsetof(struct darwin_boot_args, adt) == 48, "deviceTreeP ABI");
_Static_assert(offsetof(struct darwin_boot_args, command_line) == 56, "CommandLine ABI");
_Static_assert(HANDOFF_ARGS_OFFSET + sizeof(struct darwin_boot_args) <= HANDOFF_ADT_OFFSET,
               "boot_args must fit before ADT");
_Static_assert(HANDOFF_ADT_OFFSET + HANDOFF_ADT_CAPACITY <= HANDOFF_L1_OFFSET,
               "ADT must fit before L1 scratch");
_Static_assert(sizeof(struct xnu_mmu_witness) == 16, "MMU witness ABI");
_Static_assert(HANDOFF_ADT_OFFSET - HANDOFF_ARGS_OFFSET + HANDOFF_ADT_CAPACITY <= XNU_MMU_WITNESS_OFFSET &&
               XNU_MMU_WITNESS_OFFSET + sizeof(struct xnu_mmu_witness) == XNU_ARM_INIT_WITNESS_OFFSET &&
               XNU_ARM_INIT_WITNESS_OFFSET + sizeof(struct xnu_arm_init_witness) <= 0x4000u,
               "Witnesses must fit between ADT and L1");
_Static_assert(sizeof(struct xnu_arm_init_witness) == 20, "arm_init witness ABI");
_Static_assert(XNU_ARM_INIT_WITNESS_OFFSET + sizeof(struct xnu_arm_init_witness) <= XNU_HARDWARE_WITNESS_OFFSET &&
               XNU_HARDWARE_WITNESS_OFFSET + sizeof(struct xnu_hardware_witness) <= 0x4000u,
               "Hardware witness must fit before L1");
_Static_assert(sizeof(struct xnu_hardware_witness) == 72, "Hardware witness ABI");
_Static_assert(XNU_HARDWARE_WITNESS_OFFSET + sizeof(struct xnu_hardware_witness) == XNU_GPT_IRQ_WITNESS_OFFSET &&
               XNU_GPT_IRQ_WITNESS_OFFSET + sizeof(struct xnu_gpt_irq_witness) <= 0x4000u,
               "GPT and SGI witness must fit before L1");
_Static_assert(sizeof(struct xnu_gpt_irq_witness) == 76, "GPT and SGI witness ABI");
_Static_assert(sizeof(struct xnu_cpu_irq_witness) == 188, "CPU IRQ witness ABI");
_Static_assert(sizeof(struct xnu_platform_clock_witness) == 100, "Platform clock witness ABI");
_Static_assert(offsetof(struct xnu_vm_witness, phase) == 24, "VM witness exception ABI");
_Static_assert(sizeof(struct xnu_vm_witness) == 2132, "VM witness ABI");
_Static_assert(sizeof(struct xnu_mach_vm_witness) == 48, "Mach VM witness ABI");
_Static_assert(sizeof(struct xnu_sched_witness) == 48, "Scheduler witness ABI");
_Static_assert(sizeof(struct xnu_timed_wait_witness) == 80, "Timed wait witness ABI");
_Static_assert(sizeof(struct xnu_iokit_witness) == 40, "IOKit witness ABI");
_Static_assert(sizeof(struct xnu_bsd_root_witness) == 56, "BSD root witness ABI");
_Static_assert(XNU_PLATFORM_CLOCK_OFFSET + sizeof(struct xnu_platform_clock_witness) <= XNU_VM_WITNESS_OFFSET &&
               XNU_VM_WITNESS_OFFSET + sizeof(struct xnu_vm_witness) <= XNU_MACH_VM_OFFSET &&
               XNU_MACH_VM_OFFSET + sizeof(struct xnu_mach_vm_witness) <= XNU_SCHED_OFFSET &&
               XNU_SCHED_OFFSET + sizeof(struct xnu_sched_witness) <= XNU_TIMED_WAIT_OFFSET &&
               XNU_TIMED_WAIT_OFFSET + sizeof(struct xnu_timed_wait_witness) <= XNU_IOKIT_OFFSET &&
               XNU_IOKIT_OFFSET + sizeof(struct xnu_iokit_witness) <= XNU_BSD_ROOT_OFFSET &&
               XNU_BSD_ROOT_OFFSET + sizeof(struct xnu_bsd_root_witness) <= 0x4000u,
               "VM witness must fit before L1");
_Static_assert(XNU_CPU_IRQ_OFFSET + sizeof(struct xnu_cpu_irq_witness) <= XNU_PLATFORM_CLOCK_OFFSET &&
               XNU_PLATFORM_CLOCK_OFFSET + sizeof(struct xnu_platform_clock_witness) <= 0x4000u,
               "Platform clock witness must fit before L1");
_Static_assert(XNU_GPT_IRQ_WITNESS_OFFSET + sizeof(struct xnu_gpt_irq_witness) <= XNU_CPU_IRQ_OFFSET &&
               XNU_CPU_IRQ_OFFSET + sizeof(struct xnu_cpu_irq_witness) <= 0x4000u,
               "CPU IRQ witness must fit before L1");

#ifdef PROBE_XNU_ENTRY
bool unpack_a1260_xnu(uint32_t *size);
#ifdef PROBE_TRANSPORT_LZ4
bool unpack_a1260_lz4_root(void);
#endif
bool prepare_a1260_xnu(uint32_t size, const struct darwin_video *video,
                      const struct a1260_platform *platform,
                      struct darwin_handoff *handoff);
void log_a1260_xnu_stage(const char *stage, uint32_t value);
#else
bool prepare_darwin_handoff(const struct darwin_video *video, struct darwin_handoff *handoff);
#endif

#endif
