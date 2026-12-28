/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _OPLUS_LOCK_BOOST_H
#define _OPLUS_LOCK_BOOST_H

struct task_struct;
struct rq;

extern void lock_delay_resched_fini(void);

void register_lock_boost_vendor_hooks(void);
void unregister_lock_boost_vendor_hooks(void);

#endif /* _OPLUS_LOCK_BOOST_H */
