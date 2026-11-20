// SPDX-License-Identifier: GPL-2.0
/* Deliberately long spinlock section for a controlled scheduling experiment.
 * No hardware is accessed. The emergency task NEVER takes driver_lock.
 */
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/cpu.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sched.h>

static int cpu = -1;
static unsigned int rounds = 100, hold_us = 2000, deadline_us = 200;
static bool hold_lock = true;
module_param(cpu, int, 0444);
module_param(rounds, uint, 0444);
module_param(hold_us, uint, 0444);
module_param(deadline_us, uint, 0444);
module_param(hold_lock, bool, 0444);
MODULE_PARM_DESC(cpu, "Required: one online CPU; do not hotplug it during the test");
MODULE_PARM_DESC(hold_lock, "1: long spinlock; 0: unlocked loop with cond_resched");

static DEFINE_SPINLOCK(driver_lock);
static DECLARE_COMPLETION(ready);
static DECLARE_COMPLETION(event);
static DECLARE_COMPLETION(ack);
static struct task_struct *urgent_task, *driver_task;
static struct proc_dir_entry *entry;
static u64 event_ns, *latencies;
static unsigned int completed;
static bool finished;
static int test_error;

/* Bounded waits also let rmmod stop either thread before the test completes. */
static bool wait_or_stop(struct completion *c)
{
    while (!kthread_should_stop()) {
        if (wait_for_completion_timeout(c, msecs_to_jiffies(20)))
            return !kthread_should_stop();
    }
    return false;
}

static void park_until_stop(void)
{
    while (!kthread_should_stop())
        msleep_interruptible(20);
}

static int urgent_fn(void *unused)
{
    unsigned int i;
    complete(&ready);
    for (i = 0; i < rounds; ++i) {
        u64 now;
        if (!wait_or_stop(&event))
            return 0;
        now = ktime_get_ns(); /* Simulated emergency action: record receipt. */
        latencies[i] = now - READ_ONCE(event_ns);
        if (raw_smp_processor_id() != cpu)
            WRITE_ONCE(test_error, -EXDEV);
        WRITE_ONCE(completed, i + 1);
        complete(&ack);
    }
    park_until_stop();
    return 0;
}

static int driver_fn(void *unused)
{
    unsigned int i;
    if (!wait_or_stop(&ready))
        return 0;
    for (i = 0; i < rounds && !kthread_should_stop(); ++i) {
        u64 start;
        if (hold_lock)
            spin_lock(&driver_lock);
        start = ktime_get_ns();
        WRITE_ONCE(event_ns, start);
        complete(&event); /* Trigger inside the non-preemptible region. */
        while (ktime_get_ns() - start < (u64)hold_us * 1000) {
            cpu_relax();
            if (!hold_lock)
                cond_resched(); /* Control works even with PREEMPT_NONE. */
        }
        if (hold_lock)
            spin_unlock(&driver_lock);
        if (!wait_or_stop(&ack))
            return 0;
        msleep(10);
    }
    smp_store_release(&finished, true);
    park_until_stop();
    return 0;
}

static int report_show(struct seq_file *s, void *unused)
{
    unsigned int i, missed = 0;
    u64 max_ns = 0;
    if (!smp_load_acquire(&finished)) {
        seq_printf(s, "# status=running completed=%u/%u\n", READ_ONCE(completed), rounds);
        return 0;
    }
    seq_printf(s, "# status=%s preempt_rt=%d cpu=%d hold_lock=%d hold_us=%u deadline_us=%u\n",
               test_error ? "invalid" : "done", IS_ENABLED(CONFIG_PREEMPT_RT),
               cpu, hold_lock, hold_us, deadline_us);
    seq_puts(s, "sample,latency_ns,missed_deadline\n");
    for (i = 0; i < completed; ++i) {
        bool miss = latencies[i] > (u64)deadline_us * 1000;
        missed += miss;
        max_ns = max(max_ns, latencies[i]);
        seq_printf(s, "%u,%llu,%u\n", i + 1, (unsigned long long)latencies[i], miss);
    }
    seq_printf(s, "# completed=%u missed=%u first_ns=%llu max_ns=%llu error=%d\n",
               completed, missed, (unsigned long long)latencies[0],
               (unsigned long long)max_ns, test_error);
    return 0;
}
DEFINE_PROC_SHOW_ATTRIBUTE(report);

static int __init lab_init(void)
{
    int err;
    if (cpu < 0 || cpu >= nr_cpu_ids || !cpu_online(cpu) ||
        !rounds || rounds > 1000 || !hold_us || hold_us > 5000 ||
        !deadline_us || deadline_us > 100000)
        return -EINVAL;
    latencies = kcalloc(rounds, sizeof(*latencies), GFP_KERNEL);
    if (!latencies)
        return -ENOMEM;
    urgent_task = kthread_create(urgent_fn, NULL, "rtgate_urgent");
    if (IS_ERR(urgent_task)) {
        err = PTR_ERR(urgent_task);
        goto free_rows;
    }
    kthread_bind(urgent_task, cpu);
    sched_set_fifo(urgent_task);
    if (urgent_task->policy != SCHED_FIFO || urgent_task->rt_priority != 50) {
        err = -EINVAL;
        goto stop_urgent;
    }
    driver_task = kthread_create(driver_fn, NULL, "rtgate_driver");
    if (IS_ERR(driver_task)) {
        err = PTR_ERR(driver_task);
        goto stop_urgent;
    }
    kthread_bind(driver_task, cpu);
    entry = proc_create("rt_gate_lab", 0444, NULL, &report_proc_ops);
    if (!entry) {
        err = -ENOMEM;
        kthread_stop(driver_task);
        goto stop_urgent;
    }
    wake_up_process(urgent_task);
    wake_up_process(driver_task);
    return 0;
stop_urgent:
    kthread_stop(urgent_task);
free_rows:
    kfree(latencies);
    return err;
}

static void __exit lab_exit(void)
{
    proc_remove(entry);
    kthread_stop(driver_task);
    kthread_stop(urgent_task);
    kfree(latencies);
}
module_init(lab_init);
module_exit(lab_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Controlled deadline experiment; no hardware access");
