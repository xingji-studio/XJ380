# TypeScript task service

This runnable Express service compiles strict TypeScript with the unchanged
TypeScript compiler. Its JSON task repository persists Unicode data by atomic
replacement and serializes concurrent writes. The compiled tests use Node's
standard test runner and a real loopback HTTP listener.

```
npm ci
npm run build
npm test
npm start
```

The service listens on port 18080. `PORT`, `DATA_DIR`, and `SERVICE_INSTANCE`
configure its listener, persisted data directory, and instance identifier.
`GET /tasks`, `POST /tasks`, `PATCH /tasks/:id`, and `DELETE /tasks/:id` manage
tasks. Status progresses from todo to doing to done. `/health` identifies the
running instance. No TypeScript execution shortcut or JIT-disabling option is
used: the service runs JavaScript emitted into `dist`.

The development dependencies also pin the original `@xingjisoft/neutrino`
distribution. `npm run neutrino -- --help` shows its CLI.
`npm run neutrino:serve -- --port 8765` runs the original Web service directly
in the foreground, with authentication and its management API. This uses
upstream's `background run` command. The original detached `neutrino:web`
launcher still fails the QEMU acceptance after the network-interface repair;
its fixed 12-second startup deadline alone does not establish the remaining
cause. Use the direct service command for the accepted Web mode. Neither
command changes the published package. `NEUTRINO_HOME` selects an isolated configuration directory.
Neutrino is tested as its published distribution, independently of this
service's TypeScript compilation. Its package does not publish the TypeScript
source or upstream test suite. Installed dependency notices are preserved.
