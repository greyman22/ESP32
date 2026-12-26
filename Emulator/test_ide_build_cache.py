"""Build orchestration tests: no Arduino compiler or connected device is used."""
import contextlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import ide_projects as build


class BuildCacheTest(unittest.TestCase):
    def test_persistent_cli_cache_and_separate_outputs(self):
        with tempfile.TemporaryDirectory() as work, patch.object(build,"BUILD_ROOT",Path(work)/"builds"):
            folder=build.BUILD_ROOT/"SolarEdgeMonitor"
            env={}
            args,out=build.incremental_compile_args(folder,build.PROJECT_BOARD,env)
            self.assertNotIn("--build-path",args)
            self.assertNotIn("--clean",args)
            self.assertEqual(args[args.index("--output-dir")+1],str(out))
            self.assertEqual(out,folder/"project-output")
            self.assertEqual(env["ARDUINO_BUILD_CACHE_PATH"],str(build.BUILD_ROOT/"core-cache"))
            self.assertEqual(env["ARDUINO_BUILD_CACHE_COMPILATIONS_BEFORE_PURGE"],"0")
            self.assertEqual(env["ARDUINO_SKETCH_ALWAYS_EXPORT_BINARIES"],"false")
            keep=Path(env["ARDUINO_BUILD_CACHE_PATH"])/"keep.o"
            keep.write_bytes(b"object")
            _,other_out=build.incremental_compile_args(folder,build.BOARD,env)
            self.assertEqual(other_out,folder/"ide-output")
            self.assertTrue(keep.exists())

    def test_unchanged_sources_do_not_invoke_cli(self):
        with tempfile.TemporaryDirectory() as work, patch.object(build,"BUILD_ROOT",Path(work)/"builds"):
            sketch=Path(work)/"Sketch"; sketch.mkdir()
            (sketch/"Sketch.ino").write_text("void setup() {}",encoding="utf-8")
            blobs={name:name.encode() for name in build.SEGMENTS}
            folder=build.BUILD_ROOT/sketch.name; folder.mkdir(parents=True)
            build.save_build(folder,build.source_files(sketch),blobs)
            with patch.object(build.subprocess,"run") as run, contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(build.compile_project(sketch),blobs)
                run.assert_not_called()

    def test_changed_sources_use_export_folder_not_explicit_build_path(self):
        with tempfile.TemporaryDirectory() as work, patch.object(build,"BUILD_ROOT",Path(work)/"builds"):
            sketch=Path(work)/"Sketch"; sketch.mkdir()
            (sketch/"Sketch.ino").write_text("void setup() {}",encoding="utf-8")
            expected={name:name.encode() for name in build.SEGMENTS}
            folder=build.BUILD_ROOT/sketch.name; folder.mkdir(parents=True)
            build.save_build(folder,build.source_files(sketch),expected)
            (sketch/"Sketch.ino").write_text("void setup() { }",encoding="utf-8")
            output=folder/"project-output"; output.mkdir()
            leftover=output/"Sketch.ino.bin"; leftover.write_bytes(b"old")
            def fake_run(args,env,check):
                self.assertNotIn("--build-path",args)
                self.assertNotIn("--clean",args)
                self.assertEqual(args[args.index("--output-dir")+1],str(output))
                self.assertFalse(leftover.exists())
                self.assertEqual(env["ARDUINO_BUILD_CACHE_PATH"],str(build.BUILD_ROOT/"core-cache"))
                self.assertTrue(check)
            with patch.object(build.subprocess,"run",side_effect=fake_run) as run, \
                 patch.object(build,"read_ide_artifacts",return_value=expected) as read, \
                 contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(build.compile_project(sketch),expected)
                run.assert_called_once()
                read.assert_called_once_with(output,"Sketch")
            self.assertEqual(build.cached_build(sketch)[1],expected)

if __name__=="__main__": unittest.main()
