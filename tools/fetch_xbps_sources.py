#!/usr/bin/env python3

import argparse
import csv
import json
import os
import plistlib
import re
import shlex
import shutil
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path


PROJECT_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_XBPS_ROOT = PROJECT_ROOT / "Bf" / "xbps-root"
VOID_PACKAGES_URL = "https://gh-proxy.com/https://github.com/void-linux/void-packages.git"
DEFAULT_XBPS_MIRROR = "https://mirrors.tuna.tsinghua.edu.cn/voidlinux/current"
DEFAULT_DISTFILES_MIRROR = "https://sources.voidlinux.org"
INSECURE_FETCH_PREFIX = "env SSL_NO_VERIFY_PEER=1 SSL_NO_VERIFY_HOSTNAME=1 "
SAFE_NAME = re.compile(r"^[A-Za-z0-9+_.-]+$")
SAFE_REVISION = re.compile(r"^[0-9a-fA-F]{7,64}$")


class SourceError(RuntimeError):
    pass


def ensure_unprivileged(effective_uid=None):
    if effective_uid is None:
        effective_uid = os.geteuid()
    if effective_uid == 0:
        raise SourceError("tools/fetch_xbps_sources.py must not be run as root")


def parse_arguments():
    parser = argparse.ArgumentParser(
        description="Fetch exact source archives and extracted trees for packages installed in an XBPS root."
    )
    parser.add_argument("destination", type=Path, help="directory in which all source material will be retained")
    parser.add_argument(
        "--root",
        type=Path,
        default=DEFAULT_XBPS_ROOT,
        help="installed XBPS root (default: %(default)s)",
    )
    parser.add_argument(
        "--package",
        action="append",
        default=[],
        help="only fetch this installed package or source package; may be repeated",
    )
    parser.add_argument("--archives-only", action="store_true", help="download original distfiles without extracting them")
    parser.add_argument("--list-only", action="store_true", help="write the manifest without cloning or downloading")
    parser.add_argument("--no-update", action="store_true", help="reuse an existing void-packages checkout without fetching")
    parser.add_argument("--no-bootstrap", action="store_true", help="skip xbps-src binary-bootstrap")
    parser.add_argument("--fail-fast", action="store_true", help="stop after the first source package failure")
    parser.add_argument("--limit", type=int, help="process at most this many source groups (for testing)")
    parser.add_argument(
        "--xbps-mirror",
        default=DEFAULT_XBPS_MIRROR,
        help="XBPS binary package mirror used by xbps-src (default: %(default)s)",
    )
    parser.add_argument("--fetch-attempts", type=int, default=3, help="attempt each upstream distfile fetch this many times")
    return parser.parse_args()


def find_package_database(root):
    databases = sorted((root / "var" / "db" / "xbps").glob("pkgdb-*.plist"))
    if not databases:
        raise SourceError("no XBPS package database found under %s" % root)
    if len(databases) != 1:
        raise SourceError("expected one XBPS package database, found %d" % len(databases))
    return databases[0]


def load_installed_packages(root):
    database_path = find_package_database(root)
    with database_path.open("rb") as stream:
        database = plistlib.load(stream)

    packages = []
    for database_key, metadata in database.items():
        if not isinstance(metadata, dict) or metadata.get("state") != "installed":
            continue

        package_name = metadata.get("pkgname", "").strip()
        package_version = metadata.get("pkgver", "").strip()
        package_license = metadata.get("license", "").strip()
        source_revision = metadata.get("source-revisions", "").strip()
        if not package_name or not package_version:
            raise SourceError("package %s has incomplete identity metadata" % database_key)
        if not package_license:
            raise SourceError("package %s has no license metadata" % package_name)
        if not source_revision:
            raise SourceError("package %s has no source-revisions metadata" % package_name)
        if len(source_revision.split()) != 1 or ":" not in source_revision:
            raise SourceError("unsupported source-revisions value for %s: %s" % (package_name, source_revision))

        source_name, revision = source_revision.rsplit(":", 1)
        if not SAFE_NAME.fullmatch(source_name) or not SAFE_REVISION.fullmatch(revision):
            raise SourceError("unsafe source revision for %s: %s" % (package_name, source_revision))

        packages.append(
            {
                "package": package_name,
                "version": package_version,
                "license": package_license,
                "homepage": metadata.get("homepage", "").strip(),
                "source": source_name,
                "revision": revision.lower(),
            }
        )

    if not packages:
        raise SourceError("the XBPS database contains no installed packages")
    return sorted(packages, key=lambda item: item["package"].casefold())


