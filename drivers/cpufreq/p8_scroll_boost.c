/*
 * P8 (TB-8703F / msm8953) scroll-only CPU frequency boost.
 *
 * Experimental companion to the 2304 MHz OPP: watch the multi-touch
 * touchscreen and, only while a finger is actually sliding across the
 * screen, temporarily pin the shared CPU policy to the opt-in top OPP.
 * Taps, stationary holds, key presses, screen-off, power-save/thermal
 * capped policies and every other scenario stay on the normal limits.
 *
 * The boost is applied via the CPUFREQ_ADJUST notifier, which sees every
 * policy update with new_policy->min/max initialised from user_policy.
 * On release we call cpufreq_update_policy() so the normal user_policy
 * (PowerHAL INTERACTION min, 2208 MHz ceiling) is restored.
 */

#define pr_fmt(fmt) "p8-scroll-boost: " fmt

#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/input.h>
#include <linux/cpufreq.h>
#include <linux/cpu.h>
#include <linux/workqueue.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>

#define P8_MAX_SLOTS		10
#define P8_MIN_IDLE_MS		20

struct p8_scroll_slot {
	int x;
	int y;
	int pending_x;
	int pending_y;
	bool has_pos;
	bool pending;
};

static bool p8_scroll_enable = true;
static unsigned int p8_scroll_threshold_px = 12;
static unsigned int p8_scroll_idle_ms = 140;
static unsigned int p8_scroll_fling_ms = 350;
static unsigned int p8_scroll_target_khz = 2496000;
static unsigned int p8_scroll_base_max_khz = 2208000;

/* Read-only diagnostics. */
static unsigned int p8_scroll_active;
static unsigned int p8_scroll_triggers;

static DEFINE_SPINLOCK(p8_scroll_lock);

static struct p8_scroll_slot p8_slots[P8_MAX_SLOTS];
static int p8_cur_slot;
static int p8_primary_slot = -1;
static int p8_start_x;
static int p8_start_y;
static int p8_last_x;
static int p8_last_y;
static bool p8_gesture_started;
static bool p8_gesture_boosted;
static unsigned long p8_last_move_jiffies;

static struct timer_list p8_scroll_timer;
static struct work_struct p8_scroll_policy_work;
static struct notifier_block p8_scroll_cpufreq_nb;

static void p8_scroll_reset_gesture_locked(void)
{
	int i;

	for (i = 0; i < P8_MAX_SLOTS; i++) {
		memset(&p8_slots[i], 0, sizeof(p8_slots[i]));
	}
	p8_primary_slot = -1;
	p8_gesture_started = false;
	p8_gesture_boosted = false;
	p8_cur_slot = 0;
}

static unsigned int p8_scroll_idle_jiffies(void)
{
	unsigned int ms = READ_ONCE(p8_scroll_idle_ms);

	if (ms < P8_MIN_IDLE_MS)
		ms = P8_MIN_IDLE_MS;
	return msecs_to_jiffies(ms);
}

static void p8_scroll_policy_work_fn(struct work_struct *work)
{
	unsigned int cpu;

	get_online_cpus();
	/* All 8 MSM8953 cores share a single cpufreq policy; updating once
	 * avoids 8x redundant policy lock/notifier churn per gesture edge. */
	cpu = cpumask_first(cpu_online_mask);
	if (cpu < nr_cpu_ids)
		cpufreq_update_policy(cpu);
	put_online_cpus();
}

static void p8_scroll_timer_fn(unsigned long data)
{
	unsigned long flags;
	bool changed = false;
	unsigned long expire;

	spin_lock_irqsave(&p8_scroll_lock, flags);
	if (p8_gesture_boosted) {
		expire = p8_last_move_jiffies + p8_scroll_idle_jiffies();
		if (time_before(jiffies, expire)) {
			mod_timer(&p8_scroll_timer, expire);
		} else {
			p8_gesture_boosted = false;
			WRITE_ONCE(p8_scroll_active, 0);
			changed = true;
		}
	} else if (READ_ONCE(p8_scroll_active)) {
		/* Fling coast tail expired after finger lift. */
		WRITE_ONCE(p8_scroll_active, 0);
		changed = true;
	}
	spin_unlock_irqrestore(&p8_scroll_lock, flags);

	if (changed)
		schedule_work(&p8_scroll_policy_work);
}

