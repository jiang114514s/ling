import io
import os
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from unittest.mock import patch, Mock
import ide


class IDETests(unittest.TestCase):
    def test_parallel_runs_are_isolated_and_cleaned(self):
        with tempfile.TemporaryDirectory() as root:
            def job(code, stdin, directory):
                with open(os.path.join(directory, 'main.ling'), 'w') as f:
                    f.write(code)
                return directory
            with patch.object(ide, 'WORK', root), patch.object(ide, '_do_run', job):
                with ThreadPoolExecutor(max_workers=8) as pool:
                    paths = list(pool.map(ide.do_run, map(str, range(32))))
                self.assertEqual(len(set(paths)), 32)
                self.assertEqual(os.listdir(root), [])

    def test_atomic_save_and_invalid_names(self):
        with tempfile.TemporaryDirectory() as root, patch.object(ide, 'SAVE_DIR', root):
            self.assertTrue(ide.do_save('测试', 'old')['ok'])
            with patch.object(ide.os, 'replace', side_effect=OSError('test')):
                self.assertFalse(ide.do_save('测试', 'new')['ok'])
            with open(os.path.join(root, '测试.ling')) as f:
                self.assertEqual(f.read(), 'old')
            self.assertEqual(os.listdir(root), ['测试.ling'])
            for name in ('', ' /:*? ', '.', '..', 'a\x00b'):
                self.assertFalse(ide.do_save(name, '')['ok'])
            self.assertTrue(ide.do_save('测试', 'new')['ok'])

    def test_invalid_requests(self):
        for body, length, status in [(b'[]', '2', 400), (b'{', '1', 400),
                (b'{}', '-1', 413), (b'{}', 'bad', 400),
                (b'', '2097153', 413), (b'{"code":null}', '13', 400)]:
            with self.subTest(body=body, length=length):
                h = object.__new__(ide.Handler)
                h.connection = Mock()
                h.headers = {'Content-Length': length}
                h.rfile = io.BytesIO(body)
                h._send = Mock()
                ide.Handler.do_POST(h)
                self.assertEqual(h._send.call_args.kwargs['code'], status)

    def test_workspace_tutorials_visible(self):
        path = os.path.realpath(os.path.join(os.path.dirname(ide.HERE), '上手'))
        self.assertIn(path, ide._safe_open_dirs())


if __name__ == '__main__':
    unittest.main(verbosity=2)
