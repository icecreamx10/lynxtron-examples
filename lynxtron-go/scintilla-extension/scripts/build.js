#!/usr/bin/env node
import { spawn } from 'node:child_process';

const supportedPlatforms = new Set(['darwin', 'win32', 'linux']);
const forceBuild = process.env.LYNXTRON_FORCE_SCINTILLA_BUILD === '1';

if (!supportedPlatforms.has(process.platform) && !forceBuild) {
  console.log(`[lynxtron-scintilla-editor] Native build skipped on ${process.platform}; supported platforms: ${[...supportedPlatforms].join(', ')}.`);
  process.exit(0);
}

const command = process.platform === 'win32' ? 'cmake-js.cmd' : 'cmake-js';
const args = ['compile'];
if (process.platform === 'linux') {
  const root = process.env.GTK4_SCINTILLA_ROOT;
  if (!root) {
    if (forceBuild) {
      console.error('[lynxtron-scintilla-editor] Linux requires GTK4_SCINTILLA_ROOT and a GTK4 SDK. See README.');
      process.exit(1);
    }
    console.log('[lynxtron-scintilla-editor] Native build skipped on linux because GTK4_SCINTILLA_ROOT is not set.');
    process.exit(0);
  }
  args.push(`--CDGTK4_SCINTILLA_ROOT=${root}`);
}
const child = spawn(command, args, {
  stdio: 'inherit',
  shell: process.platform === 'win32',
  windowsHide: false,
});

child.on('error', (error) => {
  console.error('[lynxtron-scintilla-editor] Failed to start cmake-js:', error);
  process.exit(1);
});

child.on('close', (code, signal) => {
  if (code === 0) {
    process.exit(0);
    return;
  }
  if (signal) {
    console.error(`[lynxtron-scintilla-editor] cmake-js exited with signal ${signal}`);
  }
  process.exit(code ?? 1);
});