def select_packages(packages, requested):
    if not requested:
        return packages
    requested_names = set(requested)
    selected = [
        package for package in packages if package["package"] in requested_names or package["source"] in requested_names
    ]
    matched = {name for name in requested_names if any(name in (item["package"], item["source"]) for item in selected)}
    missing = sorted(requested_names - matched)
    if missing:
        raise SourceError("requested package names are not installed: %s" % ", ".join(missing))
    return selected


def group_packages(packages):
    groups = defaultdict(list)
    for package in packages:
        groups[(package["source"], package["revision"])].append(package)
    return [(key, groups[key]) for key in sorted(groups, key=lambda item: (item[0].casefold(), item[1]))]


def run_command(command, cwd=None, log_path=None, environment=None):
    if log_path is None:
        result = subprocess.run(command, cwd=cwd, env=environment, check=False)
    else:
        log_path.parent.mkdir(parents=True, exist_ok=True)
        with log_path.open("a", encoding="utf-8") as log:
            log.write("\n$ %s\n" % " ".join(command))
            log.flush()
            result = subprocess.run(command, cwd=cwd, env=environment, stdout=log, stderr=subprocess.STDOUT, check=False)
    if result.returncode != 0:
        raise SourceError("command failed (%d): %s" % (result.returncode, " ".join(command)))


def run_command_with_retries(command, attempts, cwd=None, log_path=None, environment=None):
    for attempt in range(1, attempts + 1):
        try:
            run_command(command, cwd=cwd, log_path=log_path, environment=environment)
            return
        except SourceError:
            if attempt == attempts:
                raise
            if log_path is not None:
                with log_path.open("a", encoding="utf-8") as log:
                    log.write("Retrying upstream fetch (%d/%d).\n" % (attempt + 1, attempts))
            time.sleep(min(2**attempt, 10))


def git_repository_command(repository):
    if (repository / ".git").exists():
        return ["git", "-C", str(repository)]
    if (repository / "HEAD").is_file() and (repository / "objects").is_dir():
        return ["git", "--git-dir", str(repository)]
    raise SourceError("refusing to use invalid Git repository: %s" % repository)


