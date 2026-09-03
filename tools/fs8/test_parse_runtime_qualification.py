import importlib.util
import tempfile
import unittest
from pathlib import Path

MODULE = Path(__file__).with_name("parse_runtime_qualification.py")
spec = importlib.util.spec_from_file_location("fs8_parser", MODULE)
parser = importlib.util.module_from_spec(spec)
spec.loader.exec_module(parser)

BASE = "FS8Q version=1 event=observation session=s sample=x codec=h264 decoder=software stage=IMPORTABLE outcome=PASS identity=1:2:3 handle=4:5 renderer_generation=6 imported_kind=SOFTWARE imported_layout=SOFTWARE_PLANES imported_size=16x16 imported_depth=8:8:0 imported_planes=1 physical_depth=UNKNOWN_NOT_OBSERVABLE"

class ParserTests(unittest.TestCase):
    def parse(self, lines):
        with tempfile.NamedTemporaryFile("w", encoding="utf-8") as stream:
            stream.write("\n".join(lines) + "\n")
            stream.flush()
            return parser.parse(stream.name)

    def test_valid_sequence(self):
        records, errors = self.parse([BASE.replace("stage=IMPORTABLE", "stage=UNOBSERVED"), BASE.replace("stage=IMPORTABLE", "stage=DECODER_CAPABLE"), BASE.replace("stage=IMPORTABLE", "stage=DECODED"), BASE])
        self.assertEqual(len(records), 4)
        self.assertFalse(errors)

    def test_contradictory_import_is_rejected(self):
        records, errors = self.parse([BASE, BASE.replace("imported_kind=SOFTWARE", "imported_kind=VAAPI")])
        self.assertEqual(len(records), 2)
        self.assertTrue(any("importer changed" in error for error in errors))

    def test_reused_owner_coordinates_are_scoped_by_session(self):
        records, errors = self.parse([
            BASE.replace("session=s", "session=rm-1"),
            BASE.replace("session=s", "session=rm-2").replace("imported_kind=SOFTWARE", "imported_kind=VAAPI"),
        ])
        self.assertEqual(len(records), 2)
        self.assertFalse(errors)

if __name__ == "__main__":
    unittest.main()
