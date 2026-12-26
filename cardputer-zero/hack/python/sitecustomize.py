"""Python loads this at the start of every tool that make_hack.py runs. A long
routine without branches goes deeper than Python allows by default."""
import sys
sys.setrecursionlimit(50000)
