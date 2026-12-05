const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const { test } = require('node:test');
const { findArduinoGdb } = require('../toolchain');

const gdbName = process.platform === 'win32' ? 'avr-gdb.exe' : 'avr-gdb';

async function makeDebugger(dir) {
    await fs.mkdir(dir, { recursive: true });
    const filename = path.join(dir, gdbName);
    await fs.writeFile(filename, '', { mode: 0o755 });
    return filename;
}

test('uses the newest Arduino AVR package that contains GDB', async () => {
    const root = await fs.mkdtemp(path.join(os.tmpdir(), 'ardens-arduino-'));
    try {
        const packages = path.join(root, 'packages', 'arduino', 'tools', 'avr-gcc');
        await makeDebugger(path.join(packages, '7.3.0', 'bin'));
        const current = await makeDebugger(path.join(packages, '14.2.0', 'bin'));
        await fs.mkdir(path.join(packages, '15.1.0', 'bin'), { recursive: true });
        assert.equal(await findArduinoGdb(root, root), current);
    } finally {
        await fs.rm(root, { recursive: true, force: true });
    }
});

test('finds GDB shipped in an Arduino IDE installation', async () => {
    const root = await fs.mkdtemp(path.join(os.tmpdir(), 'ardens-arduino-'));
    try {
        const ide = path.join(root, 'Arduino IDE');
        const gdb = await makeDebugger(path.join(ide, 'hardware', 'tools', 'avr', 'bin'));
        assert.equal(await findArduinoGdb('Arduino IDE', root), gdb);
    } finally {
        await fs.rm(root, { recursive: true, force: true });
    }
});
