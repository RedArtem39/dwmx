# SPDX-License-Identifier: GPL-2.0-or-later
# glass_ab.py [explorer]: stripe contrast through a new Terminal (or Explorer) window, rest vs wobble, glass mode off/on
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
INI='C:/ProgramData/dwmx/dwmx.ini'
def live(v):
    with open(INI,'r+b') as f:
        s=f.read();s=re.sub(rb'wobbly_real_glass = \d',b'wobbly_real_glass = %d'%v,s);f.seek(0);f.write(s);f.truncate()
    time.sleep(2)
before=terms()
subprocess.Popen(['explorer.exe','C:\\Windows\\Fonts\\..\\Web'] if EXP else ['wt.exe','-w','new','new-tab','--title','dwmxglass','cmd','/k','cls'])
h=None
for _ in range(50):
    time.sleep(.2);d=terms()-before
    if d: h=d.pop();break
print('terminal',h)
assert h
time.sleep(2)
base=r'C:\Users\User\AppData\Local\Temp\claude\s\509161310799\scratchpad\ab'
try:
    for v in (0,1):
        live(v);d=base+('x' if EXP else '')+str(v);os.makedirs(d,exist_ok=True)
        for x in os.listdir(d): os.remove(os.path.join(d,x))
        e=dict(os.environ,DWMX_WOBBLE_HWND=str(h),DWMX_DUMP=d)
        o=subprocess.run([r'C:\Users\User\Desktop\dwmx\out\dwmxtest.exe','wobble'],env=e,capture_output=True,timeout=25).stdout.decode(errors='replace')
        print('== wobbly_real_glass',v);print('\n'.join(re.findall(r'\w+\s+\d+ ms  stripes through window:\s+\d+',o)))
finally:
    live(1);u.PostMessageW(h,0x10,0,0)
