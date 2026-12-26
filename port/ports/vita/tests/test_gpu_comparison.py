#!/usr/bin/env python3
"""Optional Pillow controls for the screenshot comparison, without retail data."""
import importlib.util
from pathlib import Path
import unittest
from PIL import Image, ImageDraw
spec=importlib.util.spec_from_file_location("comparison",Path(__file__).parents[1]/"tools/compare_gpu_fixture.py")
module=importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
class BoundaryComparison(unittest.TestCase):
    def reference(self):
        im=Image.new("RGB",(80,80),(16,16,16));ImageDraw.Draw(im).rectangle((15,15,60,60),fill=(64,128,191));return im
    def shifted(self, amount):
        im=Image.new("RGB",(80,80),(16,16,16));ImageDraw.Draw(im).rectangle((15+amount,15,60+amount,60),fill=(64,128,191));return im
    def test_identical(self):
        for tolerance in (0,1):self.assertTrue(module.comparison_metrics(self.reference(),self.reference(),tolerance)["passed"])
    def test_one_pixel_boundary(self):
        self.assertTrue(module.comparison_metrics(self.reference(),self.shifted(1),1)["passed"])
        self.assertFalse(module.comparison_metrics(self.reference(),self.shifted(1),0)["passed"])
    def test_rejects_displaced_geometry(self):
        self.assertFalse(module.comparison_metrics(self.reference(),self.shifted(4),1)["passed"])
    def test_rejects_unverifiable_interior(self):
        im=Image.new("RGB",(8,8));im.putdata([(255,255,255) if (x+y)%2 else (0,0,0) for y in range(8) for x in range(8)])
        self.assertFalse(module.comparison_metrics(im,im,1)["passed"])
    def test_rejects_wrong_constant_and_interior_pixel(self):
        im=self.reference();ImageDraw.Draw(im).rectangle((25,25,50,50),fill="white")
        self.assertFalse(module.comparison_metrics(self.reference(),im,1)["passed"])
        im=self.reference();im.putpixel((35,35),(255,255,255))
        self.assertFalse(module.comparison_metrics(self.reference(),im,1)["passed"])
if __name__=="__main__":unittest.main()
