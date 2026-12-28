#ifndef __OPLUS_FUTEX_H__
#define __OPLUS_FUTEX_H__
#include <linux/futex.h>

void register_futex_vendor_hooks(void);
void unregister_futex_vendor_hooks(void);

#endif
