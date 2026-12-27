// The Code tab, an editor for Lua and Python scripts

import { app } from './app.js';
import { $, el, notify, confirmDialog } from './dom.js';
import { FORMATS, deviceName, formatBytes } from './formats.js';
import { LANGUAGES } from './languages.js';
import { uploadFiles, filesOn, canUpload, whyUnsupported } from './media.js';
import { hasChaosComm } from './settings.js';

const STORAGE_KEY = 'cool-s-script';
// time for a script to fail before checking its status
const SETTLE_MS = 1500;
const POLL_MS = 3000;

// whether the badge can run an example, all are offered without one
const canRun = (needs = {}) => !app.ready ||
  ((!needs.accel || app.soc === 'nrf54lm20a') && (!needs.chaosComm || hasChaosComm()));

// key of LANGUAGES, also the script's folder and extension
let language = 'lua';
let name = 'script';
// last loaded or uploaded text, to detect unsaved changes
let savedText = '';
// the script last run from this tab
let ranName = null;
let status = null;
let uploading = false;

// ---- syntax colouring ----

const escapeHtml = (text) => text.replace(/[&<>]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;' })[c]);

// The HTML of each line.
function highlight(text) {
  const { token: pattern, keywords, builtins } = LANGUAGES[language];
  let html = '';
  let last = 0;
  for (const match of text.matchAll(pattern)) {
    html += escapeHtml(text.slice(last, match.index));
    last = match.index + match[0].length;
    const [token] = match;
    const { comment, string, number, word } = match.groups;
    let kind = null;
    if (comment) kind = 'comment';
    else if (string) kind = 'string';
    else if (number) kind = 'number';
    else if (keywords.has(word)) kind = 'keyword';
    else if (builtins.has(word)) kind = 'builtin';
    // long strings and comments need a span per line
    html += kind
      ? token.split('\n').map((line) => `<span class="tok-${kind}">${escapeHtml(line)}</span>`).join('\n')
      : escapeHtml(token);
  }
  return (html + escapeHtml(text.slice(last))).split('\n');
}

// ---- editor ----

const area = () => $('#code-text');
const text = () => area().value;

// lines drawn above and below the ones in view
const LINE_MARGIN = 20;
let lines = [];
// the range of lines drawn
let drawn = null;

// Parses the line number from errors like "fire.lua:12: ...".
function errorLine() {
  const match = status?.error?.match(/^[^:]+:(\d+):/);
  return match && ranName && status.path?.endsWith(`/${ranName}`) ? Number(match[1]) : null;
}

function render() {
  lines = highlight(text());
  drawn = null;
  $('#code-gutter').style.minWidth = `calc(${String(lines.length).length}ch + 20px)`;
  drawLines();
  update();
}

// Draws only the lines in view, as scripts can have thousands.
function drawLines() {
  const { scrollTop, scrollLeft, clientHeight } = area();
  const lineHeight = parseFloat(getComputedStyle(area()).lineHeight);
  const first = Math.max(0, Math.floor(scrollTop / lineHeight) - LINE_MARGIN);
  const last = Math.min(lines.length, Math.ceil((scrollTop + clientHeight) / lineHeight) + LINE_MARGIN);
  if (drawn !== `${first}-${last}`) {
    drawn = `${first}-${last}`;
    const bad = errorLine();
    $('#code-highlight').innerHTML = `${lines.slice(first, last).join('\n')}\n`;
    $('#code-gutter').replaceChildren(...Array.from({ length: Math.max(0, last - first) }, (_, i) =>
      el('span', { className: first + i + 1 === bad ? 'bad' : '' }, String(first + i + 1))));
  }
  const top = first * lineHeight - scrollTop;
  $('#code-highlight').style.transform = `translate(${-scrollLeft}px, ${top}px)`;
  $('#code-gutter').style.transform = `translateY(${top}px)`;
}

function save() {
  localStorage.setItem(STORAGE_KEY, JSON.stringify({ language, name, text: text(), savedText }));
}

function load() {
  try {
    const saved = JSON.parse(localStorage.getItem(STORAGE_KEY));
    if (saved && typeof saved.text === 'string') {
      if (Object.hasOwn(LANGUAGES, saved.language ?? '')) language = saved.language;
      name = typeof saved.name === 'string' ? saved.name : name;
      savedText = typeof saved.savedText === 'string' ? saved.savedText : '';
      return saved.text;
    }
  } catch {
    // start with the starter script
  }
  // the starter script does not need saving
  savedText = LANGUAGES[language].starter;
  return savedText;
}

// Uses the browser's insert command, so that undo keeps working.
function insert(value) {
  if (!document.execCommand('insertText', false, value)) {
    area().setRangeText(value, area().selectionStart, area().selectionEnd, 'end');
  }
}

function lineStart(value, pos) {
  return value.lastIndexOf('\n', pos - 1) + 1;
}

// Indentation with Tab, Shift+Tab and Enter.
function onKeyDown(event) {
  const input = area();
  const value = input.value;
  const { selectionStart: start, selectionEnd: end } = input;
  const { indent: step, opens, closes } = LANGUAGES[language];

  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 's') {
    event.preventDefault();
    if (!$('#code-run').disabled) uploadScript(true);
    return;
  }
  if (event.key === 'Tab' && !event.ctrlKey && !event.altKey && !event.metaKey) {
    event.preventDefault();
    if (start === end && !event.shiftKey) {
      insert(step);
      return;
    }
    // select whole lines, then replace them
    const from = lineStart(value, start);
    const to = end > start && value[end - 1] === '\n' ? end - 1 : end;
    const lines = value.slice(from, to).split('\n');
    const outdent = new RegExp(`^ {1,${step.length}}|^\\t`);
    const changed = lines.map((line) => (event.shiftKey ? line.replace(outdent, '') : step + line));
    input.setSelectionRange(from, to);
    insert(changed.join('\n'));
    input.setSelectionRange(from, from + changed.join('\n').length);
    return;
  }
  if (event.key === 'Enter' && !event.ctrlKey && !event.altKey && !event.metaKey) {
    event.preventDefault();
    const current = value.slice(lineStart(value, start), start);
    let indent = current.match(/^\s*/)[0];
    if (opens(current)) indent += step;
    else if (closes(current)) indent = indent.slice(step.length);
    insert(`\n${indent}`);
    return;
  }
  // Backspace removes a whole step, as Python has no "end" to outdent
  if (language === 'py' && event.key === 'Backspace' && start === end && !event.ctrlKey && !event.altKey &&
      !event.metaKey) {
    const before = value.slice(lineStart(value, start), start);
    if (/^ +$/.test(before)) input.setSelectionRange(start - ((before.length - 1) % step.length + 1), start);
    return;
  }
  // outdent when "end" is typed on an indented line
  if (language === 'lua' && event.key === 'd' && value.slice(lineStart(value, start), start).match(/^\s+en$/) && start === end) {
    const from = lineStart(value, start);
    const line = value.slice(from, start);
    if (line.startsWith(step)) {
      event.preventDefault();
      input.setSelectionRange(from, start);
      insert(`${line.slice(step.length)}d`);
    }
  }
}

