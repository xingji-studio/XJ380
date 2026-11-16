"""Reject JIT acceptance evidence that never installed HelloWorld machine code."""
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
import tempfile

from run_jdk_qemu import compiled_hello_methods, prepare_compile_output, runtime_properties


class JdkCompilationEvidenceTests(unittest.TestCase):
    def test_empty_runtime_property_does_not_hide_filename_encoding(self):
        settings = runtime_properties('Property settings:\n    java.class.path = \n    sun.jnu.encoding = UTF-8\n')
        self.assertEqual(settings['java.class.path'], '')
        self.assertEqual(settings['sun.jnu.encoding'], 'UTF-8')

    def test_queued_or_failed_compilations_are_not_machine_code(self):
        log = """<hotspot_log>
          <task_queued compile_id='1' method='HelloWorld main ([Ljava/lang/String;)V'/>
          <task compile_id='1'><failure reason='compile failed'/></task>
          <nmethod compiler='c1' entry='0x1000' size='512' method='Other main ([Ljava/lang/String;)V'/>
          <nmethod compiler='c1' entry='0x0' size='512' method='HelloWorld main ([Ljava/lang/String;)V'/>
          <nmethod compiler='c2' entry='0x2000' size='0' method='HelloWorld main ([Ljava/lang/String;)V'/>
        </hotspot_log>"""
        self.assertEqual(compiled_hello_methods(log), [])

    def test_installed_c1_and_c2_methods_retain_code_addresses(self):
        log = """<hotspot_log>
          <nmethod compile_id='1' compiler='c1' level='3' entry='0x1000' size='1032'
                   method='HelloWorld main ([Ljava/lang/String;)V'/>
          <nmethod compile_id='2' compiler='c2' level='4' entry='0x2000' size='512'
                   method='HelloWorld main ([Ljava/lang/String;)V'/>
        </hotspot_log>"""
        methods = compiled_hello_methods(log)
        self.assertEqual([item['compiler'] for item in methods], ['c1', 'c2'])
        self.assertEqual([item['entry'] for item in methods], ['0x1000', '0x2000'])
        self.assertEqual([item['level'] for item in methods], ['3', '4'])

    def test_unclosed_log_is_not_accepted(self):
        with self.assertRaises(ET.ParseError):
            compiled_hello_methods('<hotspot_log><nmethod')


class GuestJavacOutputTests(unittest.TestCase):
    def test_prebuilt_class_cannot_satisfy_guest_compilation(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            output = home / 'javac-out'
            output.mkdir()
            previous = output / 'HelloWorld.class'
            previous.write_bytes(b'prebuilt')
            with self.assertRaisesRegex(ValueError, 'empty directory before boot'):
                prepare_compile_output(home, True)
            self.assertEqual(previous.read_bytes(), b'prebuilt')

    def test_symlink_cannot_redirect_the_guest_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary)
            external = home / 'other'
            external.mkdir()
            (home / 'javac-out').symlink_to(external, target_is_directory=True)
            with self.assertRaisesRegex(ValueError, 'empty directory before boot'):
                prepare_compile_output(home, True)
            self.assertEqual(list(external.iterdir()), [])


if __name__ == '__main__':
    unittest.main()
