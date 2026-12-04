"""Regression tests for per-frame state work in large reVC scenes."""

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


class ReVCRenderStateBudgetTests(unittest.TestCase):
    def test_render_list_does_not_sweep_every_instance_each_frame(self):
        source = (ROOT / "tools/euryopa/renderer.cpp").read_text()
        body = function_body(source, "BuildRenderList(void)")

        self.assertIn("currentObjectStateFrame", body)
        self.assertNotIn("instances.first", body)
        self.assertNotIn("m_numChildrenRendered = 0", body)
        self.assertNotIn("m_highlight = HIGHLIGHT_NONE", body)

    def test_visibility_state_is_lazily_reset_once_per_frame(self):
        source = (ROOT / "tools/euryopa/renderer.cpp").read_text()
        body = function_body(source, "EnsureObjectInstVisibilityFrame(ObjectInst *inst)")

        self.assertIn("m_visibilityStateFrame == currentObjectStateFrame", body)
        self.assertIn("m_visibilityStateFrame = currentObjectStateFrame", body)
        self.assertIn("m_numChildrenRendered = 0", body)
        self.assertIn("EnsureObjectInstVisibilityFrame(lodinst)", source)

    def test_highlight_state_reads_and_writes_use_lazy_frame_reset(self):
        source = (ROOT / "tools/euryopa/renderer.cpp").read_text()
        helper = function_body(source, "EnsureObjectInstHighlightFrame(ObjectInst *inst)")
        self.assertIn("m_highlightStateFrame == currentObjectStateFrame", helper)
        self.assertIn("m_highlightStateFrame = currentObjectStateFrame", helper)
        self.assertIn("m_highlight = HIGHLIGHT_NONE", helper)
        for path in ("tools/euryopa/renderer.cpp", "tools/euryopa/euryopa.cpp", "tools/euryopa/gui.cpp"):
            text = (ROOT / path).read_text()
            self.assertIn("EnsureObjectInstHighlightFrame", text)


if __name__ == "__main__":
    unittest.main()
