// Text output that is shown in one or more elements.

import { el } from './dom.js';

// older output is dropped
const MAX_TEXT = 256 * 1024;

export class LogView {
  text = '';
  #views;
  #name;
  #onChange;
  #queued = false;

  // views: { pre, tail }, where tail limits the view to that many characters
  constructor(name, views, onChange = () => {}) {
    this.#name = name;
    this.#views = views;
    this.#onChange = onChange;
  }

  append(more) {
    this.text += more;
    if (this.text.length > MAX_TEXT) {
      const cut = this.text.indexOf('\n', this.text.length - MAX_TEXT);
      this.text = this.text.slice(cut < 0 ? this.text.length - MAX_TEXT : cut + 1);
    }
    this.render();
  }

  // a line of its own, not from the badge
  mark(what) {
    if (this.text && !this.text.endsWith('\n')) this.append('\n');
    this.append(`--- ${what} ${new Date().toLocaleTimeString()} ---\n`);
  }

  // limited to once per frame
  render() {
    if (this.#queued) return;
    this.#queued = true;
    requestAnimationFrame(() => {
      this.#queued = false;
      this.#onChange();
      for (const { pre, tail } of this.#views) {
        if (pre.offsetParent === null) continue; // hidden, filled in when shown
        const atEnd = pre.scrollHeight - pre.scrollTop - pre.clientHeight < 24;
        pre.textContent = tail ? this.text.slice(-tail) : this.text;
        if (atEnd) pre.scrollTop = pre.scrollHeight;
      }
    });
  }

  // call when a view becomes visible
  show() {
    this.render();
    requestAnimationFrame(() => {
      for (const { pre } of this.#views) pre.scrollTop = pre.scrollHeight;
    });
  }

  clear() {
    this.text = '';
    for (const { pre } of this.#views) pre.textContent = '';
    this.#onChange();
  }

  download() {
    const url = URL.createObjectURL(new Blob([this.text], { type: 'text/plain' }));
    const link = el('a', { href: url, download: `${this.#name}-${new Date().toISOString().slice(0, 19).replace(/:/g, '-')}.txt` });
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  }
}
