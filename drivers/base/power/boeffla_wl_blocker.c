/*
 * Author: andip71, 01.09.2017
 *
 * Version 1.1.0
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 */

#include <linux/module.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/device.h>
#include <linux/miscdevice.h>
#include <linux/printk.h>
#include <linux/string.h>

#include "boeffla_wl_blocker.h"

static char list_wl[LENGTH_LIST_WL] = {0};
static char list_wl_default[LENGTH_LIST_WL_DEFAULT] = {0};

char list_wl_search[LENGTH_LIST_WL_SEARCH] = {0};
bool wl_blocker_active = false;
bool wl_blocker_debug = false;

static void build_search_string(char *list1, char *list2)
{
	snprintf(list_wl_search, sizeof(list_wl_search), ";%s;%s;", list1, list2);

	if (strlen(list_wl_search) > 3)
		wl_blocker_active = true;
	else
		wl_blocker_active = false;
}

static ssize_t wakelock_blocker_show(struct device *dev,
				     struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n", list_wl);
}

static ssize_t wakelock_blocker_store(struct device *dev,
				      struct device_attribute *attr,
				      const char *buf, size_t n)
{
	int len = n;

	if (len > LENGTH_LIST_WL)
		return -EINVAL;

	memset(list_wl, 0, sizeof(list_wl));
	if (len > 0) {
		if (buf[len - 1] == '\n')
			len--;
		if (len >= LENGTH_LIST_WL)
			len = LENGTH_LIST_WL - 1;
		memcpy(list_wl, buf, len);
		list_wl[len] = '\0';
	}

	build_search_string(list_wl_default, list_wl);
	return n;
}

static ssize_t wakelock_blocker_default_show(struct device *dev,
					     struct device_attribute *attr,
					     char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n", list_wl_default);
}

static ssize_t wakelock_blocker_default_store(struct device *dev,
					      struct device_attribute *attr,
					      const char *buf, size_t n)
{
	int len = n;

	if (len > LENGTH_LIST_WL_DEFAULT)
		return -EINVAL;

	memset(list_wl_default, 0, sizeof(list_wl_default));
	if (len > 0) {
		if (buf[len - 1] == '\n')
			len--;
		if (len >= LENGTH_LIST_WL_DEFAULT)
			len = LENGTH_LIST_WL_DEFAULT - 1;
		memcpy(list_wl_default, buf, len);
		list_wl_default[len] = '\0';
	}

	build_search_string(list_wl_default, list_wl);
	return n;
}

static ssize_t debug_show(struct device *dev,
			  struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "Debug status: %d\n\n"
			 "List default: %s\nList user: %s\n"
			 "List search: %s\nActive: %d\n",
			 wl_blocker_debug, list_wl_default, list_wl,
			 list_wl_search, wl_blocker_active);
}

static ssize_t debug_store(struct device *dev,
			   struct device_attribute *attr,
			   const char *buf, size_t n)
{
	int ret;
	unsigned int val;

	ret = sscanf(buf, "%u", &val);
	if (ret != 1)
		return -EINVAL;

	wl_blocker_debug = (val != 0);
	return n;
}

static ssize_t version_show(struct device *dev,
			    struct device_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%s\n", BOEFFLA_WL_BLOCKER_VERSION);
}

static DEVICE_ATTR(wakelock_blocker, 0644,
		   wakelock_blocker_show, wakelock_blocker_store);
static DEVICE_ATTR(wakelock_blocker_default, 0644,
		   wakelock_blocker_default_show,
		   wakelock_blocker_default_store);
static DEVICE_ATTR(debug, 0644, debug_show, debug_store);
static DEVICE_ATTR(version, 0444, version_show, NULL);

static struct attribute *boeffla_wl_blocker_attributes[] = {
	&dev_attr_wakelock_blocker.attr,
	&dev_attr_wakelock_blocker_default.attr,
	&dev_attr_debug.attr,
	&dev_attr_version.attr,
	NULL
};

static struct attribute_group boeffla_wl_blocker_control_group = {
	.attrs = boeffla_wl_blocker_attributes,
};

static struct miscdevice boeffla_wl_blocker_control_device = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "boeffla_wakelock_blocker",
};

static int __init boeffla_wl_blocker_init(void)
{
	int ret;

	ret = misc_register(&boeffla_wl_blocker_control_device);
	if (ret) {
		pr_err("Boeffla WL blocker: misc_register failed (%d)\n", ret);
		return ret;
	}

	ret = sysfs_create_group(&boeffla_wl_blocker_control_device.this_device->kobj,
				 &boeffla_wl_blocker_control_group);
	if (ret) {
		misc_deregister(&boeffla_wl_blocker_control_device);
		pr_err("Boeffla WL blocker: sysfs_create_group failed (%d)\n", ret);
		return ret;
	}

	strlcpy(list_wl_default, LIST_WL_DEFAULT, sizeof(list_wl_default));
	build_search_string(list_wl_default, list_wl);

	pr_info("Boeffla WL blocker: v%s initialized (default: %s)\n",
		BOEFFLA_WL_BLOCKER_VERSION, list_wl_default);
	return 0;
}

static void __exit boeffla_wl_blocker_exit(void)
{
	sysfs_remove_group(&boeffla_wl_blocker_control_device.this_device->kobj,
			   &boeffla_wl_blocker_control_group);
	misc_deregister(&boeffla_wl_blocker_control_device);
}

module_init(boeffla_wl_blocker_init);
module_exit(boeffla_wl_blocker_exit);

MODULE_AUTHOR("andip71");
MODULE_DESCRIPTION("Boeffla generic wakelock blocker driver");
MODULE_LICENSE("GPL v2");