// ---- files ----

const fileName = () => deviceName(`${name.trim() || 'script'}.${language}`, language);
const dirty = () => text() !== savedText;

async function replaceText(value, newName, newLanguage) {
  if (dirty() && text() !== value &&
      !(await confirmDialog('Discard your changes?', `The changes to ${fileName()} are not on the badge or downloaded.`,
        'Discard'))) {
    return false;
  }
  area().value = value;
  area().setSelectionRange(0, 0);
  area().scrollTop = 0;
  language = newLanguage;
  name = newName.replace(FORMATS[language].extension, '');
  $('#code-name').value = name;
  savedText = value;
  status = null;
  ranName = null;
  save();
  render();
  return true;
}

function fillOpenMenu() {
  const menu = $('#code-open');
  const languages = Object.keys(LANGUAGES);
  const groups = [
    el('option', { value: '', textContent: 'Open…', disabled: true, selected: true }),
    ...languages.map((key) => el('option', { value: `new:${key}`, textContent: `New ${FORMATS[key].label} script` })),
    el('option', { value: 'file:', textContent: 'File on this computer…' }),
    ...languages.map((key) => el('optgroup', { label: `${FORMATS[key].label} examples` },
      ...LANGUAGES[key].examples.filter(([, , needs]) => canRun(needs))
        .map(([file, label]) => el('option', { value: `example:${key}/${file}`, textContent: label })))),
  ];
  const badgeFiles = languages.flatMap((key) => (filesOn(key) ?? []).map((file) => `${key}/${file.name}`));
  if (app.ready && badgeFiles.length) {
    groups.push(el('optgroup', { label: 'On the badge' },
      ...badgeFiles.map((path) => el('option', { value: `badge:${path}`, textContent: path.split('/')[1] }))));
  }
  menu.replaceChildren(...groups);
  menu.disabled = app.busy;
}

