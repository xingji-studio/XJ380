import importlib.util
import os
import subprocess
import tempfile
import unittest
from pathlib import Path


MODULE_PATH = Path(__file__).resolve().parents[1] / "tools" / "fetch_xbps_sources.py"
SPEC = importlib.util.spec_from_file_location("fetch_xbps_sources", MODULE_PATH)
FETCH_SOURCES = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(FETCH_SOURCES)


class FetchXbpsSourcesTest(unittest.TestCase):
    def create_repository(self, path):
        subprocess.run(["git", "init", "-q", str(path)], check=True)
        subprocess.run(
            [
                "git",
                "-C",
                str(path),
                "-c",
                "user.name=Test",
                "-c",
                "user.email=test@example.invalid",
                "commit",
                "-q",
                "--allow-empty",
                "-m",
                "initial",
            ],
            check=True,
        )

    def test_normal_clone_is_used_as_the_worktree(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            destination = Path(temporary_directory)
            repository = destination / "void-packages.git"
            self.create_repository(repository)

            actual_repository, worktree = FETCH_SOURCES.prepare_void_packages(
                destination, no_update=True, log_path=destination / "setup.log"
            )

            self.assertEqual(actual_repository, repository)
            self.assertEqual(worktree, repository)
            self.assertFalse((destination / ".xj380-source-cache" / "worktree").exists())

    def test_incomplete_repository_is_rejected(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            destination = Path(temporary_directory)
            repository = destination / "void-packages.git"
            (repository / "objects").mkdir(parents=True)
            (repository / "HEAD").write_text("ref: refs/heads/.invalid\n", encoding="ascii")

            with self.assertRaisesRegex(FETCH_SOURCES.SourceError, "incomplete or invalid"):
                FETCH_SOURCES.prepare_void_packages(
                    destination, no_update=True, log_path=destination / "setup.log"
                )

    def test_legacy_masterdir_is_reused(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            destination = Path(temporary_directory)
            worktree = destination / "void-packages.git"
            legacy_worktree = destination / ".xj380-source-cache" / "worktree"
            master_directory = legacy_worktree / "masterdir-x86_64"
            master_directory.mkdir(parents=True)
            (master_directory / ".xbps_chroot_init").write_text("x86_64\n", encoding="ascii")

            self.assertEqual(
                FETCH_SOURCES.select_master_directory(worktree, legacy_worktree),
                master_directory,
            )

    def test_source_commands_skip_dependencies_and_repository_sync(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            worktree = Path(temporary_directory)
            (worktree / "xbps-src").write_text(
                'XBPS_OPTSTRING="1A:a:bc:CEfgGhH:iIj:Lm:Nno:p:qsQKr:tvV"\n',
                encoding="ascii",
            )
            command = FETCH_SOURCES.xbps_source_command(
                worktree,
                Path("/masterdir"),
                "fetch",
                "example",
                ignore_dependencies=True,
            )

        self.assertIn("-I", command)
        self.assertIn("-n", command)
        self.assertIn("-c", command)

    def test_old_source_commands_do_not_receive_unsupported_no_sync_option(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            worktree = Path(temporary_directory)
            (worktree / "xbps-src").write_text(
                'XBPS_OPTSTRING="a:CEfgGhH:Ij:Lm:No:r:tV"\n'
                'echo "$XBPS_ARG_CONFIG $XBPS_ARG_SKIP_SYNC"\n',
                encoding="ascii",
            )
            command = FETCH_SOURCES.xbps_source_command(
                worktree,
                Path("/masterdir"),
                "fetch",
                "example",
                ignore_dependencies=True,
            )

        self.assertIn("-I", command)
        self.assertNotIn("-n", command)
        self.assertNotIn("-c", command)

    def test_xbps_configuration_supports_old_and_new_revisions(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            worktree = Path(temporary_directory)
            (worktree / "etc").mkdir()

            FETCH_SOURCES.configure_xbps_source(worktree, "https://mirror.example/current/")

            legacy_config = (worktree / "etc" / "conf").read_text(encoding="utf-8")
            named_config = (worktree / "etc" / "conf.xj380").read_text(encoding="utf-8")
            self.assertEqual(legacy_config, named_config)
            self.assertIn("XBPS_MIRROR=https://mirror.example/current", legacy_config)
            self.assertIn("XBPS_DISTFILES_MIRROR=https://sources.voidlinux.org", legacy_config)

    def test_masterdir_gets_legacy_tool_name_compatibility_links(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            master_directory = Path(temporary_directory)
            bin_directory = master_directory / "usr" / "bin"
            git_directory = master_directory / "usr" / "libexec" / "chroot-git"
            bin_directory.mkdir(parents=True)
            git_directory.mkdir(parents=True)
            (bin_directory / "bsdtar").write_text("", encoding="ascii")
            (git_directory / "git").write_text("", encoding="ascii")

            FETCH_SOURCES.ensure_masterdir_compatibility(master_directory)

            self.assertEqual(os.readlink(bin_directory / "tar"), "bsdtar")
            self.assertEqual(os.readlink(bin_directory / "git"), "../libexec/chroot-git/git")

    def test_masterdir_keeps_existing_tool_names(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            master_directory = Path(temporary_directory)
            bin_directory = master_directory / "usr" / "bin"
            bin_directory.mkdir(parents=True)
            (bin_directory / "tar").write_text("tar\n", encoding="ascii")
            (bin_directory / "git").write_text("git\n", encoding="ascii")

            FETCH_SOURCES.ensure_masterdir_compatibility(master_directory)

            self.assertEqual((bin_directory / "tar").read_text(encoding="ascii"), "tar\n")
            self.assertEqual((bin_directory / "git").read_text(encoding="ascii"), "git\n")

    def test_historical_mirror_hook_handles_content_checksums(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            worktree = Path(temporary_directory)
            hook = worktree / "common" / "hooks" / "do-fetch" / "00-distfiles.sh"
            hook.parent.mkdir(parents=True)
            hook.write_text(
                'filesum=$(${XBPS_DIGEST_CMD} "$distfile")\n'
                'if [ "$cksum" == "$filesum" ]; then\n',
                encoding="ascii",
            )

            FETCH_SOURCES.configure_mirror_content_checksums(worktree)

            patched = hook.read_text(encoding="ascii")
            self.assertIn('if [[ ${cksum:0:1} = @ ]]; then', patched)
            self.assertIn('cksum=${cksum:1}', patched)
            self.assertIn('filesum=$(contents_cksum "$distfile")', patched)

    def test_root_execution_is_rejected(self):
        with self.assertRaisesRegex(FETCH_SOURCES.SourceError, "must not be run as root"):
            FETCH_SOURCES.ensure_unprivileged(effective_uid=0)

    def test_copy_extracted_sources_ignores_root_xbps_metadata(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            root = Path(temporary_directory)
            build_directory = root / "builddir"
            source_directory = build_directory / "example-1.0"
            xbps_metadata = build_directory / ".xbps-example"
            nested_metadata = source_directory / ".xbps-kept"
            source_directory.mkdir(parents=True)
            xbps_metadata.mkdir()
            nested_metadata.mkdir()
            (source_directory / "README").write_text("source\n", encoding="ascii")
            (nested_metadata / "README").write_text("upstream content\n", encoding="ascii")
            os.mkfifo(xbps_metadata / "logpipe")

            output = root / "source"
            FETCH_SOURCES.copy_extracted_sources(build_directory, output)

            self.assertEqual((output / "example-1.0" / "README").read_text(encoding="ascii"), "source\n")
            self.assertTrue((output / "example-1.0" / ".xbps-kept" / "README").is_file())
            self.assertFalse((output / ".xbps-example").exists())

    def test_marker_with_copied_xbps_metadata_is_not_complete(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            group_directory = Path(temporary_directory)
            source_directory = group_directory / "source"
            source_directory.mkdir()
            (source_directory / ".xbps-example").mkdir()
            marker_path = group_directory / "COMPLETE.json"
            marker_path.write_text('{"extracted": true}\n', encoding="ascii")

            self.assertFalse(FETCH_SOURCES.marker_is_complete(marker_path, archives_only=False))


if __name__ == "__main__":
    unittest.main()
