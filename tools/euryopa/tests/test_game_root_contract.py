"""Headless source-contract tests for Windows game-root stability."""

from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[3]


def function_body(source: str, signature: str) -> str:
	start = source.index(signature)
	brace = source.index("{", start)
	depth = 0
	for index in range(brace, len(source)):
		if source[index] == "{":
			depth += 1
		elif source[index] == "}":
			depth -= 1
			if depth == 0:
				return source[brace + 1:index]
	raise AssertionError(f"unterminated function: {signature}")


class WindowsGameRootContractTests(unittest.TestCase):
	def test_revc_detection_and_custom_world_load_contract(self):
		source = (ROOT / "tools/euryopa/euryopa.cpp").read_text()
		find_version = function_body(source, "FindVersion(void)")
		load_game = function_body(source, "LoadGame(void)")
		fileloader = (ROOT / "tools/euryopa/fileloader.cpp").read_text()
		load_revc = function_body(fileloader, "LoadReVCWorld(void)")

		self.assertLess(find_version.index('doesFileExist("reVC.exe")'),
		                find_version.index('fopen_ci("data/gta_vc.dat"'))
		self.assertIn("gameversion = GAME_VC", find_version)
		self.assertIn("FileLoader::LoadReVCWorld()", load_game)
		self.assertIn('if(!gameIsReVC && strcmp(entries[i].type, "IPL") == 0)', load_game)
		self.assertIn('CollectFilesRecursive("custom/img", ".img"', load_revc)
		self.assertIn('common.bpc', load_revc)
		self.assertNotIn('CollectFilesRecursive("data/maps"', load_revc)
		self.assertNotIn('CollectFilesRecursive("custom/data/maps"', load_revc)
		self.assertNotIn('custom/common.zip', fileloader)
		self.assertIn("tinfl_decompress_mem_to_mem", fileloader)

	def test_revc_test_in_game_does_not_require_asi_or_write_teleport_handoff(self):
		source = (ROOT / "tools/euryopa/gui.cpp").read_text()
		asi_name = function_body(source, "getRequiredTeleportAsiName(void)")
		test_in_game = function_body(source, "testInGame(void)")

		self.assertIn("if(gameIsReVC) return nil", asi_name)
		self.assertIn('if(gameIsReVC) return "reVC.exe"', source)
		self.assertIn("if(!gameIsReVC)", test_in_game)

	def test_game_root_uses_executable_directory_on_windows(self):
		source = (ROOT / "tools/euryopa/main.cpp").read_text()
		body = function_body(source, "GetGameRootDirectory(char *dir, size_t size)")
		windows_branch = body.split("#ifdef _WIN32", 1)[1].split("#else", 1)[0]

		self.assertIn("GetEditorRootDirectory(dir, size)", windows_branch)
		self.assertNotIn("GetCurrentDirectory", windows_branch)

	def test_native_file_picker_restores_process_directory(self):
		source = (ROOT / "tools/euryopa/gui.cpp").read_text()
		body = function_body(source, "pickFileDialog(char *dst, size_t size, const char *expectedExt)")
		windows_branch = body.split("#ifdef _WIN32", 1)[1].split("#else", 1)[0]

		self.assertIn("OFN_NOCHANGEDIR", windows_branch)
		self.assertLess(windows_branch.index("GetCurrentDirectoryA"),
		                windows_branch.index("GetOpenFileNameA"))
		self.assertGreater(windows_branch.index("SetCurrentDirectoryA"),
		                   windows_branch.index("GetOpenFileNameA"))


if __name__ == "__main__":
	unittest.main()
