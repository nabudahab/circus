// The editor's backend: the app's Rust commands (src/main.rs). Opened in a
// plain browser for development, the page uses the mock in mock.js instead.

const tauri = globalThis.__TAURI__;

let mock = null;
async function backend() {
  if (tauri) return (cmd, args) => tauri.core.invoke(cmd, args);
  if (!mock) mock = await import('./mock.js');
  return mock.invoke;
}

export const inApp = Boolean(tauri);

export async function call(cmd, args = {}) {
  const invoke = await backend();
  return invoke(cmd, args);
}
