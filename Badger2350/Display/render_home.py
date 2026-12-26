"""Render the home layout at its native 264 x 176 pixels for inspection."""
from pathlib import Path
from runpy import run_path
from render_test import Raster

ROOT=Path(__file__).resolve().parents[1]
model=run_path(str(ROOT/'Firmware'/'esp32_display'/'display_model.py'))
frame=Raster(264,176)
for x,y,w,h,grey in model['home_layout']():
    frame.rect(x,y,w,h,grey)
frame.save(ROOT/'Display'/'home-preview.png')