static int p8_scroll_cpufreq_notify(struct notifier_block *nb,
				    unsigned long val, void *data)
{
	struct cpufreq_policy *policy = data;
	unsigned int target = READ_ONCE(p8_scroll_target_khz);
	unsigned int base_max = READ_ONCE(p8_scroll_base_max_khz);

	if (val != CPUFREQ_ADJUST)
		return NOTIFY_OK;

	if (!READ_ONCE(p8_scroll_enable) || !READ_ONCE(p8_scroll_active))
		return NOTIFY_OK;

	/* Only boost when the normal ceiling is still in effect. */
	if (policy->user_policy.max != base_max)
		return NOTIFY_OK;
	if (policy->max < base_max)
		return NOTIFY_OK;

	/* Respect the hardware frequency table. */
	if (target <= base_max || target > policy->cpuinfo.max_freq)
		return NOTIFY_OK;
	if (policy->min > target)
		return NOTIFY_OK;

	policy->min = target;
	policy->max = target;
	return NOTIFY_OK;
}

static void p8_scroll_event(struct input_handle *handle,
			    unsigned int type, unsigned int code, int value)
{
	unsigned long flags;
	bool start = false;
	bool stop = false;
	bool end_gesture = false;
	int i;

	if (!READ_ONCE(p8_scroll_enable))
		return;

	spin_lock_irqsave(&p8_scroll_lock, flags);

	if (type == EV_ABS) {
		switch (code) {
		case ABS_MT_SLOT:
			if (value >= 0 && value < P8_MAX_SLOTS)
				p8_cur_slot = value;
			break;
		case ABS_MT_POSITION_X:
			p8_slots[p8_cur_slot].pending_x = value;
			p8_slots[p8_cur_slot].pending = true;
			break;
		case ABS_MT_POSITION_Y:
			p8_slots[p8_cur_slot].pending_y = value;
			p8_slots[p8_cur_slot].pending = true;
			break;
		case ABS_X:
			p8_slots[0].pending_x = value;
			p8_slots[0].pending = true;
			break;
		case ABS_Y:
			p8_slots[0].pending_y = value;
			p8_slots[0].pending = true;
			break;
		default:
			break;
		}
	} else if (type == EV_KEY && code == BTN_TOUCH) {
		if (value == 0) {
			unsigned int fling_ms = READ_ONCE(p8_scroll_fling_ms);

			end_gesture = true;
			if (p8_gesture_boosted) {
				p8_gesture_boosted = false;
				if (fling_ms > 0) {
					/* Keep scroll boost alive briefly for
					 * smooth fling deceleration coast. */
					mod_timer(&p8_scroll_timer,
						  jiffies +
						  msecs_to_jiffies(fling_ms));
				} else {
					WRITE_ONCE(p8_scroll_active, 0);
					stop = true;
					if (timer_pending(&p8_scroll_timer))
						del_timer(&p8_scroll_timer);
				}
			} else if (!READ_ONCE(p8_scroll_active) &&
				   timer_pending(&p8_scroll_timer)) {
				del_timer(&p8_scroll_timer);
			}
		}
	} else if (type == EV_SYN && code == SYN_REPORT) {
		for (i = 0; i < P8_MAX_SLOTS; i++) {
			struct p8_scroll_slot *s = &p8_slots[i];
			int dx, dy, ddx, ddy;

			if (!s->pending)
				continue;
			s->pending = false;

			if (p8_primary_slot < 0)
				p8_primary_slot = i;
			if (i != p8_primary_slot)
				continue;

			if (!s->has_pos) {
				s->has_pos = true;
				s->x = s->pending_x;
				s->y = s->pending_y;
				p8_start_x = s->x;
				p8_start_y = s->y;
				p8_last_x = s->x;
				p8_last_y = s->y;
				p8_gesture_started = true;
				continue;
			}

			dx = abs(s->pending_x - p8_last_x);
			dy = abs(s->pending_y - p8_last_y);
			if (dx + dy == 0)
				continue;

			s->x = s->pending_x;
			s->y = s->pending_y;
			p8_last_x = s->x;
			p8_last_y = s->y;

			if (!p8_gesture_boosted) {
				ddx = abs(s->x - p8_start_x);
				ddy = abs(s->y - p8_start_y);
				if ((unsigned int)(ddx + ddy) >=
				    READ_ONCE(p8_scroll_threshold_px)) {
					p8_gesture_boosted = true;
					WRITE_ONCE(p8_scroll_active, 1);
					WRITE_ONCE(p8_scroll_triggers,
						   p8_scroll_triggers + 1);
					p8_last_move_jiffies = jiffies;
					mod_timer(&p8_scroll_timer,
						  jiffies +
						  p8_scroll_idle_jiffies());
					start = true;
				}
			} else {
				p8_last_move_jiffies = jiffies;
				mod_timer(&p8_scroll_timer,
					  jiffies + p8_scroll_idle_jiffies());
			}
		}
	}

	if (end_gesture)
		p8_scroll_reset_gesture_locked();

	spin_unlock_irqrestore(&p8_scroll_lock, flags);

	if (start || stop)
		schedule_work(&p8_scroll_policy_work);
}

