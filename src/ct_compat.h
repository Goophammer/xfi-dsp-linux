/* SPDX-License-Identifier: GPL-2.0-only */
/* kernel differences the driver has to follow */
#ifndef CT_COMPAT_H
#define CT_COMPAT_H

#include <linux/version.h>
#include <linux/workqueue.h>

/*
 * The queue of the works that are moved with mod_delayed_work() (jack polls, Rear Override). system_wq is deprecated ("this will
 * be removed"; 7.3 warns at the first use) in favour of system_percpu_wq, which came during 6.17/6.18. A work also queues itself
 * again on THIS queue, not with schedule_delayed_work(): they can be two queues, and a work may run twice at once on two.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 18, 0)
#define CT_SYSTEM_WQ	system_percpu_wq
#else
#define CT_SYSTEM_WQ	system_wq
#endif

#endif /* CT_COMPAT_H */
