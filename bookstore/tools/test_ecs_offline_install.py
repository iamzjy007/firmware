"""Pure safety checks for the Python-3.6-compatible offline installer."""
import ast
import hashlib
import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

PATH=Path(__file__).with_name('ecs_offline_install.py')
spec=importlib.util.spec_from_file_location('ecs_offline_install',PATH)
installer=importlib.util.module_from_spec(spec)
spec.loader.exec_module(installer)

class OfflineInstallerTests(unittest.TestCase):
    def test_python36_grammar(self):
        ast.parse(PATH.read_text(),feature_version=(3,6))

    def test_dns_certificate_scope(self):
        cases=[('*.zjy7.top','book.zjy7.top',True),('wp.zjy7.top','book.zjy7.top',False),
               ('*.zjy7.top','a.book.zjy7.top',False),('*zjy7.top','book.zjy7.top',False),
               ('book.zjy7.top','book.zjy7.top',True),('*.zjy7.top','zjy7.top',False)]
        for dns,host,expected in cases:
            with self.subTest(dns=dns,host=host):
                self.assertEqual(installer.certificate_covers({'subjectAltName':[('DNS',dns)]},host),expected)
        self.assertFalse(installer.certificate_covers({'subject':((('commonName','book.zjy7.top'),),)},'book.zjy7.top'))

    def test_private_configuration_cannot_overwrite(self):
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/'runtime.env'
            installer.private_env(path,{'SECRET':'temporary-fixture'})
            self.assertEqual(path.stat().st_mode & 0o777,0o600)
            before=path.read_bytes()
            with self.assertRaises(FileExistsError):installer.private_env(path,{'SECRET':'replacement'})
            self.assertEqual(path.read_bytes(),before)

    def test_invalid_configuration_is_rejected_before_creating_file(self):
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/'runtime.env'
            with self.assertRaises(RuntimeError):installer.private_env(path,{'SECRET':'a\nB=bad'})
            self.assertFalse(path.exists())

    def test_sha256_streams_actual_archive(self):
        with tempfile.TemporaryDirectory() as root:
            path=Path(root)/'fixture';path.write_bytes(b'bounded release fixture')
            self.assertEqual(installer.digest(path),hashlib.sha256(path.read_bytes()).hexdigest())

    def test_nonroot_installation_cannot_mutate_docker(self):
        with patch.object(sys,'argv',['install.py']),patch.object(os,'geteuid',return_value=1000),patch.object(installer,'docker') as docker:
            with self.assertRaisesRegex(RuntimeError,'root'):installer.main()
            docker.assert_not_called()

    def test_invalid_port_is_rejected_before_docker(self):
        with patch.object(sys,'argv',['install.py','--port','22']),patch.object(os,'geteuid',return_value=0),patch.object(installer,'docker') as docker:
            with self.assertRaisesRegex(RuntimeError,'port'):installer.main()
            docker.assert_not_called()

if __name__=='__main__':unittest.main()