async function openChoice(choice) {
  const [, kind, key, file] = choice.match(/^(\w+):(\w*)\/?(.*)$/);
  if (kind === 'new') {
    await replaceText(LANGUAGES[key].starter, 'script', key);
  } else if (kind === 'file') {
    $('#code-file').click();
  } else if (kind === 'example') {
    const response = await fetch(`examples/${file}`);
    if (!response.ok) throw new Error(`Could not load the example ${file}.`);
    await replaceText(await response.text(), file, key);
  } else if (kind === 'badge') {
    await editScript(key, file);
  }
}

// Opens a script from the badge.
export async function editScript(folder, file) {
  $('#tab-code').click();
  let data = null;
  await app.run(async () => {
    data = await app.badge.download(folder, file);
  });
  if (!data) return;
  const value = new TextDecoder().decode(data);
  if (await replaceText(value, file, folder)) ranName = file;
}

async function uploadScript(run) {
  const data = new TextEncoder().encode(text());
  const { inspect, maxSize } = FORMATS[language];
  if (!inspect(data)) {
    notify(`The script is empty or larger than ${formatBytes(maxSize)}.`, 'error');
    return;
  }
  const folder = language;
  const file = fileName();
  uploading = true;
  update();
  try {
    const uploaded = await uploadFiles([new File([data], file)],
      { folder, progress: showProgress, replace: true, show: false });
    if (!uploaded) return;
    savedText = text();
    save();
    if (run) await runOnBadge(folder, file);
  } finally {
    uploading = false;
    update();
  }
}

async function runOnBadge(folder, file) {
  await app.run(async () => {
    if (!(await app.badge.runScript(folder, file))) {
      notify('The firmware on this badge cannot start scripts from here. Update it, or pick the script with ' +
        'the buttons on the badge.');
      return;
    }
    ranName = file;
    status = { running: true, path: '', error: '' };
    render();
    await new Promise((resolve) => setTimeout(resolve, SETTLE_MS));
    status = await app.badge.scriptStatus();
  });
  render();
  pollStatus();
}

// Polls for errors, as a script can also fail later on.
function pollStatus() {
  if (!ranName || $('#panel-code').hidden) return;
  app.background(async (signal) => {
    while (!signal.aborted && app.ready && ranName && !$('#panel-code').hidden) {
      await new Promise((resolve) => setTimeout(resolve, POLL_MS));
      if (signal.aborted) return;
      const next = await app.badge.scriptStatus();
      if (JSON.stringify(next) !== JSON.stringify(status)) {
        status = next;
        render();
      }
    }
  });
}

