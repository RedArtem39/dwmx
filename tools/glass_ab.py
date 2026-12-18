# SPDX-License-Identifier: GPL-2.0-or-later
# glass_ab.py [explorer] [text]: stripe contrast through a new Terminal (or Explorer) window, rest vs wobble.
# Frames go to %TEMP%/dwmx-glass (or DWMX_DUMP).
import ctypes,subprocess,time,os,re,sys
EXP='explorer' in sys.argv
from ctypes import wintypes as w
u=ctypes.windll.user32
u.PostMessageW.argtypes=[w.HWND,w.UINT,w.WPARAM,w.LPARAM]
P=ctypes.WINFUNCTYPE(w.BOOL,w.HWND,w.LPARAM)
def terms():
    r=set()
    def cb(h,l):
        b=ctypes.create_unicode_buffer(100);u.GetClassNameW(h,b,100)
        if b.value==('CabinetWClass' if EXP else 'CASCADIA_HOSTING_WINDOW_CLASS') and u.IsWindowVisible(h): r.add(h)
        return True
    u.EnumWindows(P(cb),0);return r
before=terms()
subprocess.Popen(['explorer.exe','C:\\Windows\\Fonts\\..\\Web'] if EXP else ['wt.exe','-w','new','new-tab','--title','dwmxglass','cmd','/k','for /l %i in (1,1,1000000) do @echo %i' if 'text' in sys.argv else 'cls'])
h=None
for _ in range(50):
    time.sleep(.2);d=terms()-before
    if d: h=d.pop();break
print('terminal',h)
assert h
time.sleep(2)
d=os.environ.get('DWMX_DUMP') or os.path.join(os.environ['TEMP'],'dwmx-glass');os.makedirs(d,exist_ok=True)
try:
    for x in os.listdir(d):
        if x.endswith('.bmp'): os.remove(os.path.join(d,x))
    e=dict(os.environ,DWMX_WOBBLE_HWND=str(h),DWMX_DUMP=d)
    print('start',time.strftime('%H:%M:%S'))
    o=subprocess.run([os.path.join(os.path.dirname(__file__),'..','out','dwmxtest.exe'),'wobble'],env=e,capture_output=True,timeout=25).stdout.decode(errors='replace')
    print('\n'.join(re.findall(r'\w+\s+\d+ ms  stripes through window:\s+\d+|step.*|f +\d+ ms content.*|INVALID.*',o)) or o[-1500:])
finally:
    print('end',time.strftime('%H:%M:%S'));u.PostMessageW(h,0x10,0,0)
