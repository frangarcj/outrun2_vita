#!/usr/bin/env python3
import importlib.util
from pathlib import Path
import unittest
spec = importlib.util.spec_from_file_location("cg", Path(__file__).parents[1] / "tools/generate_cg_vertices.py")
cg = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cg)

class CgVertices(unittest.TestCase):
    def parse(self, body):
        return cg.translate_blobs("void f0(){ // synthetic\n" + body + "\n}\n")
    def test_register_collection_and_swizzles(self):
        body, constants, inputs = self.parse("vec4 t0=V[15]*C[255];\noPos=C[64]+t0;\noD[0].xyz=V[2].xyz;\nR[11]=C[64];")[0]
        self.assertEqual(constants, [64,255])
        self.assertEqual(inputs, (1<<15)|(1<<2))
        self.assertIn("float4 t0=V[15]*C255;",body)
        self.assertIn("oD[0].xyz=V[2].xyz;",body)
    def test_empty_blob(self):
        self.assertEqual(self.parse(""), [("\n",[],0)])
    def test_rejects_extensions_and_register_errors(self):
        for body in ("for(int i=0;i<2;i++)R[i]=V[i];", "discard;", "{R[0]=V[0];}", "unknown(V[0]);",
                     "oPos=C[R[0].x];", "oPos=C[256];", "oPos=V[16];", "oPos=V [1];",
                     "R[12]=V[0];", "oD[2]=V[0];", "oT[8]=V[0];", "oPos=unrecognized;", "oPos=V[t0];"):
            with self.subTest(body=body), self.assertRaises(ValueError): self.parse(body)
    def test_inventory(self):
        for source in ("", "void f1(){\n}\n", "void f0(){\n}\nvoid f0(){\n}\n"):
            with self.subTest(source=source),self.assertRaises(ValueError): cg.translate_blobs(source)

if __name__ == "__main__": unittest.main()
