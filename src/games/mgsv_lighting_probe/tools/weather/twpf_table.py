"""python -I twpf_table.py <afgh|mafr|mtbs> <tag id> <param id hex ...>: weather parameter values at chosen times of day."""
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import twpf
loc = sys.argv[1]
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'gamedata', 'Assets', 'tpp', 'pack', 'location', loc, 'pack_common', f'{loc}_common.fpk_', 'Assets', 'tpp', 'level', 'location', loc, 'block_common', f'{loc}_climateSettings_dx11.twpf')
twpf.table(path, [int(x, 16) for x in sys.argv[3:]], int(sys.argv[2]))
