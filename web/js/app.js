// Shared state. Only one operation talks to the badge at a time.

import { SmpClient } from './smp.js';
import { Badge } from './badge.js';
import { notify } from './dom.js';

class App extends EventTarget {
  smp = new SmpClient();
  badge = new Badge(this.smp);
  ready = false;
  busy = false;
  version = null;
  // set while a disconnect is expected
  restarting = false;
  needsPresses = false;
  // 'nrf52840' (rev1) or 'nrf54lm20a' (rev2)
  soc = null;
  // firmware is installed through the Bluetooth firmware loader (rev2 and rev1's large firmware)
  fwLoader = false;
  // connected to the firmware loader
  inLoader = false;
  images = [];

  #job = null;

  constructor() {
    super();
    this.smp.addEventListener('disconnect', () => {
      this.ready = false;
      this.changed();
    });
  }

  // the kind of firmware this badge takes, a key of LAYOUTS
  get target() {
    return this.soc === 'nrf52840' && this.fwLoader ? 'nrf52840-loader' : this.soc;
  }

  changed() {
    this.dispatchEvent(new Event('change'));
  }

  // Background work (previews) is stopped for anything the user starts.
  async run(task) {
    if (this.busy) return;
    this.busy = true;
    this.changed();
    try {
      await this.stopBackground();
      await task();
    } catch (error) {
      notify(error.message || String(error), 'error');
    } finally {
      this.busy = false;
      this.changed();
    }
  }

  background(task) {
    if (this.busy || this.#job || !this.ready) return;
    const controller = new AbortController();
    const job = { controller };
    this.#job = job;
    job.done = Promise.resolve()
      .then(() => task(controller.signal))
      .catch((error) => {
        if (!controller.signal.aborted) notify(error.message, 'error');
      })
      .finally(() => {
        this.#job = null;
        // may have been restarted while still stopping
        if (controller.signal.aborted) this.changed();
      });
  }

  async stopBackground() {
    const job = this.#job;
    job?.controller.abort();
    await job?.done;
  }
}

export const app = new App();