static int p8_scroll_input_connect(struct input_handler *handler,
				   struct input_dev *dev,
				   const struct input_device_id *id)
{
	struct input_handle *handle;
	int error;

	handle = kzalloc(sizeof(*handle), GFP_KERNEL);
	if (!handle)
		return -ENOMEM;

	handle->dev = dev;
	handle->handler = handler;
	handle->name = "p8_scroll_boost";

	error = input_register_handle(handle);
	if (error)
		goto err_free;

	error = input_open_device(handle);
	if (error)
		goto err_unregister;

	return 0;

err_unregister:
	input_unregister_handle(handle);
err_free:
	kfree(handle);
	return error;
}

static void p8_scroll_input_disconnect(struct input_handle *handle)
{
	input_close_device(handle);
	input_unregister_handle(handle);
	kfree(handle);
}

static const struct input_device_id p8_scroll_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT |
			 INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = { [BIT_WORD(ABS_MT_POSITION_X)] =
			BIT_MASK(ABS_MT_POSITION_X) |
			BIT_MASK(ABS_MT_POSITION_Y) },
	},
	{ },
};

static struct input_handler p8_scroll_input_handler = {
	.event		= p8_scroll_event,
	.connect	= p8_scroll_input_connect,
	.disconnect	= p8_scroll_input_disconnect,
	.name		= "p8_scroll_boost",
	.id_table	= p8_scroll_ids,
};

static int set_p8_scroll_enable(const char *val,
				const struct kernel_param *kp)
{
	unsigned long flags;
	bool changed = false;
	int ret;

	ret = param_set_bool(val, kp);
	if (ret)
		return ret;

	if (!p8_scroll_enable) {
		spin_lock_irqsave(&p8_scroll_lock, flags);
		if (p8_gesture_boosted || READ_ONCE(p8_scroll_active)) {
			p8_gesture_boosted = false;
			WRITE_ONCE(p8_scroll_active, 0);
			changed = true;
		}
		if (timer_pending(&p8_scroll_timer))
			del_timer(&p8_scroll_timer);
		spin_unlock_irqrestore(&p8_scroll_lock, flags);
		if (changed)
			schedule_work(&p8_scroll_policy_work);
	}

	return 0;
}

static const struct kernel_param_ops p8_scroll_enable_ops = {
	.set = set_p8_scroll_enable,
	.get = param_get_bool,
};
module_param_cb(enable, &p8_scroll_enable_ops, &p8_scroll_enable, 0644);

module_param_named(threshold_px, p8_scroll_threshold_px, uint, 0644);
module_param_named(idle_ms, p8_scroll_idle_ms, uint, 0644);
module_param_named(fling_ms, p8_scroll_fling_ms, uint, 0644);
module_param_named(target_khz, p8_scroll_target_khz, uint, 0644);
module_param_named(base_max_khz, p8_scroll_base_max_khz, uint, 0644);
module_param_named(active, p8_scroll_active, uint, 0444);
module_param_named(triggers, p8_scroll_triggers, uint, 0444);

static struct notifier_block p8_scroll_cpufreq_nb = {
	.notifier_call = p8_scroll_cpufreq_notify,
};

static int __init p8_scroll_boost_init(void)
{
	int ret;

	setup_timer(&p8_scroll_timer, p8_scroll_timer_fn, 0);
	INIT_WORK(&p8_scroll_policy_work, p8_scroll_policy_work_fn);

	ret = cpufreq_register_notifier(&p8_scroll_cpufreq_nb,
					CPUFREQ_POLICY_NOTIFIER);
	if (ret) {
		pr_err("failed to register cpufreq notifier: %d\n", ret);
		return ret;
	}

	ret = input_register_handler(&p8_scroll_input_handler);
	if (ret) {
		pr_err("failed to register input handler: %d\n", ret);
		cpufreq_unregister_notifier(&p8_scroll_cpufreq_nb,
					    CPUFREQ_POLICY_NOTIFIER);
		return ret;
	}

	pr_info("initialized: target=%u kHz base_max=%u kHz threshold=%u px idle=%u ms\n",
		p8_scroll_target_khz, p8_scroll_base_max_khz,
		p8_scroll_threshold_px, p8_scroll_idle_ms);
	return 0;
}
late_initcall(p8_scroll_boost_init);
