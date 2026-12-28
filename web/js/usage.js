// The Usage tab

import { $, el } from './dom.js';
import { OUTER, INNER, BUTTONS } from './badge-layout.js';

const SVG_NS = 'http://www.w3.org/2000/svg';
// in the order of BUTTONS
const NAMES = ['tl', 'tr', 'bl', 'br'];

function svg(tag, attributes, ...children) {
  const node = document.createElementNS(SVG_NS, tag);
  for (const [key, value] of Object.entries(attributes)) node.setAttribute(key, value);
  node.append(...children);
  return node;
}

function badgeIcon(pressed) {
  return svg('svg', { viewBox: '-10 -3 69.3 139.4' },
    svg('path', { d: OUTER + INNER, 'fill-rule': 'evenodd' }),
    ...BUTTONS.map(([cx, cy], i) => {
      const down = pressed.includes(NAMES[i]);
      return svg('circle', { cx, cy, r: down ? 9 : 4.5, class: down ? 'down' : '' });
    }));
}

// openTab(tab) selects a main tab
export function setupUsage(openTab) {
  // "tl+tr" is both at once, "tl|tr" either of them
  for (const box of document.querySelectorAll('.press-icons')) {
    const icons = box.dataset.buttons.split('|').map((pressed) => badgeIcon(pressed.split('+')));
    box.append(icons[0], ...icons.slice(1).flatMap((icon) => [el('span', {}, 'or'), icon]));
  }

  for (const link of document.querySelectorAll('[data-tab]')) {
    link.addEventListener('click', () => {
      const tab = document.getElementById(link.dataset.tab);
      openTab(tab);
      window.scrollTo(0, 0);
      // the menu replaces the tabs on narrow screens
      ($('#main-tabs').inert ? $('#main-tabs-menu') : tab).focus({ preventScroll: true });
    });
  }
}
