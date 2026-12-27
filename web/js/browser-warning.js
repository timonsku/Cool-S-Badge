// Not part of main.js, so that the warning shows even if that fails to load.
document.getElementById('browser-warning').hidden = Boolean(navigator.bluetooth);