function download() {
  const url = URL.createObjectURL(new Blob([text()], { type: 'text/plain' }));
  const link = el('a', { href: url, download: fileName() });
  document.body.append(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
  savedText = text();
  save();
}

function showProgress(label, value = 0) {
  $('#code-progress').hidden = label === null;
  if (label === null) return;
  $('#code-progress-label').textContent = label;
  $('#code-progress-bar').value = value;
}

function showStatus() {
  const line = $('#code-status');
  line.className = 'status';
  line.replaceChildren();
  if (!ranName) {
    line.textContent = 'Upload and run shows the script on the badge, and any error it has here.';
    return;
  }
  if (!status) {
    line.textContent = app.ready ? `${ranName} was sent to the badge.` : '';
    return;
  }
  if (!status.path?.endsWith(`/${ranName}`)) {
    line.textContent = `The badge is showing something else now than ${ranName}.`;
    return;
  }
  if (status.error) {
    line.classList.add('error');
    const bad = errorLine();
    line.append(`${status.error} `);
    if (bad) {
      const jump = el('button', { type: 'button', className: 'link', textContent: `Go to line ${bad}` });
      jump.addEventListener('click', () => goToLine(bad));
      line.append(jump);
    }
    return;
  }
  line.classList.add('success');
  line.textContent = status.running ? `${ranName} is running on the badge.` : `${ranName} finished.`;
}

function goToLine(number) {
  const value = text();
  let pos = 0;
  for (let i = 1; i < number && pos !== -1; i++) pos = value.indexOf('\n', pos) + 1 || -1;
  if (pos < 0) return;
  const end = value.indexOf('\n', pos);
  area().focus();
  area().setSelectionRange(pos, end < 0 ? value.length : end);
  const lineHeight = parseFloat(getComputedStyle(area()).lineHeight);
  area().scrollTop = Math.max(0, (number - 3) * lineHeight);
}

function update() {
  const size = new TextEncoder().encode(text()).length;
  const sizeLabel = $('#code-size');
  const { label, maxSize } = FORMATS[language];
  sizeLabel.textContent = `${formatBytes(size)} of ${formatBytes(maxSize)}`;
  sizeLabel.classList.toggle('over', size > maxSize);
  area().setAttribute('aria-label', `${label} script`);
  $('#code-language').textContent = label;
  $('#code-reference').href = LANGUAGES[language].reference;
  $('#code-download').textContent = `Download .${language}`;

  const supported = filesOn(language) !== null;
  const blocked = uploading || !canUpload() || !supported;
  $('#code-run').disabled = blocked;
  $('#code-upload').disabled = blocked;
  const why = !app.ready ? 'Connect a badge first' : !supported ? whyUnsupported(language) : '';
  $('#code-run').title = why;
  $('#code-upload').title = why;
  $('#code-filename').textContent = `Saved as /${language}/${fileName()} on the badge`;
  showStatus();
}

export function setupCode() {
  const input = area();
  input.value = load();
  $('#code-name').value = name;

  input.addEventListener('input', () => {
    render();
    save();
  });
  input.addEventListener('scroll', drawLines);
  new ResizeObserver(drawLines).observe(input);
  input.addEventListener('keydown', onKeyDown);

  $('#code-name').addEventListener('input', ({ target }) => {
    name = target.value;
    save();
    update();
  });

  const menu = $('#code-open');
  menu.addEventListener('change', () => {
    const choice = menu.value;
    menu.value = '';
    openChoice(choice).catch((error) => notify(error.message, 'error'));
  });
  $('#code-file').addEventListener('change', async ({ target }) => {
    const [file] = target.files;
    target.value = '';
    if (!file) return;
    const key = FORMATS.py.extension.test(file.name) ? 'py' : 'lua';
    const { label, maxSize } = FORMATS[key];
    if (file.size > maxSize) {
      notify(`${file.name} is larger than the badge's ${formatBytes(maxSize)} limit for ${label} scripts.`, 'error');
      return;
    }
    if (!(await replaceText(await file.text(), file.name, key))) return;
    savedText = '';
    save();
  });

  $('#code-run').addEventListener('click', () => uploadScript(true));
  $('#code-upload').addEventListener('click', () => uploadScript(false));
  $('#code-download').addEventListener('click', download);

  app.addEventListener('change', () => {
    fillOpenMenu();
    update();
  });
  app.smp.addEventListener('disconnect', () => {
    status = null;
    render();
  });
  fillOpenMenu();
  render();

  return () => {
    fillOpenMenu();
    render();
    pollStatus();
  };
}
