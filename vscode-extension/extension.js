const vscode = require('vscode');
const { spawn } = require('node:child_process');
const { randomUUID } = require('node:crypto');
const { constants } = require('node:fs');
const path = require('node:path');
const { createInterface } = require('node:readline');
const { findArduinoGdb, isFile, resolveExecutable } = require('./toolchain');

const COMMAND = 'ardens.debugFirmware';
const READY = /^ARDENS_GDB_READY ([1-9][0-9]{0,4})$/;
const runs = new Map();

async function chooseFirmware(context, folder, config, resource) {
    if (resource?.scheme === 'file' && path.extname(resource.fsPath).toLowerCase() === '.elf') {
        return resource.fsPath;
    }
    const configured = config.get('firmware').trim();
    if (configured) return path.resolve(folder?.uri.fsPath || process.cwd(), configured);

    const rememberKey = `firmware:${folder?.uri.toString() || ''}`;
    const previous = context.workspaceState.get(rememberKey);
    if (previous && await isFile(previous)) return previous;

    if (folder) {
        const files = await vscode.workspace.findFiles(new vscode.RelativePattern(folder, '**/*.elf'),
            '{**/.git/**,**/node_modules/**,**/deps/**}');
        files.sort((a, b) => a.fsPath.localeCompare(b.fsPath));
        if (files.length === 1) return files[0].fsPath;
        if (files.length > 1) {
            const choices = files.map(uri => ({
                label: path.basename(uri.fsPath),
                description: vscode.workspace.asRelativePath(uri),
                uri
            }));
            const selected = await vscode.window.showQuickPick(choices, {
                placeHolder: 'Select the AVR ELF to debug', matchOnDescription: true
            });
            return selected?.uri.fsPath;
        }
    }
    const selected = await vscode.window.showOpenDialog({
        defaultUri: folder?.uri, openLabel: 'Debug Firmware', filters: { 'AVR ELF': ['elf'] }
    });
    return selected?.[0]?.fsPath;
}

async function fxArguments(config, cwd, elf) {
    const data = config.get('fxData');
    const save = config.get('fxSave').trim();
    let dataPath = typeof data === 'string' && data.trim() ? path.resolve(cwd, data.trim()) : undefined;
    if (data === true) {
        for (const directory of new Set([path.dirname(elf), cwd])) {
            for (const candidate of [path.join(directory, 'fxdata.bin'), path.join(directory, 'fxdata', 'fxdata.bin')]) {
                if (await isFile(candidate)) {
                    dataPath = candidate;
                    break;
                }
            }
            if (dataPath) break;
        }
    }
    const args = [];
    for (const [key, setting, filename] of [
        ['file', 'ardens.fxData', dataPath], ['save', 'ardens.fxSave', save && path.resolve(cwd, save)]
    ]) {
        if (!filename) continue;
        if (path.extname(filename).toLowerCase() !== '.bin' || !await isFile(filename)) {
            throw new Error(`${setting} must point to an existing FX .bin file: ${filename}`);
        }
        args.push(`${key}=${filename}`);
    }
    return args;
}

async function findArdens(context, configured, cwd) {
    if (configured) return resolveExecutable(configured, cwd);

    const nativeName = process.platform === 'win32' ? 'Ardens.exe' : 'Ardens';
    const packaged = {
        darwin: 'Ardens.app/Contents/MacOS/Ardens',
        linux: 'Ardens.AppImage'
    }[process.platform];
    for (const file of [packaged, nativeName]) {
        if (!file) continue;
        const candidate = context.asAbsolutePath(path.join('bin', file));
        if (await isFile(candidate, constants.X_OK)) return candidate;
    }
    return resolveExecutable(nativeName, cwd);
}

function waitForServer(child, output) {
    const stdout = createInterface({ input: child.stdout, crlfDelay: Infinity });
    const stderr = createInterface({ input: child.stderr, crlfDelay: Infinity });
    let lastError = '';
    stderr.on('line', line => {
        if (line.trim()) lastError = line.trim();
        output.appendLine(line);
    });
    return new Promise((resolve, reject) => {
        const timeout = setTimeout(() => reject(new Error(
            'Ardens did not report a GDB port. Use a desktop debugger build with --gdb-port support.')), 15000);
        child.once('error', error => { clearTimeout(timeout); reject(error); });
        child.once('close', (code, signal) => {
            clearTimeout(timeout);
            reject(new Error(lastError || `Ardens exited before starting GDB (${signal || code}).`));
        });
        stdout.on('line', line => {
            output.appendLine(line);
            const port = Number(READY.exec(line)?.[1]);
            if (port > 0 && port <= 65535) {
                clearTimeout(timeout);
                resolve(port);
            }
        });
    });
}

