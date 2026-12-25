// Minimal single-threaded atomic helpers for libgcc builtins missing on
// Symbian's ARMv5 libgcc (used by PhysFS reference counting).
extern "C" unsigned int __sync_fetch_and_add_4(volatile void *ptr, unsigned int value)
{
	volatile unsigned int *p = (volatile unsigned int *) ptr;
	unsigned int old = *p;
	*p = old + value;
	return old;
}

extern "C" unsigned int __sync_val_compare_and_swap_4(volatile void *ptr, unsigned int oldval, unsigned int newval)
{
	volatile unsigned int *p = (volatile unsigned int *) ptr;
	unsigned int old = *p;
	if (old == oldval)
		*p = newval;
	return old;
}
