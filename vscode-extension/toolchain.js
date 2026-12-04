const { execFile } = require('node:child_process');
const fs = require('node:fs/promises');
const { constants } = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { promisify } = require('node:util');

const run = promisify(execFile);
const windows = process.platform === 'win32';
const gdbName = windows ? 'avr-gdb.exe' : 'avr-gdb';

async function isFile(filename, mode = constants.F_OK) {
    try {
        await fs.access(filename, mode);
        return (await fs.stat(filename)).isFile();
    } catch {
        return false;
    }
}

async function resolveExecutable(command, cwd) {
    const candidates = path.isAbsolute(command) || command.includes('/') || command.includes('\\')
        ? [path.resolve(cwd, command)]
        : (process.env.PATH || '').split(path.delimiter).filter(Boolean).map(dir =>
            path.resolve(cwd, dir.replace(/^"(.*)"$/, '$1'), command));
    for (const candidate of candidates) {
        const name = windows && !path.extname(candidate) ? candidate + '.exe' : candidate;
        if (await isFile(name, constants.X_OK)) return name;
    }
}

async function directories(root) {
    try {
        const entries = await fs.readdir(root, { withFileTypes: true });
        return entries.filter(entry => entry.isDirectory() || entry.isSymbolicLink()).map(entry => entry.name);
    } catch {
        return [];
    }
}

async function fromBoardPackages(root) {
    const packages = path.join(root, 'packages');
    const vendors = (await directories(packages)).sort();
    for (const vendor of ['arduino', ...vendors.filter(name => name !== 'arduino')]) {
        for (const tool of ['avr-gdb', 'avr-gcc']) {
            const toolPath = path.join(packages, vendor, 'tools', tool);
            const versions = (await directories(toolPath)).sort((a, b) => b.localeCompare(a, undefined, { numeric: true }));
            for (const version of versions) {
                const candidate = path.join(toolPath, version, 'bin', gdbName);
                if (await isFile(candidate, constants.X_OK)) return candidate;
            }
        }
    }
}

async function fromInstallation(root) {
    for (const base of [root, path.join(root, 'Contents', 'Java'), path.join(root, 'Contents', 'Resources')]) {
        const candidate = path.join(base, 'hardware', 'tools', 'avr', 'bin', gdbName);
        if (await isFile(candidate, constants.X_OK)) return candidate;
        const packaged = await fromBoardPackages(path.join(base, 'portable'));
        if (packaged) return packaged;
    }
    return fromBoardPackages(root);
}

function defaults(home) {
    if (windows) {
        const local = process.env.LOCALAPPDATA || path.join(home, 'AppData', 'Local');
        const programDirs = [process.env.ProgramFiles, process.env['ProgramFiles(x86)'], path.join(local, 'Programs')]
            .filter(Boolean);
        return {
            data: [path.join(local, 'Arduino15'), path.join(home, 'Documents', 'ArduinoData')],
            installations: programDirs.flatMap(dir => ['Arduino IDE', 'Arduino'].map(name => path.join(dir, name)))
        };
    }
    if (process.platform === 'darwin') {
        return {
            data: [path.join(home, 'Library', 'Arduino15')],
            installations: ['/Applications', path.join(home, 'Applications')]
                .flatMap(dir => ['Arduino IDE.app', 'Arduino.app'].map(name => path.join(dir, name)))
        };
    }
    return { data: [path.join(home, '.arduino15')], installations: ['/opt/arduino', '/usr/share/arduino'] };
}

async function cliDataDirectories(cli, home) {
    if (!cli) return [];
    const ideConfig = path.join(home, '.arduinoIDE', 'arduino-cli.yaml');
    const configs = await isFile(ideConfig) ? [[], ['--config-file', ideConfig]] : [[]];
    const directories = [];
    let jsonFlag = '--json';
    for (const args of configs) {
        try {
            const call = () => run(cli, ['config', 'dump', jsonFlag, ...args], { timeout: 2500, windowsHide: true });
            const { stdout } = await call().catch(error => {
                if (jsonFlag !== '--json' || !String(error.stderr).includes('unknown flag: --json')) throw error;
                jsonFlag = '--format=json';
                return call();
            });
            const data = JSON.parse(stdout);
            const directory = data.directories?.data || data.config?.directories?.data;
            if (typeof directory === 'string' && path.isAbsolute(directory)) directories.push(directory);
        } catch {
            // Older or partially installed Arduino tools can still have discoverable packages.
        }
    }
    return directories;
}

async function cliFromInstallation(root, cwd) {
    const base = root.endsWith('.app') ? path.join(root, 'Contents', 'Resources') : path.join(root, 'resources');
    return await resolveExecutable(path.join(root, 'arduino-cli'), cwd) ||
        await resolveExecutable(path.join(base, 'app', 'lib', 'backend', 'resources', 'arduino-cli'), cwd);
}

async function findArduinoGdb(arduinoPath, cwd) {
    let arduinoCli;
    if (arduinoPath) {
        const configured = path.resolve(cwd, arduinoPath);
        const executable = await isFile(configured, constants.X_OK);
        const root = executable ? path.dirname(configured) : configured;
        const gdb = await fromInstallation(root);
        if (gdb) return gdb;
        if (executable && /^arduino-cli(?:\.exe)?$/i.test(path.basename(configured))) arduinoCli = configured;
        else arduinoCli = await cliFromInstallation(root, cwd);
    }

    const home = os.homedir();
    const { data, installations } = defaults(home);
    arduinoCli ||= await resolveExecutable('arduino-cli', cwd);
    for (const root of installations) {
        if (arduinoCli) break;
        arduinoCli = await cliFromInstallation(root, cwd);
    }
    const dataRoots = new Set([process.env.ARDUINO_DIRECTORIES_DATA, ...await cliDataDirectories(arduinoCli, home), ...data]);
    for (const root of dataRoots) {
        if (!root) continue;
        const gdb = await fromBoardPackages(path.resolve(cwd, root));
        if (gdb) return gdb;
    }
    for (const root of installations) {
        const gdb = await fromInstallation(root);
        if (gdb) return gdb;
    }
}

module.exports = { findArduinoGdb, isFile, resolveExecutable };
