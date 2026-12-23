# The Fabrication Toolkit plugin of KiCad, used as a library: the position and BOM files written by a script then have the
# format, the origin and the JLCPCB rotations (transformations.csv and the "FT Rotation Offset" field) of an export made
# from KiCad. Used by fab.py and by V2/led_strip/common/gen/panel_pcb_led.py.
import os, sys, types, importlib
import pcbnew

PLUGIN = 'com_github_bennymeg_JLC-Plugin-for-KiCad'

def plugin_dir(given=None):
    ver = '.'.join(pcbnew.GetBuildVersion().split('.')[:2])
    cands = [given] if given else []
    for var in ('KICAD%s_3RD_PARTY' % ver.split('.')[0], 'KICAD_3RD_PARTY'):
        if os.environ.get(var): cands.append(os.path.join(os.environ[var], 'plugins', PLUGIN))
    docs = [os.path.join(os.path.expanduser('~'), 'Documents')]
    if os.name == 'nt':                                   # the Documents folder may be redirected (OneDrive)
        import ctypes
        buf = ctypes.create_unicode_buffer(260)
        if ctypes.windll.shell32.SHGetFolderPathW(None, 5, None, 0, buf) == 0: docs.insert(0, buf.value)
    cands += [os.path.join(d, 'KiCad', ver, '3rdparty', 'plugins', PLUGIN) for d in docs]
    cands.append(os.path.join(os.path.expanduser('~'), '.local', 'share', 'kicad', ver, '3rdparty', 'plugins', PLUGIN))
    for c in cands:
        if c and os.path.isfile(os.path.join(c, 'process.py')): return c
    sys.exit('Fabrication Toolkit plugin not found (give its folder with --plugin); looked in:\n  ' + '\n  '.join(c for c in cands if c))

def process_manager(given=None):
    # the modules are loaded without the plugin's __init__, which would register the KiCad action
    pkg = types.ModuleType('ftk_plugin'); pkg.__path__ = [plugin_dir(given)]; sys.modules['ftk_plugin'] = pkg
    return importlib.import_module('ftk_plugin.process').ProcessManager
