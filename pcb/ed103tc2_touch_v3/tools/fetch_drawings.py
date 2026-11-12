import requests,re
from pathlib import Path
root=Path(__file__).resolve().parents[1]/'references'
root.mkdir(exist_ok=True)
s=requests.Session();s.trust_env=False
for name,url in [('xunpu','https://www.xunpu.com.cn/product/413.html'),('lcsc','https://www.lcsc.com/product-detail/C2856837.html')]:
    try:
        r=s.get(url,timeout=25);(root/(name+'.html')).write_text(r.text,encoding='utf-8')
        print(name,r.status_code)
        print(re.findall(r'[^\s<>"\x27]+\.pdf[^\s<>"\x27]*',r.text)[:20])
    except Exception as e:print(name,str(e))
