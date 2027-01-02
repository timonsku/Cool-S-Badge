/* MicroPython configuration for scripts on the badge */
#include <alloca.h>
#include <stdbool.h>
#include <stdint.h>

#define MICROPY_CONFIG_ROM_LEVEL		(MICROPY_CONFIG_ROM_LEVEL_EXTRA_FEATURES)

#define MICROPY_ENABLE_COMPILER			(1)
#define MICROPY_ENABLE_GC			(1)
#define MICROPY_FLOAT_IMPL			(MICROPY_FLOAT_IMPL_FLOAT)
#define MICROPY_LONGINT_IMPL			(MICROPY_LONGINT_IMPL_MPZ)
#define MICROPY_ENABLE_SOURCE_LINE		(1)
#define MICROPY_STACK_CHECK			(1)
#define MICROPY_STACK_CHECK_MARGIN		(2048)
/* Lets running out of memory be reported */
#define MICROPY_ENABLE_EMERGENCY_EXCEPTION_BUF	(1)
#define MICROPY_EMERGENCY_EXCEPTION_BUF_SIZE	(256)

/* No files, imports from storage or REPL */
#define MICROPY_ENABLE_EXTERNAL_IMPORT		(0)
#define MICROPY_PERSISTENT_CODE_LOAD		(0)
#define MICROPY_HELPER_REPL			(0)
#define MICROPY_PY_IO				(0)
#define MICROPY_PY_SYS_STDFILES			(0)
#define MICROPY_PY_SYS_STDIO_BUFFER		(0)
#define MICROPY_PY_SYS_PS1_PS2			(0)
#define MICROPY_PY_BUILTINS_HELP		(0)
#define MICROPY_PY_BUILTINS_INPUT		(0)
#define MICROPY_PY_MICROPYTHON			(0)
#define MICROPY_PY_BUILTINS_EXECFILE		(0)
#define MICROPY_PY_UCTYPES			(0)

#define MICROPY_PY_SYS_PLATFORM			"cool-s"

#define MICROPY_PY_TIME				(1)
#define MICROPY_PY_RANDOM			(1)
#define MICROPY_PY_RANDOM_SEED_INIT_FUNC	(py_random_seed())
uint32_t py_random_seed(void);

/* machine.I2C from MicroPython's Zephyr port */
#define MICROPY_PY_MACHINE			(1)
#define MICROPY_PY_MACHINE_INCLUDEFILE		<modmachine.c>
#ifdef CONFIG_I2C
#define MICROPY_PY_MACHINE_I2C			(1)
#endif
#define MICROPY_PY_MACHINE_I2C_TRANSFER_WRITE1	(1)
#define MICROPY_PY_MACHINE_DISABLE_IRQ_ENABLE_IRQ (0)
#define MICROPY_PY_MACHINE_MEMX			(0)
#define MICROPY_PY_MACHINE_PIN_BASE		(0)
#define MICROPY_PY_MACHINE_SIGNAL		(0)

/* Raised to stop a script, again at every branch in case it is caught */
#define MICROPY_KBD_EXCEPTION			(1)
bool script_stopping(void);
void mp_sched_keyboard_interrupt(void);
#ifdef CONFIG_BADGE_SIMULATOR
void sim_script_ran(unsigned int us);
/* gcc does not know that nlr_push() returns twice */
#define MICROPY_NLR_SETJMP			(1)
#else
#define sim_script_ran(us)
#endif
#define MICROPY_VM_HOOK_LOOP                                                                       \
	sim_script_ran(4);                                                                         \
	if (script_stopping()) {                                                                   \
		mp_sched_keyboard_interrupt();                                                     \
	}
/* also during long calls like I2C.scan() */
#define MICROPY_INTERNAL_EVENT_HOOK		MICROPY_VM_HOOK_LOOP

typedef long mp_off_t;
#define MP_SSIZE_MAX				INT32_MAX

#define MP_STATE_PORT MP_STATE_VM
