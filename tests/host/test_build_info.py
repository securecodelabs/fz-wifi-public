"""Build metadata must describe the correct checkout, including local changes."""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('build_info', ROOT/'scripts/build_info.py')
build_info = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build_info)


class BuildInfoTest(unittest.TestCase):
    def test_source_archive(self):
        with tempfile.TemporaryDirectory() as temp:
            info = build_info.identity(Path(temp))
            self.assertEqual((info['GIT'], info['STATE'], info['VERSION']), ('unknown',)*3)
            self.assertRegex(info['UTC'], r'^\d{8}T\d{6}Z$')

    def test_git_and_sdk(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            def git(*args):
                return subprocess.check_output(['git','-c','safe.directory='+root.as_posix(),
                    '-c','user.name=Build test','-c','user.email=build@example.invalid',
                    '-C',str(root),*args],stderr=subprocess.DEVNULL,text=True).strip()
            git('init','-q')
            (root/'code.c').write_text('int value;\n')
            git('add','code.c'); git('commit','-qm','fixture')
            info=build_info.identity(root)
            self.assertEqual(info['GIT'],git('rev-parse','--short=12','HEAD'))
            self.assertEqual(info['STATE'],'clean')
            (root/'new.c').write_text('int added;\n')
            self.assertEqual(build_info.identity(root)['STATE'],'dirty')
            (root/'new.c').unlink()
            (root/'code.c').write_text('int changed;\n')
            self.assertEqual(build_info.identity(root)['STATE'],'dirty')
            symbols=root/'symbols.csv'; symbols.write_text('entry,status,name,type,params\nVersion,+,88.2,,\n')
            info=build_info.identity(root,symbols); self.assertEqual(info['API'],'88.2')
            output=root/'generated/info.h'; build_info.write_info(output,info)
            self.assertIn('#define FW_BUILD_GIT "'+info['GIT']+'"',output.read_text())


if __name__=='__main__': unittest.main()