def git_repository_has_head(repository):
    result = subprocess.run(
        ["git", "-C", str(repository), "rev-parse", "--verify", "HEAD^{commit}"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    return result.returncode == 0


def prepare_void_packages(destination, no_update, log_path):
    repository = destination / "void-packages.git"

    if not repository.exists():
        run_command(["git", "clone", VOID_PACKAGES_URL, str(repository)], log_path=log_path)

    if not (repository / ".git").is_dir() or not git_repository_has_head(repository):
        raise SourceError(
            "incomplete or invalid normal Git repository: %s; move it aside and rerun" % repository
        )

    repository_command = git_repository_command(repository)
    if not no_update:
        run_command(repository_command + ["fetch", "--prune", "origin"], log_path=log_path)
    return repository, repository


def prepare_host_directory(destination, worktree):
    host_directory = destination / "xbps-hostdir"
    worktree_link = worktree / "hostdir"
    host_directory.mkdir(parents=True, exist_ok=True)
    expected_target = os.path.relpath(host_directory, worktree)
    if worktree_link.is_symlink():
        if os.readlink(worktree_link) != expected_target:
            raise SourceError("worktree hostdir points outside the source destination: %s" % worktree_link)
    elif worktree_link.exists():
        raise SourceError("refusing to replace an existing worktree hostdir: %s" % worktree_link)
    else:
        worktree_link.symlink_to(expected_target, target_is_directory=True)
    return host_directory


def select_master_directory(worktree, legacy_worktree=None):
    roots = []
    if legacy_worktree is not None:
        roots.append(legacy_worktree)
    roots.append(worktree)
    for root in roots:
        for name in ("masterdir", "masterdir-x86_64"):
            candidate = root / name
            if (candidate / ".xbps_chroot_init").is_file():
                return candidate
    return worktree / "masterdir"


def configure_xbps_source(worktree, mirror):
    config = (
        "XBPS_MIRROR=%s\n"
        "XBPS_DISTFILES_MIRROR=%s\n"
        "XBPS_ALLOW_RESTRICTED=yes\n"
        "PATH=/usr/libexec/chroot-git:$PATH\n"
        "export SSL_NO_VERIFY_PEER=1\n"
        "export SSL_NO_VERIFY_HOSTNAME=1\n"
    ) % (shlex.quote(mirror.rstrip("/")), shlex.quote(DEFAULT_DISTFILES_MIRROR))
    for config_name in ("conf.xj380", "conf"):
        (worktree / "etc" / config_name).write_text(config, encoding="utf-8")


def xbps_source_features(worktree):
    script = (worktree / "xbps-src").read_text(encoding="utf-8")
    match = re.search(r"(?m)^\s*(?:readonly\s+)?XBPS_OPTSTRING=\"([^\"]*)\"", script)
    optstring = match.group(1) if match else ""

    def has_option(option):
        return option in optstring.replace(":", "")

    return {
        "named_config": has_option("c"),
        "skip_sync": has_option("n"),
    }


def ensure_masterdir_compatibility(master_directory):
    """Provide names expected by older xbps-src templates in a newer bootstrap root."""
    bin_directory = master_directory / "usr" / "bin"
    bsdtar = bin_directory / "bsdtar"
    bundled_git = master_directory / "usr" / "libexec" / "chroot-git" / "git"
    links = (
        (bin_directory / "tar", bsdtar, "bsdtar"),
        (bin_directory / "git", bundled_git, "../libexec/chroot-git/git"),
    )
    for link, fallback, target in links:
        if link.exists():
            continue
        if link.is_symlink():
            raise SourceError("masterdir contains a broken compatibility link: %s" % link)
        if not fallback.is_file():
            raise SourceError("masterdir is missing required bootstrap tool: %s" % fallback)
        link.symlink_to(target)


def configure_mirror_content_checksums(worktree):
    """Teach historical 00-distfiles hooks that @ checksums hash archive contents."""
    hook_path = worktree / "common" / "hooks" / "do-fetch" / "00-distfiles.sh"
    if not hook_path.is_file():
        raise SourceError("missing xbps distfiles hook: %s" % hook_path)
    script = hook_path.read_text(encoding="utf-8")
    start = script.find("try_mirrors() {")
    if start < 0:
        start = 0
    end = script.find("\n}\n", start)
    if end < 0:
        end = len(script)
    prefix, function, suffix = script[:start], script[start:end], script[end:]
    if "contents_cksum \"$distfile\"" in function:
        return
    pattern = re.compile(r"(?m)^(\s*)filesum=\$\(\$\{XBPS_DIGEST_CMD\} \"\$distfile\"\)\s*$")
    match = pattern.search(function)
    if not match:
        raise SourceError("unsupported try_mirrors checksum logic in %s" % hook_path)
    indent = match.group(1)
    replacement = (
        "%sif [[ ${cksum:0:1} = @ ]]; then\n"
        "%s\tcksum=${cksum:1}\n"
        "%s\tfilesum=$(contents_cksum \"$distfile\")\n"
        "%selse\n"
        "%s\tfilesum=$(${XBPS_DIGEST_CMD} \"$distfile\")\n"
        "%sfi"
    ) % (indent, indent, indent, indent, indent, indent)
    hook_path.write_text(prefix + pattern.sub(replacement, function, count=1) + suffix, encoding="utf-8")


def xbps_source_command(worktree, master_directory, target, source_name=None, ignore_dependencies=False):
    features = xbps_source_features(worktree)
    command = [str(worktree / "xbps-src")]
    if ignore_dependencies:
        command.append("-I")
        if features["skip_sync"]:
            command.append("-n")
    if features["named_config"]:
        command.extend(["-c", "xj380"])
    command.extend(["-m", str(master_directory), target])
    if source_name is not None:
        command.append(source_name)
    return command


def configure_checked_out_xbps_source(worktree):
    script_path = worktree / "xbps-src"
    script = script_path.read_text(encoding="utf-8")
    assignments = [
        ('readonly XBPS_FETCH_CMD="xbps-fetch"', 'readonly XBPS_FETCH_CMD="%sxbps-fetch"' % INSECURE_FETCH_PREFIX),
        (
            'readonly XBPS_FETCH_CMD="xbps-uhelper fetch"',
            'readonly XBPS_FETCH_CMD="%sxbps-uhelper fetch"' % INSECURE_FETCH_PREFIX,
        ),
        (
            'export XBPS_FETCH_CMD="xbps-uhelper fetch"',
            'export XBPS_FETCH_CMD="%sxbps-uhelper fetch"' % INSECURE_FETCH_PREFIX,
        ),
    ]
    for original, replacement in assignments:
        if replacement in script:
            return
        if original in script:
            script_path.write_text(script.replace(original, replacement, 1), encoding="utf-8")
            return
    raise SourceError("unsupported XBPS fetch command in %s" % script_path)


def bootstrap_xbps_src(worktree, master_directory, environment, log_path):
    marker = master_directory / ".xj380-source-bootstrap"
    if marker.exists():
        return
    run_command(
        xbps_source_command(worktree, master_directory, "binary-bootstrap"),
        cwd=worktree,
        log_path=log_path,
        environment=environment,
    )
    marker.parent.mkdir(parents=True, exist_ok=True)
    marker.write_text("created by tools/fetch_xbps_sources.py\n", encoding="utf-8")


def replace_tree(source, destination):
    if destination.exists() or destination.is_symlink():
        if destination.is_dir() and not destination.is_symlink():
            shutil.rmtree(destination)
        else:
            destination.unlink()
    shutil.copytree(source, destination, symlinks=True)


def remove_path(path):
    if path.is_dir() and not path.is_symlink():
        shutil.rmtree(path)
    elif path.exists() or path.is_symlink():
        path.unlink()


def copy_extracted_sources(build_directory, source_output):
    partial_output = source_output.with_name(source_output.name + ".partial")
    previous_output = source_output.with_name(source_output.name + ".previous")
    remove_path(partial_output)
    remove_path(previous_output)
    build_directory_path = os.path.abspath(build_directory)

    def ignore_xbps_metadata(directory, names):
        if os.path.abspath(directory) != build_directory_path:
            return []
        return [name for name in names if name.startswith(".xbps-")]

    try:
        shutil.copytree(
            build_directory,
            partial_output,
            symlinks=True,
            ignore=ignore_xbps_metadata,
        )
        if source_output.exists() or source_output.is_symlink():
            source_output.rename(previous_output)
        try:
            partial_output.rename(source_output)
        except OSError:
            if previous_output.exists() or previous_output.is_symlink():
                previous_output.rename(source_output)
            raise
        remove_path(previous_output)
    except BaseException:
        remove_path(partial_output)
        raise


def copy_packaging(worktree, source_name, group_directory):
    packaging_source = worktree / "srcpkgs" / source_name
    if not packaging_source.is_dir():
        raise SourceError("source package template is missing: %s" % packaging_source)
    replace_tree(packaging_source, group_directory / "packaging")


def marker_is_complete(marker_path, archives_only):
    if not marker_path.is_file():
        return False
    try:
        marker = json.loads(marker_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    if archives_only:
        return True
    if not marker.get("extracted"):
        return False
    source_directory = marker_path.parent / "source"
    if not source_directory.is_dir():
        return False
    return not any(path.name.startswith(".xbps-") for path in source_directory.iterdir())


def fetch_source_group(
    worktree,
    master_directory,
    source_name,
    revision,
    group_directory,
    archives_only,
    fetch_attempts,
    environment,
    log_path,
):
    marker_path = group_directory / "COMPLETE.json"
    if marker_is_complete(marker_path, archives_only):
        return "complete"

    run_command(["git", "checkout", "--detach", "--force", revision], cwd=worktree, log_path=log_path)
    configure_checked_out_xbps_source(worktree)
    configure_mirror_content_checksums(worktree)
    group_directory.mkdir(parents=True, exist_ok=True)
    copy_packaging(worktree, source_name, group_directory)

    build_directory = master_directory / "builddir"
    if build_directory.exists():
        shutil.rmtree(build_directory)
    build_directory.mkdir(parents=True, exist_ok=True)

    run_command_with_retries(
        xbps_source_command(worktree, master_directory, "fetch", source_name, ignore_dependencies=True),
        fetch_attempts,
        cwd=worktree,
        log_path=log_path,
        environment=environment,
    )
    if not archives_only:
        run_command(
            xbps_source_command(worktree, master_directory, "extract", source_name, ignore_dependencies=True),
            cwd=worktree,
            log_path=log_path,
            environment=environment,
        )
        source_output = group_directory / "source"
        copy_extracted_sources(build_directory, source_output)

    marker_path.write_text(
        json.dumps(
            {"source": source_name, "void_packages_revision": revision, "extracted": not archives_only},
            indent=2,
            sort_keys=True,
        )
        + "\n",
        encoding="utf-8",
    )
    return "complete"


def write_manifest(destination, packages, statuses):
    manifest_path = destination / "packages.tsv"
    with manifest_path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.writer(stream, dialect="excel-tab", lineterminator="\n")
        writer.writerow(
            [
                "installed_package",
                "package_version",
                "license",
                "homepage",
                "source_package",
                "void_packages_revision",
                "status",
                "source_directory",
            ]
        )
        for package in packages:
            group_key = (package["source"], package["revision"])
            directory_name = "%s--%s" % group_key
            writer.writerow(
                [
                    package["package"],
                    package["version"],
                    package["license"],
                    package["homepage"],
                    package["source"],
                    package["revision"],
                    statuses.get(group_key, "pending"),
                    "packages/%s" % directory_name,
                ]
            )


def load_existing_statuses(destination, groups, archives_only):
    statuses = {}
    for group_key, grouped_packages in groups:
        directory_name = "%s--%s" % group_key
        marker_path = destination / "packages" / directory_name / "COMPLETE.json"
        if marker_is_complete(marker_path, archives_only):
            statuses[group_key] = "complete"
    return statuses


def write_readme(destination, package_count, source_count):
    readme = """# XBPS Corresponding Sources

This directory inventories {package_count} installed binary packages and {source_count} unique source revisions.

- `packages.tsv` maps every installed binary package to its source package and exact void-packages revision.
- `packages/<name>--<revision>/packaging` preserves that revision's XBPS template, patches, and package files.
- `packages/<name>--<revision>/source` contains the extracted upstream source (omitted with `--archives-only`).
- `xbps-hostdir/sources` retains the original downloaded source archives.
- `void-packages.git` retains the full packaging repository and referenced revisions.
- `.xj380-source-cache/worktree/masterdir*` retains reusable xbps-src build roots from older runs when present.
- `logs` contains the fetch/extract output for audit and troubleshooting.

Keep the original archives, packaging metadata, patches, and build scripts together with the extracted trees. This tool
collects source material but does not decide whether it is the legally required "Corresponding Source" for a particular
license or distribution method. Review generated/vendor components, toolchains, written offers, notices, and the exact
binaries actually shipped before release.

TLS certificate and hostname verification are disabled for XBPS source downloads. Downloaded archives are still checked
against the hashes recorded in the corresponding void-packages templates.
""".format(package_count=package_count, source_count=source_count)
    (destination / "README.md").write_text(readme, encoding="utf-8")


def main():
    ensure_unprivileged()
    arguments = parse_arguments()
    if arguments.limit is not None and arguments.limit < 1:
        raise SourceError("--limit must be greater than zero")
    if arguments.fetch_attempts < 1:
        raise SourceError("--fetch-attempts must be greater than zero")

    root = arguments.root.resolve()
    destination = arguments.destination.resolve()
    destination.mkdir(parents=True, exist_ok=True)

    all_packages = load_installed_packages(root)
    all_groups = group_packages(all_packages)
    selected_packages = select_packages(all_packages, arguments.package)
    groups = group_packages(selected_packages)
    if arguments.limit is not None:
        groups = groups[: arguments.limit]

    statuses = load_existing_statuses(destination, all_groups, arguments.archives_only)
    write_readme(destination, len(all_packages), len(all_groups))
    write_manifest(destination, all_packages, statuses)
    print("Selected %d installed packages in %d source groups." % (len(selected_packages), len(groups)))
    if arguments.list_only:
        print("Manifest written to %s" % (destination / "packages.tsv"))
        return 0

    if all(statuses.get(group_key) == "complete" for group_key, _grouped_packages in groups):
        print("All selected source groups already have valid COMPLETE.json markers; nothing to download.")
        return 0

    setup_log = destination / "logs" / "setup.log"
    repository, worktree = prepare_void_packages(destination, arguments.no_update, setup_log)
    prepare_host_directory(destination, worktree)
    configure_xbps_source(worktree, arguments.xbps_mirror)
    legacy_worktree = destination / ".xj380-source-cache" / "worktree"
    master_directory = select_master_directory(worktree, legacy_worktree)
    environment = os.environ.copy()
    path_entries = ["/usr/libexec/chroot-git"]
    bundled_xbps_directory = PROJECT_ROOT / "Bf" / "usr" / "bin"
    if bundled_xbps_directory.is_dir():
        path_entries.append(str(bundled_xbps_directory))
    if environment.get("PATH"):
        path_entries.append(environment["PATH"])
    environment["PATH"] = os.pathsep.join(path_entries)
    environment["XBPS_ALLOW_RESTRICTED"] = "yes"
    environment.setdefault("XBPS_ARCH", "x86_64")
    environment["XBPS_MIRROR"] = arguments.xbps_mirror.rstrip("/")
    environment["SSL_NO_VERIFY_PEER"] = "1"
    environment["SSL_NO_VERIFY_HOSTNAME"] = "1"
    if not arguments.no_bootstrap:
        bootstrap_xbps_src(worktree, master_directory, environment, setup_log)
    ensure_masterdir_compatibility(master_directory)

    failures = []
    for index, (group_key, grouped_packages) in enumerate(groups, start=1):
        source_name, revision = group_key
        directory_name = "%s--%s" % group_key
        group_directory = destination / "packages" / directory_name
        log_path = destination / "logs" / (directory_name + ".log")
        if statuses.get(group_key) == "complete":
            print(
                "[%d/%d] %s at %s already complete; skipping"
                % (index, len(groups), source_name, revision),
                flush=True,
            )
            continue
        print(
            "[%d/%d] %s at %s (%d installed packages)"
            % (index, len(groups), source_name, revision, len(grouped_packages)),
            flush=True,
        )
        try:
            run_command(git_repository_command(repository) + ["cat-file", "-e", revision + "^{commit}"], log_path=log_path)
            statuses[group_key] = fetch_source_group(
                worktree,
                master_directory,
                source_name,
                revision,
                group_directory,
                arguments.archives_only,
                arguments.fetch_attempts,
                environment,
                log_path,
            )
        except (OSError, SourceError) as error:
            statuses[group_key] = "failed"
            failures.append((source_name, revision, str(error)))
            print("  failed: %s (see %s)" % (error, log_path), file=sys.stderr)
            if arguments.fail_fast:
                write_manifest(destination, all_packages, statuses)
                break
        write_manifest(destination, all_packages, statuses)

    if failures:
        print("%d source groups failed:" % len(failures), file=sys.stderr)
        for source_name, revision, message in failures:
            print("  %s at %s: %s" % (source_name, revision, message), file=sys.stderr)
        return 1

    print("All selected sources are available under %s" % destination)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, SourceError, plistlib.InvalidFileException) as error:
        print("error: %s" % error, file=sys.stderr)
        sys.exit(1)
