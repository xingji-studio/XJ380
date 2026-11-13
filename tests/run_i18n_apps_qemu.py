#!/usr/bin/env python3
"""Open representative production apps with an untranslated locale in an owned VM."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

from run_app_text_audit import ROOT, run, compile_object, snapshot_link, ninja_command, stage
from run_i18n_gui_qemu import GuiGuest

APPS = [
    ("calc", "/apps/builtin/calc/calc.elf"),
    ("calendar", "/apps/system/calendar/calendar.elf"),
    ("alarmclock", "/apps/builtin/alarmclock/alarmclock.elf"),
    ("taskmgr", "/apps/system/taskmgr/taskmgr.elf"),
    ("texter", "/apps/builtin/texter/texter.elf"),
    ("shell", "/apps/system/shell/shell.elf"),
    ("xarchive", "/apps/system/xarchive/xarchive.elf"),
    ("gallery", "/apps/builtin/gallery/gallery.elf"),
    ("picturer", "/apps/builtin/picturer/picturer.elf"),
    ("xphoton", "/apps/builtin/xphoton/xphoton.elf"),
    ("browser", "/apps/builtin/browser/browser.elf"),
    ("permission-demo", "/apps/permission-demo/permission-demo.elf"),
    ("helloworld", "/apps/builtin/helloworld/helloworld.elf"),
    ("layout", "/apps/builtin/layout/layout.elf"),
    ("duckchat", "/apps/builtin/duckchat/duckchat.elf"),
    ("installer", "/apps/installer/installer.elf"),
]


class AppsGuest(GuiGuest):
    def serial(self):
        # UART records may be dropped during normal startup. The controlled
        # probe fsyncs an append-only result in its own application directory;
        # the host only reads it and accepts complete newline-delimited records.
        result = subprocess.run(["mtype", "-i", self.image_spec,
                                 "::/apps/system/login/i18n-progress.log"], capture_output=True, text=True)
        progress = result.stdout if result.returncode == 0 else ""
        if progress and progress != getattr(self, "last_progress", ""):
            (self.evidence / "progress.log").write_text(progress)
            self.last_progress = progress
        return super().serial() + "\n" + progress


def build_probe(work, applications):
    items = ",\n".join('{"' + name + '", "' + path + '"}' for name, path in applications)
    source = work / "apps.cpp"
    source.write_text(r'''#include <x3api.h>
#include <xi18n.h>
#include <fcntl.h>
#include <unistd.h>
struct Application { const char *name, *path; };
static const Application applications[] = {
''' + items + r'''
};
static void publish(const char *message)
{
    xapi_OutputSerial((char *)message);
    int fd = open("/apps/system/login/i18n-progress.log", O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd < 0) return;
    size_t bytes = strlen(message), position = 0;
    while (position < bytes)
    {
        ssize_t count = write(fd, message + position, bytes - position);
        if (count <= 0) break;
        position += (size_t)count;
    }
    fsync(fd);
    close(fd);
}
static UINT64 windows(UINT64 pid)
{
    static XapiTaskInfo tasks[256];
    memset(tasks, 0, sizeof(tasks));
    UINT64 count = xapi_GetTaskList(tasks, 256), result = 0;
    if (count > 256) return 0;
    for (UINT64 i = 0; i < count; ++i)
        if (tasks[i].pid == pid) result += tasks[i].window_count;
    return result;
}
int main(int, char **, char **)
{
    INT64 auth = (INT64)xapi_UserLogin((char *)"audituser", (char *)"FontAudit123");
    if (auth || xapi_GetLanguage() != 5) { xapi_OutputSerial((char *)"I18N_APPS FAIL authentication/language\n"); return 1; }
    // Authentication publishes readiness before the graphics worker finishes
    // creating the desktop. Wait for that fixture boundary before app input,
    // as the ordinary GUI user does; do not race the login replacement itself.
    bool desktop = false, dock = false;
    for (unsigned attempt = 0; attempt < 300 && !(desktop && dock); ++attempt)
    {
        XapiTaskInfo tasks[128];
        memset(tasks, 0, sizeof(tasks));
        UINT64 count = xapi_GetTaskList(tasks, 128);
        if (count <= 128)
            for (UINT64 i = 0; i < count; ++i)
            {
                if (!strcmp(tasks[i].process_name, "desktop") && tasks[i].window_count) desktop = true;
                if (!strcmp(tasks[i].process_name, "dock") && tasks[i].window_count) dock = true;
            }
        xapi_Sleep(100);
    }
    if (!(desktop && dock)) { xapi_OutputSerial((char *)"I18N_APPS FAIL desktop readiness\n"); return 1; }
    for (const Application &app : applications)
    {
        char *args[] = {(char *)app.path, NULL};
        INT64 pid = (INT64)xapi_RunArgs((char *)app.path, args);
        UINT64 count = 0;
        for (unsigned attempt = 0; pid > 0 && attempt < 80 && !count; ++attempt)
        {
            xapi_Sleep(100);
            count = windows(pid);
        }
        char message[192];
        snprintf(message, sizeof(message), "I18N_APP {\"name\":\"%s\",\"pid\":%lld,\"windows\":%llu,\"language\":%d}\n",
                 app.name, (long long)pid, (unsigned long long)count, xapi_GetLanguage());
        publish(message);
        xapi_Sleep(10000);
        if (pid > 0) xapi_KillProcess(pid);
        xapi_Sleep(1000);
    }
    publish("I18N_APPS DONE\n");
    while (true) xapi_Sleep(1000);
}
''')
    compile_object(source, work / "apps.o")
    command = snapshot_link(ninja_command("out/login.elf"), work)
    for index, argument in enumerate(command):
        if argument.endswith("/out/login/login.o"):
            command[index] = str(work / "apps.o")
    command[command.index("-o") + 1] = str(work / "apps.elf")
    run(*command)
    return work / "apps.elf"


def records(text):
    complete = []
    for line in text.split("\n")[:-1]:
        if "I18N_APP " not in line:
            continue
        try:
            complete.append(json.loads(line.split("I18N_APP ", 1)[1]))
        except json.JSONDecodeError:
            # Never accept a truncated UART record as a successful handshake;
            # the independently flushed application result supplies the record.
            continue
    return complete


def main():
    os.environ["PATH"] = str(ROOT) + os.pathsep + os.environ.get("PATH", "")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, required=True)
    parser.add_argument("--artifact-dir", type=Path, required=True)
    parser.add_argument("--apps", nargs="+", choices=[name for name, _ in APPS])
    parser.add_argument("--reposition", action="store_true", help="move ordinary windows into the visible work area")
    args = parser.parse_args()
    applications = [(name, path) for name, path in APPS if not args.apps or name in args.apps]
    evidence = args.artifact_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="xj380-i18n-apps-") as directory:
        work = Path(directory)
        image = work / "system.img"
        run("cp", "--reflink=auto", "--sparse=always", args.image, image)
        stage(image, work, ROOT / "out/ctrlmenu.elf", "ctrlmenu", "fr", ROOT / "out/kernel.krl",
              ROOT / "out/graphics.sys", "original", "/users/audituser/desktop/I18n audit")
        # The ordinary disk excludes the installer. Add its unchanged binary
        # only to this fixture; no installer submit or disk-write action is sent.
        subprocess.run(["mmd", "-i", str(image) + "@@1048576", "::/apps/installer"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        run("mcopy", "-o", "-i", str(image) + "@@1048576", ROOT / "out/installer.elf",
            "::/apps/installer/installer.elf")
        run("mcopy", "-o", "-i", str(image) + "@@1048576", build_probe(work, applications), "::/apps/system/login/login.elf")
        guest = AppsGuest(image, work, evidence)
        guest.image_spec = str(image) + "@@1048576"
        report = []
        try:
            for index, (name, _) in enumerate(applications):
                text = guest.wait(lambda text: any(row["name"] == name for row in records(text)), timeout=150)
                row = next(row for row in records(text) if row["name"] == name)
                assert row["pid"] > 0 and row["windows"] > 0 and row["language"] == 5, row
                time.sleep(2)
                for _ in range(3):
                    if not guest.permission():
                        break
                if args.reposition and name != "installer":
                    # The production window manager cascades normal windows
                    # at 32px increments. Use ordinary title-bar dragging so
                    # large windows can be inspected without changing placement.
                    offset = 32 * (index % 12 + 1)
                    guest.move(offset + 100, offset + 12)
                    guest.hmp("mouse_button 1")
                    time.sleep(.15)
                    dx, dy = 16 - offset, 28 - offset
                    while dx or dy:
                        x, y = max(-100, min(100, dx)), max(-100, min(100, dy))
                        guest.hmp(f"mouse_move {x} {y}")
                        dx -= x
                        dy -= y
                        time.sleep(.1)
                    guest.hmp("mouse_button 0")
                    time.sleep(.3)
                guest.screenshot(name)
                report.append(row)
            guest.wait(lambda text: "I18N_APPS DONE" in text, timeout=40)
            assert "Page fault virtual address (cr2)" not in guest.serial()
        except Exception:
            guest.screenshot("failure")
            raise
        finally:
            guest.close()
        (evidence / "verification.json").write_text(json.dumps({"status": "PASS", "locale": "fr",
            "translation_fallback": True, "applications": report}, indent=2))
        print("PASS:", len(report), "production apps opened with locale fr and existing-copy fallback", flush=True)


if __name__ == "__main__":
    main()