function stopAfterDisconnect(child) {
    // Ardens closes normally when GDB disconnects. Also clean up a launch
    // where the adapter never connected or did not close its connection.
    const timeout = setTimeout(() => child.kill(), 2000);
    child.once('close', () => clearTimeout(timeout));
}

function activate(context) {
    const output = vscode.window.createOutputChannel('Ardens');
    const status = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left);
    status.text = '$(debug-start) Debug in Ardens';
    status.tooltip = 'Launch firmware in Ardens and start AVR debugging';
    status.command = COMMAND;
    if (vscode.workspace.workspaceFolders?.length) status.show();

    let starting = false;
    context.subscriptions.push(output, status,
        vscode.debug.onDidStartDebugSession(session => {
            const run = runs.get(session.configuration.__ardensRun);
            if (run) run.session = session;
        }),
        vscode.debug.onDidTerminateDebugSession(session => {
            const id = session.configuration.__ardensRun;
            const run = runs.get(id);
            if (run) {
                runs.delete(id);
                stopAfterDisconnect(run.child);
            }
        }),
        vscode.commands.registerCommand(COMMAND, async resource => {
            if (starting) return false;
            starting = true;
            let child;
            let id;
            try {
                const origin = resource instanceof vscode.Uri ? resource : vscode.window.activeTextEditor?.document.uri;
                let folder = origin && vscode.workspace.getWorkspaceFolder(origin) || vscode.workspace.workspaceFolders?.[0];
                let config = vscode.workspace.getConfiguration('ardens', folder?.uri);
                const elf = await chooseFirmware(context, folder, config, origin);
                if (!elf) return false;
                if (!await isFile(elf)) throw new Error(`AVR ELF file not found: ${elf}`);
                folder = vscode.workspace.getWorkspaceFolder(vscode.Uri.file(elf)) || folder;
                config = vscode.workspace.getConfiguration('ardens', folder?.uri);
                const cwd = folder?.uri.fsPath || path.dirname(elf);

                const ardens = await findArdens(context, config.get('executable').trim(), cwd);
                if (!ardens) throw new Error('Ardens executable not found. Set ardens.executable to the desktop debugger.');
                const configuredGdb = config.get('avrGdbPath').trim();
                const arduino = config.get('arduinoPath').trim() ||
                    vscode.workspace.getConfiguration('arduino', folder?.uri).get('path', '').trim();
                const gdb = configuredGdb ? await resolveExecutable(configuredGdb, cwd)
                    : await findArduinoGdb(arduino, cwd) || await resolveExecutable('avr-gdb', cwd);
                if (!gdb) throw new Error('AVR GDB executable not found. Set ardens.avrGdbPath or install an Arduino AVR toolchain that includes avr-gdb.');
                const fx = await fxArguments(config, cwd, elf);

                id = randomUUID();
                output.appendLine(`Opening ${elf}`);
                output.appendLine(`Using AVR GDB at ${gdb}`);
                for (const argument of fx) output.appendLine(`Loading FX ${argument}`);
                const env = process.platform === 'linux' && path.extname(ardens) === '.AppImage'
                    ? { ...process.env, APPIMAGE_EXTRACT_AND_RUN: '1' } : process.env;
                child = spawn(ardens, ['--gdb-port=0', '--gdb-exit-on-disconnect=true', `file=${elf}`, ...fx], {
                    cwd, env, windowsHide: true, stdio: ['ignore', 'pipe', 'pipe']
                });
                const run = { child, session: undefined };
                runs.set(id, run);
                child.once('close', () => {
                    if (runs.delete(id) && run.session) void vscode.debug.stopDebugging(run.session);
                });
                const port = await waitForServer(child, output);
                if (child.exitCode !== null || child.signalCode !== null) {
                    throw new Error('Ardens closed before AVR GDB could connect.');
                }
                const started = await vscode.debug.startDebugging(folder, {
                    name: `Ardens: ${path.basename(elf)}`,
                    type: 'cppdbg', request: 'launch', program: elf, cwd,
                    MIMode: 'gdb', miDebuggerPath: gdb, miDebuggerServerAddress: `127.0.0.1:${port}`,
                    stopAtConnect: true, launchCompleteCommand: 'None', __ardensRun: id
                });
                if (!started) throw new Error('VS Code could not start AVR GDB. See the Debug Console for details.');
                await context.workspaceState.update(`firmware:${folder?.uri.toString() || ''}`, elf)
                    .then(undefined, error => output.appendLine(`Could not remember the selected ELF: ${error.message}`));
                return true;
            } catch (error) {
                if (id) runs.delete(id);
                if (child) child.kill();
                output.appendLine(error.message);
                void vscode.window.showErrorMessage(`Ardens: ${error.message}`);
                return false;
            } finally {
                starting = false;
            }
        }));
}

function deactivate() {
    for (const { child } of runs.values()) child.kill();
    runs.clear();
}

module.exports = { activate, deactivate };
