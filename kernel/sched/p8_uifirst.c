/*
 * P8 (TB-8703F / msm8953) OPPO UIFirst Lite UX scheduling interface.
 *
 * Exposes /sys/kernel/p8_uifirst/{enable,ux_tid,stats} so Android
 * system_server can mark UI/RenderThread/foreground threads as UX tasks
 * without altering RT/DL scheduling policies.
 */

#define pr_fmt(fmt) "p8-uifirst: " fmt

#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/sched.h>
#include <linux/pid.h>
#include <linux/rcupdate.h>
#include <linux/atomic.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/ctype.h>
#include <asm/cmpxchg.h>

bool p8_uifirst_enable = true;
atomic64_t p8_uifirst_preempts = ATOMIC64_INIT(0);
atomic64_t p8_uifirst_suppressed = ATOMIC64_INIT(0);
atomic64_t p8_uifirst_binder_inherits = ATOMIC64_INIT(0);

static atomic64_t p8_uifirst_last_tid_ops = ATOMIC64_INIT(0);
static struct kobject *p8_uifirst_kobj;

u8 p8_ux_update_state(struct task_struct *p, u8 clear_mask, u8 set_mask)
{
	u8 old, new;

	do {
		old = READ_ONCE(p->se.ux_state);
		new = (old & ~clear_mask) | set_mask;
		if (new == old)
			break;
	} while (cmpxchg(&p->se.ux_state, old, new) != old);

	return new;
}

static ssize_t enable_show(struct kobject *kobj,
			   struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%d\n",
			 READ_ONCE(p8_uifirst_enable) ? 1 : 0);
}

static ssize_t enable_store(struct kobject *kobj,
			    struct kobj_attribute *attr,
			    const char *buf, size_t count)
{
	bool val;
	int ret;

	ret = kstrtobool(buf, &val);
	if (ret)
		return ret;

	WRITE_ONCE(p8_uifirst_enable, val);
	return count;
}

static ssize_t ux_tid_show(struct kobject *kobj,
			   struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE,
			 "usage: +<tid> | -<tid> (last_batch=%lld)\n",
			 (long long)atomic64_read(&p8_uifirst_last_tid_ops));
}

static ssize_t ux_tid_store(struct kobject *kobj,
			    struct kobj_attribute *attr,
			    const char *buf, size_t count)
{
	char *kbuf, *cur, *tok;
	long long applied = 0;
	size_t len = min_t(size_t, count, PAGE_SIZE);
	int ret = 0;

	if (!len)
		return count;

	kbuf = kstrndup(buf, len, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;

	cur = kbuf;
	while ((tok = strsep(&cur, " \t\r\n,")) != NULL) {
		struct task_struct *task;
		bool add;
		int tid;

		if (!*tok)
			continue;

		if (tok[0] == '+') {
			add = true;
		} else if (tok[0] == '-') {
			add = false;
		} else {
			ret = -EINVAL;
			break;
		}

		ret = kstrtoint(tok + 1, 10, &tid);
		if (ret || tid <= 0) {
			ret = -EINVAL;
			break;
		}

		rcu_read_lock();
		task = find_task_by_vpid(tid);
		if (task)
			get_task_struct(task);
		rcu_read_unlock();

		if (!task)
			continue;

		if (add) {
			p8_ux_update_state(task, 0, P8_UX_STATE_STATIC);
			p8_uifirst_clear_bore(task);
		} else {
			u8 new_state = p8_ux_update_state(task,
							  P8_UX_STATE_STATIC,
							  0);
			if (!(new_state & P8_UX_STATE_INHERIT_BINDER))
				WRITE_ONCE(task->se.ux_depth, 0);
		}

		put_task_struct(task);
		applied++;
	}

	kfree(kbuf);
	if (ret)
		return ret;

	atomic64_set(&p8_uifirst_last_tid_ops, applied);
	return count;
}

static ssize_t stats_show(struct kobject *kobj,
			  struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE,
		"enable=%d\npreempts=%lld\nsuppressed=%lld\nbinder_inherits=%lld\n",
		READ_ONCE(p8_uifirst_enable) ? 1 : 0,
		(long long)atomic64_read(&p8_uifirst_preempts),
		(long long)atomic64_read(&p8_uifirst_suppressed),
		(long long)atomic64_read(&p8_uifirst_binder_inherits));
}

static struct kobj_attribute enable_attr =
	__ATTR(enable, 0644, enable_show, enable_store);
static struct kobj_attribute ux_tid_attr =
	__ATTR(ux_tid, 0644, ux_tid_show, ux_tid_store);
static struct kobj_attribute stats_attr =
	__ATTR(stats, 0444, stats_show, NULL);

static struct attribute *p8_uifirst_attrs[] = {
	&enable_attr.attr,
	&ux_tid_attr.attr,
	&stats_attr.attr,
	NULL,
};

static struct attribute_group p8_uifirst_attr_group = {
	.attrs = p8_uifirst_attrs,
};

static int __init p8_uifirst_init(void)
{
	int ret;

	p8_uifirst_kobj = kobject_create_and_add("p8_uifirst", kernel_kobj);
	if (!p8_uifirst_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(p8_uifirst_kobj, &p8_uifirst_attr_group);
	if (ret) {
		kobject_put(p8_uifirst_kobj);
		p8_uifirst_kobj = NULL;
		pr_err("failed to create sysfs group: %d\n", ret);
		return ret;
	}

	pr_info("initialized /sys/kernel/p8_uifirst\n");
	return 0;
}
late_initcall(p8_uifirst_init);
