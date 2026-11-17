'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {spawn} = require('node:child_process');
const {descriptors: fds, initializeChildStdio} = require('./resources.cjs');
const [output, token] = process.argv.slice(2);
const directory = path.join(output, 'neutrino-home');
const statusFile = path.join(directory, 'background.json');
const mode = process.env.XJ380_NEUTRINO_LAUNCH || 'serve';
const report = {status: 'RUNNING', token, runtime: process.version, execArgv: process.execArgv, mode};
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
function save(name, value) {
    const destination = path.join(output, name), temporary = destination + '.tmp-' + process.pid;
    fs.writeFileSync(temporary, JSON.stringify(value, null, 2) + '\n'); fs.renameSync(temporary, destination);
}
function exists(pid) { return fs.existsSync('/proc/' + pid + '/status'); }
async function waitFor(predicate, label) {
    const deadline = Date.now() + 300000;
    while (!predicate()) { assert(Date.now() < deadline, 'timeout: ' + label); await sleep(100); }
}
let child, service;
async function main() {
    assert.equal(process.version, 'v24.22.3'); assert.deepEqual(process.execArgv, []); assert(!process.env.NODE_OPTIONS);
    assert(!fs.existsSync(directory), 'Neutrino must start with a fresh isolated configuration');
    await initializeChildStdio();
    const baseline = fds(process.pid), shell = Number(process.env.XJ380_PROBE_SHELL_PID), shellFDs = shell ? fds(shell) : [];
    report.baselineFDs = baseline;
    let stdout = '', stderr = '', closed;
    assert(['serve', 'web'].includes(mode));
    const startedAt = Date.now();
    child = spawn('npm', ['run', 'neutrino:' + mode, '--', '--port', '18080', '--host', '0.0.0.0'], {
        env: {...process.env, NEUTRINO_HOME: directory, NEUTRINO_API_PORT: '0'}, stdio: ['ignore', 'pipe', 'pipe']});
    child.stdout.on('data', bytes => { stdout += bytes; fs.writeFileSync(path.join(output, 'neutrino-web.txt'), stdout); });
    child.stderr.on('data', bytes => { stderr += bytes; fs.writeFileSync(path.join(output, 'neutrino-web.stderr'), stderr); });
    child.once('close', (code, signal) => { closed = {code, signal}; });
    child.on('error', error => { throw error; });
    await waitFor(() => closed || (mode === 'web' ? stdout.includes('Serving saved conversations.') :
        fs.existsSync(statusFile)), 'Neutrino Web startup');
    assert(!closed, stdout + '\n' + stderr);
    report.startupMs = Date.now() - startedAt;
    service = JSON.parse(fs.readFileSync(statusFile, 'utf8'));
    assert.equal(service.port, 18080); assert.equal(service.host, '0.0.0.0'); assert.equal(service.auth_required, true);
    assert.equal(service.owner_pids.length, mode === 'web' ? 1 : 0);
    if (mode === 'serve') assert.equal(service.resident, true);
    report.npmPid = child.pid; report.servicePid = service.pid; report.ownerPid = service.owner_pids[0] || null;
    save('neutrino.json', report);
    // This credential belongs solely to this disposable VM. The host needs it
    // for the upstream service's authenticated ping and graceful stop endpoints.
    fs.writeFileSync(path.join(output, 'neutrino-ready'), 'NEUTRINO_READY ' + token + ' ' +
        JSON.stringify({pid: service.pid, serviceToken: service.token}) + '\n');
    await waitFor(() => !fs.existsSync(statusFile), 'host Web/API acceptance and service shutdown');
    await waitFor(() => !exists(service.pid), 'Neutrino service reaped');
    if (report.ownerPid) process.kill(report.ownerPid, 'SIGTERM');
    await waitFor(() => closed !== undefined, 'Neutrino owner exit');
    assert.deepEqual(closed, {code: 0, signal: null});
    await waitFor(() => (!report.ownerPid || !exists(report.ownerPid)) && !exists(child.pid), 'Neutrino owner/npm reaped');
    assert.deepEqual(fds(process.pid), baseline); if (shell) assert.deepEqual(fds(shell), shellFDs);
    report.finalFDs = fds(process.pid);
    report.status = 'PASS'; report.exit = closed; report.auth = true;
    report.config = JSON.parse(fs.readFileSync(path.join(directory, 'config.json'), 'utf8'));
    save('neutrino.json', report);
    fs.writeFileSync(path.join(output, 'neutrino-done'), 'NEUTRINO_DONE ' + token + '\n');
    console.log('NEUTRINO_WEB_PASS', token);
}
main().catch(error => {
    report.status = 'FAIL'; report.error = error.stack; save('neutrino.json', report); console.error(error);
    for (const pid of [service?.pid, report.ownerPid, child?.pid]) if (pid && exists(pid)) process.kill(pid, 'SIGTERM');
    process.exitCode = 1;
});
