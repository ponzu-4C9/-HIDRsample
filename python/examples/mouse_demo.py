"""Run with --demo to move right/back and scroll. Without it, only check CTRL."""
import argparse
from hidremapper import MouseController

parser = argparse.ArgumentParser()
parser.add_argument('--port')
parser.add_argument('--demo', action='store_true')
args = parser.parse_args()
with MouseController(args.port) as mouse:
    print(mouse.port, mouse.ping())
    if args.demo:
        mouse.move(100, 0)
        mouse.move(-100, 0)
        mouse.wheel(1)
        mouse.wheel(-1)
