#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("cg", Path(__file__).parents[1] / "tools/generate_cg_pixels.py")
cg = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cg)


class CgExpressions(unittest.TestCase):
    def test_preserves_masks_and_sample(self):
        source = "void f0(){ // synthetic\n vec4 v=sample_stage(0,T[0]);\n R[0].xyz=(v).xyz;\n}\n"
        self.assertEqual(cg.translate_blobs(source), [" float4 v=sample_stage(0,T[0]);\n R[0].xyz=(v).xyz;\n"])

    def test_lerp_and_dot(self):
        source = "void f0(){\n R[0]=mix(vec4(dot(T[0],T[1])),VC[0],VC[1]);\n}\n"
        self.assertIn("lerp(float4(dot(", cg.translate_blobs(source)[0])

    def test_rejects_unknown_calls_and_structure(self):
        for body in ("unknown(T[0]);", "for(int i=0;i<4;++i)R[i]=T[i];", "discard;", "{ R[0]=T[0]; }"):
            with self.subTest(body=body), self.assertRaises(ValueError):
                cg.translate_blobs("void f0(){\n" + body + "\n}\n")

    def test_rejects_missing_or_reordered_inventory(self):
        for source in ("", "void f1(){\n}\n", "void f0(){\n}\nvoid f0(){\n}\n"):
            with self.subTest(source=source), self.assertRaises(ValueError):
                cg.translate_blobs(source)


if __name__ == "__main__":
    unittest.main()
