/* Included by extmod/modmachine.c. ports/zephyr/modmachine.c also needs Pin and Timer. */
#include <zephyr/kernel.h>

static void mp_machine_idle(void)
{
	k_yield();
}
