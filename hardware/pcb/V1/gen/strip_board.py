# Pass 1 of a layout script, run in its own process (pcbnew returns an unusable object when a second board is loaded
# after removals in the same process). usage: strip_board.py board_in netlist.xml board_out
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from boardlib import strip
gone, ntr = strip(sys.argv[1], sys.argv[2], sys.argv[3])
print('removed footprints', gone, '- tracks and vias', ntr)
