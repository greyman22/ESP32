"""Build the network test preview with the same layout as the RP2350."""
from pathlib import Path
import sys
from render_test import Raster

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'Firmware'/'esp32_display'))
from display_model import layout


def main():
    screen=Raster(264,176)
    for x,y,w,h,grey in layout('ok',(74,-1200)):
        screen.rect(x,y,w,h,grey)
    screen.save(ROOT/'Display'/'network-preview.png')


if __name__=='__main__':
    main()
