/* What only the simulator has, see docs/SIMULATOR.md */
#ifndef SIM_H
#define SIM_H

/* Call before Bluetooth is turned on */
void sim_create_identity(void);

/* Runs the script from the command line, again whenever its file changes. Needs the storage. */
void sim_watch_script(void);

/*
 * Call regularly while a script runs, with about how long the last part takes on a
 * badge. Simulated time stands still otherwise, and loops that wait would never end.
 */
void sim_script_ran(unsigned int us);

#endif
